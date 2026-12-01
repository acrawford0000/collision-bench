use crate::collision::hit;
use crate::world::{DT, Drag, Vec2, World, clamp};
use crate::{Config, ResultRow, active_workers, measure, milliseconds, pool};
use serde::Deserialize;
use std::sync::{Arc, Mutex, MutexGuard};
use std::time::{Duration, Instant};

const STARTING_ENTITIES: usize = 4000;
const FRAME_HEADER: usize = 12;
const FRAME_STRIDE: usize = 6;
const FRAME_TICK: usize = 9;
const FRAME_REVISION: usize = 10;
const FRAME_VERSION: usize = 11;
const INTEGER_TICK_VERSION: u32 = 1;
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
    kind: PointerKind,
    x: f32,
    y: f32,
    slop: f32,
    limit: usize,
}

#[derive(Deserialize)]
#[serde(try_from = "u32")]
enum PointerKind {
    Down,
    Move,
    Up,
}

impl TryFrom<u32> for PointerKind {
    type Error = &'static str;

    fn try_from(value: u32) -> Result<Self, Self::Error> {
        match value {
            0 => Ok(Self::Down),
            1 => Ok(Self::Move),
            2 => Ok(Self::Up),
            _ => Err("invalid pointer kind"),
        }
    }
}

#[derive(Clone)]
pub struct Live(Arc<LiveState>);

