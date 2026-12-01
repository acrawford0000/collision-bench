use crate::collision::{Contact, circles, collide, wall_extents};
use rayon::prelude::*;

const CELL_SIZE: f32 = 8.0;
pub(crate) const DT: f32 = 1.0 / 120.0;

#[derive(Clone, Copy, Default)]
pub(crate) struct Vec2 {
    pub x: f32,
    pub y: f32,
}

impl Vec2 {
    pub const fn new(x: f32, y: f32) -> Self {
        Self { x, y }
    }
    pub fn add(self, b: Self) -> Self {
        Self::new(self.x + b.x, self.y + b.y)
    }
    pub fn sub(self, b: Self) -> Self {
        Self::new(self.x - b.x, self.y - b.y)
    }
    pub fn mul(self, s: f32) -> Self {
        Self::new(self.x * s, self.y * s)
    }
    pub fn dot(self, b: Self) -> f32 {
        self.x * b.x + self.y * b.y
    }
    pub fn cross(self, b: Self) -> f32 {
        self.x * b.y - self.y * b.x
    }
    pub fn rotate(self, axis: Self) -> Self {
        Self::new(
            self.x * axis.x - self.y * axis.y,
            self.x * axis.y + self.y * axis.x,
        )
    }
    pub fn tangent(self) -> Self {
        Self::new(-self.y, self.x)
    }
}

#[derive(Clone, Copy, Default)]
pub(crate) struct Pose {
    pub p: Vec2,
    pub axis: Vec2,
}

#[derive(Clone, Copy, Default)]
pub(crate) struct Motion {
    pub v: Vec2,
    pub spin: f32,
}

#[derive(Clone, Copy, Default)]
pub(crate) struct Body {
    pub radius: f32,
    pub inverse_mass: f32,
    pub inverse_inertia: f32,
    pub kind: u32,
}

#[derive(Default)]
pub(crate) struct Components {
    pub poses: Vec<Pose>,
    pub motions: Vec<Motion>,
}

#[derive(Default)]
pub(crate) struct Counts {
    pub candidates: u64,
    pub contacts: u64,
}

impl Counts {
    pub fn add(self, b: Self) -> Self {
        Self {
            candidates: self.candidates + b.candidates,
            contacts: self.contacts + b.contacts,
        }
    }
}

pub(crate) struct Drag {
    pub index: usize,
    pub local: Vec2,
    pub target: Vec2,
}

#[derive(Default)]
struct Grid {
    side: usize,
    offsets: Vec<u32>,
    cell_ids: Vec<u32>,
    indices: Vec<u32>,
}

pub(crate) struct World {
    pub current: Components,
    next: Components,
    pub bodies: Vec<Body>,
    pub size: f32,
    grid: Grid,
    random_state: u32,
    pub tick: u32,
    pub held: Option<Drag>,
}

impl World {
    pub fn new(n: usize) -> Self {
        let mut world = Self {
            current: Components::default(),
            next: Components::default(),
            bodies: Vec::new(),
            size: 0.0,
            grid: Grid::default(),
            random_state: 42,
            tick: 0,
            held: None,
        };
        world.resize(n);
        world
    }

    fn random(&mut self) -> f32 {
        self.random_state ^= self.random_state << 13;
        self.random_state ^= self.random_state >> 17;
        self.random_state ^= self.random_state << 5;
        (self.random_state >> 8) as f32 * (1.0 / 16_777_216.0)
    }

