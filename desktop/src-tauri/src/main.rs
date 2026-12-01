#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use collision_bench_tauri::live::{Live, Pointer, SceneConfig};
use collision_bench_tauri::{Config, Info, ResultRow};
use tauri::State;

#[tauri::command]
fn info() -> Info {
    collision_bench_tauri::info()
}

#[tauri::command]
fn ping(token: u32) -> u32 {
    token
}

async fn background<T: Send + 'static>(
    live: State<'_, Live>,
    work: impl FnOnce(Live) -> Result<T, String> + Send + 'static,
) -> Result<T, String> {
    let live = live.inner().clone();
    tauri::async_runtime::spawn_blocking(move || work(live))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn configure(live: State<'_, Live>, config: SceneConfig) -> Result<(), String> {
    background(live, move |l| l.configure(config)).await
}

#[tauri::command]
async fn step(live: State<'_, Live>) -> Result<(), String> {
    background(live, |l| l.single_step()).await
}

#[tauri::command]
async fn pointer(live: State<'_, Live>, event: Pointer) -> Result<(), String> {
    background(live, move |l| l.pointer(event)).await
}

#[tauri::command]
async fn run(live: State<'_, Live>, config: Config) -> Result<ResultRow, String> {
    background(live, move |l| l.benchmark(config)).await
}

#[tauri::command]
async fn frame(
    live: State<'_, Live>,
    limit: usize,
    after: Option<u32>,
) -> Result<tauri::ipc::Response, String> {
    background(live, move |l| {
        l.frame(limit, after).map(tauri::ipc::Response::new)
    })
    .await
}

fn main() {
    tauri::Builder::default()
        .manage(Live::start().expect("could not start the native simulation"))
        .invoke_handler(tauri::generate_handler![
            info, ping, configure, step, pointer, run, frame
        ])
        .run(tauri::generate_context!())
        .expect("Tauri could not open Collision Bench");
}
