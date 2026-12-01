use crate::collision::hit;
use crate::world::{DT, Drag, Vec2, World, clamp};
use crate::{Config, ResultRow, active_workers, measure, milliseconds, pool};
use serde::Deserialize;
use std::sync::{Arc, Mutex, MutexGuard};
use std::time::{Duration, Instant};

const STARTING_ENTITIES: usize = 4000;
const FRAME_HEADER: usize = 12;
const FRAME_STRIDE: usize = 6;
const MAX_VISIBLE: usize = 20_000;
const PERIOD: Duration = Duration::from_nanos(1_000_000_000 / 120);

#[derive(Deserialize)]
pub struct SceneConfig {
    entities: usize,
    workers: usize,
    running: bool,
    reset: bool,
}

#[derive(Deserialize)]
pub struct Pointer {
    kind: u32,
    x: f32,
    y: f32,
    slop: f32,
    limit: usize,
}

#[derive(Clone)]
pub struct Live(Arc<Mutex<Scene>>);

struct Scene {
    world: World,
    pool: Option<rayon::ThreadPool>,
    workers: usize,
    running: bool,
    bench: bool,
    samples: [Duration; 64],
    last: Duration,
    mean: f32,
    p95: f32,
    rate: f32,
    contacts: u64,
    revision: u32,
    rate_start: Instant,
    rate_steps: usize,
    sample_count: usize,
}

impl Live {
    pub fn start() -> Result<Self, String> {
        let workers = active_workers(STARTING_ENTITIES, Config::default().workers);
        let live = Self(Arc::new(Mutex::new(Scene {
            world: World::new(STARTING_ENTITIES),
            pool: pool(workers)?,
            workers,
            running: true,
            bench: false,
            samples: [Duration::ZERO; 64],
            last: Duration::ZERO,
            mean: 0.0,
            p95: 0.0,
            rate: 0.0,
            contacts: 0,
            revision: 0,
            rate_start: Instant::now(),
            rate_steps: 0,
            sample_count: 0,
        })));
        let weak = Arc::downgrade(&live.0);
        std::thread::Builder::new()
            .name("collision-live".into())
            .spawn(move || {
                let mut next = Instant::now() + PERIOD;
                loop {
                    std::thread::sleep(next.saturating_duration_since(Instant::now()));
                    let Some(scene) = weak.upgrade() else { break };
                    {
                        let Ok(mut scene) = scene.lock() else { break };
                        if scene.running && !scene.bench {
                            scene.step();
                        }
                    }
                    next = (next + PERIOD).max(Instant::now());
                }
            })
            .map_err(|e| e.to_string())?;
        Ok(live)
    }

    fn lock(&self) -> Result<MutexGuard<'_, Scene>, String> {
        self.0
            .lock()
            .map_err(|_| "live simulation stopped".to_string())
    }

    pub fn benchmark(&self, config: Config) -> Result<ResultRow, String> {
        {
            let mut scene = self.lock()?;
            if scene.bench {
                return Err("a benchmark is already running".into());
            }
            scene.bench = true;
            scene.world.held = None;
            scene.change_revision();
        }
        let result = measure(config);
        let mut scene = self.lock()?;
        scene.bench = false;
        scene.reset_timers();
        result
    }

    pub fn configure(&self, c: SceneConfig) -> Result<(), String> {
        Config {
            entities: c.entities,
            steps: 1,
            warmup: 0,
            workers: c.workers,
        }
        .validate()?;
        let mut scene = self.lock()?;
        if scene.bench {
            return Err("a benchmark is already running".into());
        }
        let workers = active_workers(c.entities, c.workers);
        if workers != scene.workers {
            scene.pool = pool(workers)?;
            scene.workers = workers;
        }
        if c.reset {
            scene.world = World::new(c.entities);
        } else if c.entities != scene.world.bodies.len() {
            scene.world.resize(c.entities);
        }
        scene.running = c.running;
        scene.world.held = None;
        scene.change_revision();
        scene.reset_timers();
        Ok(())
    }

    pub fn single_step(&self) -> Result<(), String> {
        let mut scene = self.lock()?;
        if !scene.running && !scene.bench {
            scene.step();
        }
        Ok(())
    }

    pub fn pointer(&self, p: Pointer) -> Result<(), String> {
        let mut scene = self.lock()?;
        if scene.bench {
            return Ok(());
        }
        let w = &mut scene.world;
        let target = Vec2::new(
            clamp(p.x, -0.1, 1.1) * w.size,
            clamp(p.y, -0.1, 1.1) * w.size,
        );
        match p.kind {
            0 => {
                w.grab(target, clamp(p.slop, 0.0, 0.035) * w.size, p.limit);
                scene.change_revision();
            }
            1 => {
                if let Some(held) = &mut w.held {
                    held.target = target;
                    if !scene.running {
                        scene.step();
                    }
                }
            }
            2 => {
                w.held = None;
                scene.change_revision();
            }
            _ => {}
        }
        Ok(())
    }

    pub fn frame(&self, limit: usize, after: Option<u32>) -> Result<Vec<u8>, String> {
        let scene = self.lock()?;
        let w = &scene.world;
        let n = w.bodies.len();
        let visible = n.min(MAX_VISIBLE).min(limit);
        let poses = if after == Some(scene.revision) {
            0
        } else {
            visible
        };
        let mut bytes = Vec::with_capacity((FRAME_HEADER + poses * FRAME_STRIDE) * 4);
        for value in [
            w.size,
            n as f32,
            visible as f32,
            milliseconds(scene.last) as f32,
            scene.mean,
            scene.p95,
            scene.rate,
            scene.workers as f32,
            scene.contacts as f32,
            w.tick as f32,
        ] {
            bytes.extend_from_slice(&value.to_le_bytes());
        }
        bytes.extend_from_slice(&scene.revision.to_le_bytes());
        bytes.extend_from_slice(&0_u32.to_le_bytes());
        for slot in 0..poses {
            let i = slot * n / visible;
            let (p, b) = (w.current.poses[i], w.bodies[i]);
            let kind = if w.held.as_ref().is_some_and(|drag| drag.index == i) {
                b.kind + 3
            } else {
                b.kind
            };
            for value in [p.p.x, p.p.y, b.radius, p.axis.x, p.axis.y, kind as f32] {
                bytes.extend_from_slice(&value.to_le_bytes());
            }
        }
        Ok(bytes)
    }
}

