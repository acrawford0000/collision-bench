use crate::world::{Body, Pose, Vec2, sqrt};

pub(crate) const BOX_X: f32 = 0.86;
pub(crate) const BOX_Y: f32 = 0.51;
pub(crate) const SIN_60: f32 = 0.8660254;

#[derive(Default)]
pub(crate) struct Contact {
    pub normal: Vec2,
    pub a: Vec2,
    pub b: Vec2,
    pub depth: f32,
}

pub(crate) fn circles(separation: Vec2, squared: f32, a: f32, b: f32, first: bool) -> Contact {
    let distance = sqrt(squared);
    let normal = if distance > 0.0 {
        separation.mul(1.0 / distance)
    } else {
        Vec2::new(if first { -1.0 } else { 1.0 }, 0.0)
    };
    Contact {
        normal,
        a: normal.mul(-a),
        b: normal.mul(b),
        depth: a + b - distance,
    }
}

struct Hull {
    center: Vec2,
    vertices: [Vec2; 4],
    axes: [Vec2; 3],
    radius: f32,
    n: usize,
    n_axes: usize,
}

impl Hull {
    fn new(center: Vec2, axis: Vec2, body: Body) -> Self {
        let zero = Vec2::default();
        let mut hull = Self {
            center,
            radius: body.radius,
            vertices: [zero; 4],
            axes: [zero; 3],
            n: 0,
            n_axes: 0,
        };
        match body.kind {
            1 => {
                let x = axis.mul(body.radius * BOX_X);
                let y = axis.tangent().mul(body.radius * BOX_Y);
                hull.vertices = [
                    center.add(x).add(y),
                    center.add(x).sub(y),
                    center.sub(x).add(y),
                    center.sub(x).sub(y),
                ];
                hull.axes = [axis, axis.tangent(), zero];
                (hull.n, hull.n_axes) = (4, 2);
            }
            2 => {
                let x = axis.mul(body.radius * SIN_60);
                let y = axis.tangent().mul(body.radius * 0.5);
                hull.vertices = [
                    center.sub(y.mul(2.0)),
                    center.add(y).add(x),
                    center.add(y).sub(x),
                    zero,
                ];
                hull.axes = [
                    axis.tangent(),
                    Vec2::new(SIN_60, -0.5).rotate(axis),
                    Vec2::new(-SIN_60, -0.5).rotate(axis),
                ];
                (hull.n, hull.n_axes) = (3, 3);
            }
            _ => {}
        }
        hull
    }

    fn interval(&self, axis: Vec2) -> (f32, f32) {
        if self.n == 0 {
            let center = self.center.dot(axis);
            return (center - self.radius, center + self.radius);
        }
        let mut lo = self.vertices[0].dot(axis);
        let mut hi = lo;
        for &vertex in &self.vertices[1..self.n] {
            let d = vertex.dot(axis);
            if d < lo {
                lo = d;
            }
            if d > hi {
                hi = d;
            }
        }
        (lo, hi)
    }

    fn support(&self, axis: Vec2) -> Vec2 {
        if self.n == 0 {
            return self.center.add(axis.mul(self.radius));
        }
        let (_, hi) = self.interval(axis);
        let mut sum = Vec2::default();
        let mut n = 0.0;
        for &vertex in &self.vertices[..self.n] {
            if vertex.dot(axis) >= hi - 0.015 {
                sum = sum.add(vertex);
                n += 1.0;
            }
        }
        sum.mul(1.0 / n)
    }

    fn corner_axis(&self, center: Vec2) -> Vec2 {
        let mut axis = self.vertices[0].sub(center);
        let mut squared = axis.dot(axis);
        for &vertex in &self.vertices[1..self.n] {
            let delta = vertex.sub(center);
            let length = delta.dot(delta);
            if length < squared {
                (axis, squared) = (delta, length);
            }
        }
        if squared > 1e-12 {
            axis.mul(1.0 / sqrt(squared))
        } else {
            self.axes[0]
        }
    }
}

fn test_axis(a: &Hull, b: &Hull, axis: Vec2, c: &mut Contact) -> bool {
    let (amin, amax) = a.interval(axis);
    let (bmin, bmax) = b.interval(axis);
    let (forward, backward) = (bmax - amin, amax - bmin);
    if forward <= 0.0 || backward <= 0.0 {
        return false;
    }
    if forward <= backward {
        if forward < c.depth {
            (c.depth, c.normal) = (forward, axis);
        }
    } else if backward < c.depth {
        (c.depth, c.normal) = (backward, axis.mul(-1.0));
    }
    true
}

pub(crate) fn collide(ap: Pose, ab: Body, bp: Pose, bb: Body) -> Contact {
    let a = Hull::new(Vec2::default(), ap.axis, ab);
    let b = Hull::new(bp.p.sub(ap.p), bp.axis, bb);
    let mut c = Contact {
        depth: 100.0,
        ..Contact::default()
    };
    for &axis in a.axes[..a.n_axes].iter().chain(&b.axes[..b.n_axes]) {
        if !test_axis(&a, &b, axis, &mut c) {
            return Contact::default();
        }
    }
    if a.n == 0 && !test_axis(&a, &b, b.corner_axis(a.center), &mut c) {
        return Contact::default();
    }
    if b.n == 0 && !test_axis(&a, &b, a.corner_axis(b.center), &mut c) {
        return Contact::default();
    }
    c.a = a
        .support(c.normal.mul(-1.0))
        .add(b.support(c.normal))
        .mul(0.5);
    c.b = c.a.sub(b.center);
    c
}

pub(crate) fn hit(b: Body, p: Vec2) -> bool {
    match b.kind {
        1 => {
            p.x >= -BOX_X * b.radius
                && p.x <= BOX_X * b.radius
                && p.y >= -BOX_Y * b.radius
                && p.y <= BOX_Y * b.radius
        }
        2 => {
            let edge = b.radius * 0.5;
            p.y <= edge
                && p.dot(Vec2::new(SIN_60, -0.5)) <= edge
                && p.dot(Vec2::new(-SIN_60, -0.5)) <= edge
        }
        _ => p.dot(p) <= b.radius * b.radius,
    }
}

pub(crate) fn wall_extents(axis: Vec2, b: Body) -> [f32; 4] {
    if b.kind == 0 {
        return [b.radius; 4];
    }
    let hull = Hull::new(Vec2::default(), axis, b);
    let (x_min, x_max) = hull.interval(Vec2::new(1.0, 0.0));
    let (y_min, y_max) = hull.interval(Vec2::new(0.0, 1.0));
    [-x_min, x_max, -y_min, y_max]
}