    pub fn resize(&mut self, n: usize) {
        let old_count = self.bodies.len();
        let old_size = self.size;
        let side = (n as f64 / 2.0).sqrt().ceil() as usize;
        self.size = side as f32 * CELL_SIZE;
        self.grid.side = side;
        self.grid.offsets.resize(side * side + 1, 0);
        self.grid.cell_ids.resize(n, 0);
        self.grid.indices.resize(n, 0);
        self.bodies.resize(n, Body::default());
        for buffers in [&mut self.current, &mut self.next] {
            buffers.poses.resize(n, Pose::default());
            buffers.motions.resize(n, Motion::default());
        }
        if self.held.as_ref().is_some_and(|drag| drag.index >= n) {
            self.held = None;
        }
        if self.size < old_size {
            let ratio = self.size / old_size;
            for (pose, body) in self.current.poses.iter_mut().zip(&self.bodies) {
                let r = body.radius;
                pose.p.x = clamp(pose.p.x * ratio, r, self.size - r);
                pose.p.y = clamp(pose.p.y * ratio, r, self.size - r);
            }
        }
        for i in old_count..n {
            let r = 1.9 + self.random() * 1.7;
            let x = self.random();
            let y = self.random();
            let span = self.size - 2.0 * r;
            let mut p = Vec2::new(r + x * span, r + y * span);
            if old_size > 0.0 && old_size < self.size {
                if self.random() * (self.size + old_size) < self.size {
                    p.x = clamp(old_size + x * (self.size - old_size), r, self.size - r);
                } else {
                    p.x = r + x * (old_size - r);
                    p.y = clamp(old_size + y * (self.size - old_size), r, self.size - r);
                }
            }
            let mut axis = Vec2::new(1.0, 0.0).rotate(angle_step((self.random() - 0.5) * 0.8));
            if i & 1 != 0 {
                axis = axis.tangent();
            }
            self.current.poses[i] = Pose { p, axis };
            let v = Vec2::new(self.random() * 90.0 - 45.0, self.random() * 90.0 - 45.0);
            self.current.motions[i] = Motion {
                v,
                spin: self.random() * 4.0 - 2.0,
            };
            let kind = i % 3;
            let mass_scale = [1.0, 0.56, 0.42][kind];
            let inertia_scale = [2.0, 3.0, 4.0][kind];
            let im = 1.0 / (mass_scale * r * r);
            self.bodies[i] = Body {
                radius: r,
                inverse_mass: im,
                inverse_inertia: inertia_scale * im / (r * r),
                kind: kind as u32,
            };
        }
    }

    pub fn build_grid(&mut self) {
        let Grid {
            side,
            offsets,
            cell_ids,
            indices,
        } = &mut self.grid;
        offsets.fill(0);
        for (pose, cell_id) in self.current.poses.iter().zip(cell_ids.iter_mut()) {
            let id = (pose.p.y / CELL_SIZE) as usize * *side + (pose.p.x / CELL_SIZE) as usize;
            *cell_id = id as u32;
            offsets[id] += 1;
        }
        let mut end = 0;
        for offset in offsets.iter_mut() {
            end += *offset;
            *offset = end;
        }
        // Reverse traversal preserves entity order inside each cell.
        for (i, &id) in cell_ids.iter().enumerate().rev() {
            let offset = &mut offsets[id as usize];
            *offset -= 1;
            indices[*offset as usize] = i as u32;
        }
    }

    pub fn step(&mut self, pool: Option<&rayon::ThreadPool>) -> Counts {
        let solver = Solver {
            current: &self.current,
            bodies: &self.bodies,
            grid: &self.grid,
            size: self.size,
            normalize: self.tick & 63 == 63,
        };
        let Components { poses, motions } = &mut self.next;
        let result = if let Some(pool) = pool {
            let chunk = self.bodies.len().div_ceil(pool.current_num_threads());
            pool.install(|| {
                poses
                    .par_chunks_mut(chunk)
                    .zip(motions.par_chunks_mut(chunk))
                    .enumerate()
                    .map(|(i, (p, m))| solver.resolve_range(i * chunk, p, m))
                    .reduce(Counts::default, Counts::add)
            })
        } else {
            solver.resolve_range(0, poses, motions)
        };
        std::mem::swap(&mut self.current, &mut self.next);
        self.tick = self.tick.wrapping_add(1);
        result
    }

