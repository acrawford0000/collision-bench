mod collision;
pub mod live;
mod world;

use serde::{Deserialize, Serialize};
use std::time::{Duration, Instant};
use world::{Counts, World};

#[derive(Clone, Copy, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Config {
    pub entities: usize,
    pub steps: usize,
    pub warmup: usize,
    pub workers: usize,
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Info {
    pub backend: &'static str,
    pub workers: usize,
    pub working_set: &'static str,
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ResultRow {
    #[serde(flatten)]
    pub info: Info,
    pub config: Config,
    pub active_workers: usize,
    pub elapsed_ms: f64,
    pub mean_ms: f64,
    pub p50_ms: f64,
    pub p95_ms: f64,
    pub grid_ms: f64,
    pub updates_per_sec: f64,
    pub candidates: u64,
    pub contacts: u64,
    pub fingerprint: String,
}

pub fn info() -> Info {
    Info {
        backend: "tauri",
        workers: std::thread::available_parallelism().map_or(1, |n| n.get().min(64)),
        working_set: "mixed-shapes-v1",
    }
}

impl Default for Config {
    fn default() -> Self {
        Self {
            entities: 20_000,
            steps: 60,
            warmup: 10,
            workers: info().workers.min(8),
        }
    }
}

impl Config {
    pub fn validate(self) -> Result<(), String> {
        let cap = info().workers;
        if !(100..=1_000_000).contains(&self.entities) {
            return Err("entities must be between 100 and 1,000,000".into());
        }
        if !(1..=1_000).contains(&self.steps) {
            return Err("measured steps must be between 1 and 1,000".into());
        }
        if self.warmup > 120 {
            return Err("warm-up steps must be between 0 and 120".into());
        }
        if !(1..=cap).contains(&self.workers) {
            return Err(format!("workers must be between 1 and {cap}"));
        }
        Ok(())
    }
}

fn active_workers(entities: usize, workers: usize) -> usize {
    workers.min((entities / 1536).max(1))
}

fn pool(workers: usize) -> Result<Option<rayon::ThreadPool>, String> {
    if workers == 1 {
        return Ok(None);
    }
    rayon::ThreadPoolBuilder::new()
        .num_threads(workers)
        .build()
        .map(Some)
        .map_err(|e| e.to_string())
}

fn milliseconds(d: Duration) -> f64 {
    d.as_secs_f64() * 1000.0
}

pub fn measure(config: Config) -> Result<ResultRow, String> {
    config.validate()?;
    let active_workers = active_workers(config.entities, config.workers);
    let pool = pool(active_workers)?;
    let mut world = World::new(config.entities);
    for _ in 0..config.warmup {
        world.build_grid();
        world.step(pool.as_ref());
    }

    let mut samples = vec![Duration::ZERO; config.steps];
    let mut total = Counts::default();
    let mut grid = Duration::ZERO;
    let run_start = Instant::now();
    let mut step_start = run_start;
    for sample in &mut samples {
        world.build_grid();
        grid += step_start.elapsed();
        let tick = world.step(pool.as_ref());
        let now = Instant::now();
        *sample = now - step_start;
        total = total.add(tick);
        step_start = now;
    }
    let elapsed = step_start - run_start;
    samples.sort_unstable();
    Ok(ResultRow {
        info: info(),
        config,
        active_workers,
        elapsed_ms: milliseconds(elapsed),
        mean_ms: milliseconds(elapsed) / config.steps as f64,
        p50_ms: milliseconds(samples[(config.steps * 50).div_ceil(100) - 1]),
        p95_ms: milliseconds(samples[(config.steps * 95).div_ceil(100) - 1]),
        grid_ms: milliseconds(grid) / config.steps as f64,
        updates_per_sec: (config.entities * config.steps) as f64 / elapsed.as_secs_f64(),
        candidates: total.candidates,
        contacts: total.contacts / 2,
        fingerprint: format!("{:08x}", world.fingerprint()),
    })
}