impl Scene {
    fn change_revision(&mut self) {
        self.revision = self.revision.wrapping_add(1);
    }

    fn reset_timers(&mut self) {
        self.sample_count = 0;
        self.rate_steps = 0;
        (self.mean, self.p95, self.rate) = (0.0, 0.0, 0.0);
        self.last = Duration::ZERO;
        self.rate_start = Instant::now();
    }

    fn step(&mut self) {
        self.change_revision();
        let begin = Instant::now();
        self.world.apply_drag();
        self.world.build_grid();
        let result = self.world.step(self.pool.as_ref());
        let end = Instant::now();
        self.contacts = result.contacts / 2;
        self.last = end - begin;
        self.samples[self.sample_count % self.samples.len()] = self.last;
        self.sample_count += 1;
        self.rate_steps += 1;
        let span = end - self.rate_start;
        if span >= Duration::from_millis(250) {
            let n = self.sample_count.min(self.samples.len());
            let mut sorted = self.samples;
            let samples = &mut sorted[..n];
            samples.sort_unstable();
            self.mean = (milliseconds(samples.iter().sum()) / n as f64) as f32;
            self.p95 = milliseconds(samples[(n * 95).div_ceil(100) - 1]) as f32;
            self.rate = (self.rate_steps as f64 / span.as_secs_f64()) as f32;
            (self.rate_start, self.rate_steps) = (end, 0);
        }
    }
}

impl World {
    fn grab(&mut self, target: Vec2, slop: f32, limit: usize) {
        let n = self.bodies.len();
        let visible = n.min(MAX_VISIBLE).min(limit);
        self.held = None;
        let mut best = f32::INFINITY;
        for slot in 0..visible {
            let i = slot * n / visible;
            let p = self.current.poses[i];
            let delta = target.sub(p.p);
            let res = delta.dot(delta);
            let bound = slop.max(self.bodies[i].radius);
            if res > bound * bound || res >= best {
                continue;
            }
            let local = Vec2::new(delta.dot(p.axis), delta.dot(p.axis.tangent()));
            if res > slop * slop && !hit(self.bodies[i], local) {
                continue;
            }
            best = res;
            self.held = Some(Drag {
                index: i,
                local,
                target,
            });
        }
    }

    fn apply_drag(&mut self) {
        let Some(drag) = &self.held else { return };
        let i = drag.index;
        let (p, m, b) = (
            self.current.poses[i],
            &mut self.current.motions[i],
            self.bodies[i],
        );
        let arm = drag.local.rotate(p.axis);
        let velocity = m.v.add(arm.tangent().mul(m.spin));
        let mut accel = drag
            .target
            .sub(p.p.add(arm))
            .mul(78.0)
            .sub(velocity.mul(13.0));
        (accel.x, accel.y) = (
            clamp(accel.x, -2000.0, 2000.0),
            clamp(accel.y, -2000.0, 2000.0),
        );
        m.v = m.v.add(accel.mul(DT));
        m.spin += arm.cross(accel) * (b.inverse_inertia / b.inverse_mass) * (DT * 0.4);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn frame_revision_skips_unchanged_poses() {
        let live = Live::start().unwrap();
        let config = || SceneConfig {
            entities: 100,
            workers: 1,
            running: false,
            reset: true,
        };
        live.configure(config()).unwrap();
        let check = |frame: Vec<u8>, poses, tick| {
            assert_eq!(frame.len(), (FRAME_HEADER + poses * FRAME_STRIDE) * 4);
            assert_eq!(f32::from_le_bytes(frame[8..12].try_into().unwrap()), 100.0);
            assert_eq!(f32::from_le_bytes(frame[36..40].try_into().unwrap()), tick);
            u32::from_le_bytes(frame[40..44].try_into().unwrap())
        };
        let initial = check(live.frame(100, None).unwrap(), 100, 0.0);
        assert_eq!(
            check(live.frame(100, Some(initial)).unwrap(), 0, 0.0),
            initial
        );
        live.single_step().unwrap();
        let stepped = check(live.frame(100, Some(initial)).unwrap(), 100, 1.0);
        assert_ne!(stepped, initial);
        live.configure(config()).unwrap();
        assert_ne!(
            check(live.frame(100, Some(stepped)).unwrap(), 100, 0.0),
            stepped
        );
    }
}