    pub fn fingerprint(&self) -> u32 {
        let mut hash = 2_166_136_261u32;
        for (p, m) in self.current.poses.iter().zip(&self.current.motions) {
            for value in [p.p.x, p.p.y, p.axis.x, p.axis.y, m.v.x, m.v.y, m.spin] {
                hash = (hash ^ value.to_bits()).wrapping_mul(16_777_619);
            }
        }
        hash
    }
}

struct Solver<'a> {
    current: &'a Components,
    bodies: &'a [Body],
    grid: &'a Grid,
    size: f32,
    normalize: bool,
}

impl Solver<'_> {
    fn resolve_range(
        &self,
        start: usize,
        output_poses: &mut [Pose],
        output_motions: &mut [Motion],
    ) -> Counts {
        let mut total = Counts::default();
        let n = output_poses.len();
        let Components { poses, motions } = self.current;
        let side = self.grid.side;
        for (offset, (out_p, out_m)) in output_poses.iter_mut().zip(output_motions).enumerate() {
            let i = start + offset;
            let (mut p, mut m, b) = (poses[i], motions[i], self.bodies[i]);
            let mut delta = Vec2::default();
            let mut correction = Vec2::default();
            let mut spin_delta = 0.0;
            let reach = b.radius + 3.60001;
            let left = ((p.p.x - reach) / CELL_SIZE) as usize;
            let right = (side - 1).min(((p.p.x + reach) / CELL_SIZE) as usize);
            let top = ((p.p.y - reach) / CELL_SIZE) as usize;
            let bottom = (side - 1).min(((p.p.y + reach) / CELL_SIZE) as usize);
            for row in top..=bottom {
                let first = row * side + left;
                let last = first + right - left + 1;
                let neighbors = &self.grid.indices
                    [self.grid.offsets[first] as usize..self.grid.offsets[last] as usize];
                total.candidates += neighbors.len() as u64;
                for &j in neighbors {
                    let j = j as usize;
                    if j == i {
                        continue;
                    }
                    let (other, other_body) = (poses[j], self.bodies[j]);
                    let separation = p.p.sub(other.p);
                    let distance_squared = separation.dot(separation);
                    let radii = b.radius + other_body.radius;
                    if distance_squared >= radii * radii {
                        continue;
                    }
                    let c = if b.kind == 0 && other_body.kind == 0 {
                        circles(
                            separation,
                            distance_squared,
                            b.radius,
                            other_body.radius,
                            i < j,
                        )
                    } else if i < j {
                        collide(p, b, other, other_body)
                    } else {
                        let c = collide(other, other_body, p, b);
                        Contact {
                            normal: c.normal.mul(-1.0),
                            a: c.b,
                            b: c.a,
                            depth: c.depth,
                        }
                    };
                    if c.depth <= 0.0 {
                        continue;
                    }
                    total.contacts += 1;
                    let other_motion = motions[j];
                    let relative =
                        m.v.add(c.a.tangent().mul(m.spin))
                            .sub(other_motion.v.add(c.b.tangent().mul(other_motion.spin)));
                    let mass = b.inverse_mass + other_body.inverse_mass;
                    let speed = relative.dot(c.normal);
                    if speed < 0.0 {
                        let (ra, rb) = (c.a.cross(c.normal), c.b.cross(c.normal));
                        let denominator = mass
                            + ra * ra * b.inverse_inertia
                            + rb * rb * other_body.inverse_inertia;
                        let impulse = (-1.76 * speed) / denominator;
                        let tangent = c.normal.tangent();
                        let (ta, tb) = (c.a.cross(tangent), c.b.cross(tangent));
                        let friction = -relative.dot(tangent)
                            / (mass
                                + ta * ta * b.inverse_inertia
                                + tb * tb * other_body.inverse_inertia);
                        let friction = clamp(friction, -impulse * 0.22, impulse * 0.22);
                        delta = delta
                            .add(c.normal.mul(impulse * b.inverse_mass))
                            .add(tangent.mul(friction * b.inverse_mass));
                        spin_delta += (ra * impulse + ta * friction) * b.inverse_inertia;
                    }
                    let push =
                        clamp(c.depth - 0.025, 0.0, CELL_SIZE) * 0.58 * (b.inverse_mass / mass);
                    correction = correction.add(c.normal.mul(push));
                }
            }
            m.v.x = clamp((m.v.x + delta.x) * 0.999, -90.0, 90.0);
            m.v.y = clamp((m.v.y + delta.y + 0.15) * 0.999, -90.0, 90.0);
            m.spin = clamp((m.spin + spin_delta) * 0.998, -16.0, 16.0);
            p.axis = p.axis.rotate(angle_step(m.spin * DT));
            if self.normalize {
                p.axis = p.axis.mul(1.0 / sqrt(p.axis.dot(p.axis)));
            }
            p.p.x += m.v.x * DT + clamp(correction.x, -2.0, 2.0);
            p.p.y += m.v.y * DT + clamp(correction.y, -2.0, 2.0);
            let edge = self.size - b.radius;
            if p.p.x < b.radius || p.p.x > edge || p.p.y < b.radius || p.p.y > edge {
                let [left, right, top, bottom] = wall_extents(p.axis, b);
                (p.p.x, m.v.x) = bounce(p.p.x, m.v.x, left, self.size - right);
                (p.p.y, m.v.y) = bounce(p.p.y, m.v.y, top, self.size - bottom);
            }
            (*out_p, *out_m) = (p, m);
        }
        total.candidates -= n as u64;
        total
    }
}