struct LiveState {
    scene: Mutex<Scene>,
    frame_poses: Mutex<Vec<[f32; FRAME_STRIDE]>>,
}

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
        let scene = Scene {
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
        };
        let live = Self(Arc::new(LiveState {
            scene: Mutex::new(scene),
            frame_poses: Mutex::new(Vec::new()),
        }));
        let weak = Arc::downgrade(&live.0);
        std::thread::Builder::new()
            .name("collision-live".into())
            .spawn(move || {
                let mut next = Instant::now() + PERIOD;
                loop {
                    std::thread::sleep(next.saturating_duration_since(Instant::now()));
                    let Some(scene) = weak.upgrade() else { break };
                    {
                        let Ok(mut scene) = scene.scene.lock() else {
                            break;
                        };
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
            .scene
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
            scene.contacts = 0;
        } else if c.entities != scene.world.bodies.len() {
            scene.world.resize(c.entities);
            scene.contacts = 0;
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
            PointerKind::Down => {
                w.grab(target, clamp(p.slop, 0.0, 0.035) * w.size, p.limit);
                scene.change_revision();
            }
            PointerKind::Move => {
                if let Some(held) = &mut w.held {
                    held.target = target;
                    if !scene.running {
                        scene.step();
                    }
                }
            }
            PointerKind::Up => {
                w.held = None;
                scene.change_revision();
            }
        }
        Ok(())
    }

    pub fn frame(&self, limit: usize, after: Option<u32>) -> Result<Vec<u8>, String> {
        let limit = limit.min(MAX_VISIBLE);
        let mut poses = self
            .0
            .frame_poses
            .lock()
            .map_err(|_| "frame capture stopped")?;
        poses.clear();
        poses.reserve(limit);
        let header = {
            let scene = self.lock()?;
            let w = &scene.world;
            let n = w.bodies.len();
            let visible = n.min(limit);
            let mut header = [
                w.size,
                n as f32,
                visible as f32,
                milliseconds(scene.last) as f32,
                scene.mean,
                scene.p95,
                scene.rate,
                scene.workers as f32,
                scene.contacts as f32,
                0.0,
                0.0,
                0.0,
            ]
            .map(f32::to_bits);
            header[FRAME_TICK] = w.tick;
            header[FRAME_REVISION] = scene.revision;
            header[FRAME_VERSION] = INTEGER_TICK_VERSION;
            if visible != 0 && after != Some(scene.revision) {
                let held = w.held.as_ref().map(|drag| drag.index);
                // Advance by n / visible, carrying the remainder to match grab's sampling.
                let (stride, remainder) = (n / visible, n % visible);
                let (mut index, mut carry) = (0, 0);
                for _ in 0..visible {
                    let (p, b) = (w.current.poses[index], w.bodies[index]);
                    let kind = b.kind + 3 * u32::from(held == Some(index));
                    poses.push([p.p.x, p.p.y, b.radius, p.axis.x, p.axis.y, kind as f32]);
                    index += stride;
                    carry += remainder;
                    if carry >= visible {
                        index += 1;
                        carry -= visible;
                    }
                }
            }
            drop(scene);
            header
        };

        let mut bytes = Vec::with_capacity((FRAME_HEADER + poses.len() * FRAME_STRIDE) * 4);
        for word in header {
            bytes.extend_from_slice(&word.to_le_bytes());
        }
        for pose in &*poses {
            for value in pose {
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
    use serde_json::{from_value, json};

    fn configure(live: &Live, entities: usize, reset: bool) {
        live.configure(SceneConfig {
            entities,
            workers: 1,
            running: false,
            reset,
        })
        .unwrap();
    }

    fn word(packet: &[u8], index: usize) -> u32 {
        u32::from_le_bytes(packet[index * 4..index * 4 + 4].try_into().unwrap())
    }

    #[test]
    fn paused_scene_clears_contacts_on_resize_and_reset() {
        let live = Live::start().unwrap();
        configure(&live, STARTING_ENTITIES, true);
        live.single_step().unwrap();
        let contacts = f32::from_bits(word(&live.frame(0, None).unwrap(), 8));
        assert!(contacts > 0.0);

        configure(&live, STARTING_ENTITIES, false);
        assert_eq!(
            f32::from_bits(word(&live.frame(0, None).unwrap(), 8)),
            contacts
        );

        configure(&live, STARTING_ENTITIES + 1, false);
        let resized = live.frame(0, None).unwrap();
        assert_eq!(word(&resized, 8), 0);
        assert_eq!(word(&resized, FRAME_TICK), 1);

        live.single_step().unwrap();
        assert!(f32::from_bits(word(&live.frame(0, None).unwrap(), 8)) > 0.0);
        configure(&live, STARTING_ENTITIES + 1, true);
        let reset = live.frame(0, None).unwrap();
        assert_eq!(word(&reset, 8), 0);
        assert_eq!(word(&reset, FRAME_TICK), 0);
    }

    #[test]
    fn frame_preserves_large_ticks_and_wrap() {
        let live = Live::start().unwrap();
        configure(&live, 100, true);
        for first in [1 << 24, u32::MAX] {
            live.lock().unwrap().world.tick = first;
            let packet = live.frame(0, None).unwrap();
            assert_eq!(packet.len(), 48);
            assert_eq!(word(&packet, FRAME_VERSION), INTEGER_TICK_VERSION);
            assert_eq!(word(&packet, FRAME_TICK), first);
            live.single_step().unwrap();
            assert_eq!(
                word(&live.frame(0, None).unwrap(), FRAME_TICK),
                first.wrapping_add(1)
            );
        }
    }

    #[test]
    fn current_revision_returns_only_metadata_until_next_step() {
        let live = Live::start().unwrap();
        configure(&live, 100, true);
        let first = live.frame(10, None).unwrap();
        let revision = word(&first, FRAME_REVISION);
        let cached = live.frame(10, Some(revision)).unwrap();
        assert_eq!(cached, first[..48]);
        live.single_step().unwrap();
        let fresh = live.frame(10, Some(revision)).unwrap();
        assert_eq!(fresh.len(), first.len());
        assert_ne!(word(&fresh, FRAME_REVISION), revision);
    }

    #[test]
    fn frame_sampling_matches_pointer_sampling() {
        let live = Live::start().unwrap();
        configure(&live, 113, true);
        let full = live.frame(usize::MAX, None).unwrap();
        let (x, y, size) = (
            f32::from_bits(word(&full, FRAME_HEADER)),
            f32::from_bits(word(&full, FRAME_HEADER + 1)),
            f32::from_bits(word(&full, 0)),
        );
        let point = |kind| {
            from_value::<Pointer>(json!({
                "kind": kind, "x": x / size, "y": y / size, "slop": 0.01, "limit": 7
            }))
            .unwrap()
        };
        live.pointer(point(0)).unwrap();
        let selected = live.frame(7, None).unwrap();
        assert_eq!(f32::from_bits(word(&selected, FRAME_HEADER + 5)), 3.0);
        live.pointer(point(2)).unwrap();

        for visible in [1, 7, 17, 112, 113] {
            let packet = live.frame(visible, None).unwrap();
            assert_eq!(packet.len(), (FRAME_HEADER + visible * FRAME_STRIDE) * 4);
            for slot in 0..visible {
                let index = slot * 113 / visible;
                let offset = |slot| (FRAME_HEADER + slot * FRAME_STRIDE) * 4;
                assert_eq!(
                    &packet[offset(slot)..offset(slot + 1)],
                    &full[offset(index)..offset(index + 1)]
                );
            }
        }
    }

    #[test]
    fn pointer_deserialization_rejects_unknown_kinds() {
        for (kind, allowed) in [
            (0, true),
            (1, true),
            (2, true),
            (3, false),
            (99, false),
            (-1, false),
        ] {
            let data = json!({"kind": kind, "x": 0.5, "y": 0.5, "slop": 0.01, "limit": 1});
            assert_eq!(from_value::<Pointer>(data).is_ok(), allowed, "kind {kind}");
        }
    }
}