fn angle_step(angle: f32) -> Vec2 {
    let squared = angle * angle;
    Vec2::new(
        1.0 + squared * (-0.5 + squared * (1.0 / 24.0)),
        angle * (1.0 + squared * (-1.0 / 6.0 + squared * (1.0 / 120.0))),
    )
}

pub(crate) fn sqrt(n: f32) -> f32 {
    (n as f64).sqrt() as f32
}

pub(crate) fn clamp(v: f32, lo: f32, hi: f32) -> f32 {
    if v < lo {
        lo
    } else if v > hi {
        hi
    } else {
        v
    }
}

fn bounce(mut p: f32, mut v: f32, lo: f32, hi: f32) -> (f32, f32) {
    if p < lo {
        p = lo;
        if v < 0.0 {
            v *= -0.88;
        }
    } else if p > hi {
        p = hi;
        if v > 0.0 {
            v *= -0.88;
        }
    }
    (p, v)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn grid_retains_every_brute_force_contact() {
        let mut world = World::new(150);
        for step in 0..20 {
            let mut expected = 0;
            let poses = &world.current.poses;
            for (i, (&a, &ab)) in poses.iter().zip(&world.bodies).enumerate() {
                for (&b, &bb) in poses.iter().zip(&world.bodies).skip(i + 1) {
                    let delta = a.p.sub(b.p);
                    let radius = ab.radius + bb.radius;
                    if delta.dot(delta) < radius * radius
                        && ((ab.kind == 0 && bb.kind == 0) || collide(a, ab, b, bb).depth > 0.0)
                    {
                        expected += 2;
                    }
                }
            }
            world.build_grid();
            let counts = world.step(None);
            assert_eq!(counts.contacts, expected, "step {step}");
        }
    }

    #[test]
    fn parallel_steps_match_serial_counters_and_state() {
        let (mut serial, mut parallel) = (World::new(4_096), World::new(4_096));
        let pool = rayon::ThreadPoolBuilder::new()
            .num_threads(2)
            .build()
            .unwrap();
        for step in 0..70 {
            serial.build_grid();
            parallel.build_grid();
            let a = serial.step(None);
            let b = parallel.step(Some(&pool));
            assert_eq!(a.contacts, b.contacts, "contacts at step {step}");
            assert_eq!(a.candidates, b.candidates, "candidates at step {step}");
            assert_eq!(
                serial.fingerprint(),
                parallel.fingerprint(),
                "state at step {step}"
            );
        }
    }
}
