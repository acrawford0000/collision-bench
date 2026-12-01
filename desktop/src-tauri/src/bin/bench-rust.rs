use collision_bench_tauri::{Config, measure};

fn run() -> Result<(), String> {
    let mut config = Config::default();
    let mut args = std::env::args().skip(1);
    while let Some(flag) = args.next() {
        let value = match flag.as_str() {
            "--entities" => &mut config.entities,
            "--steps" => &mut config.steps,
            "--warmup" => &mut config.warmup,
            "--workers" => &mut config.workers,
            "-h" | "--help" => {
                println!("bench-rust [--entities N] [--steps N] [--warmup N] [--workers N]");
                return Ok(());
            }
            _ => return Err(format!("unknown argument {flag}; use --help")),
        };
        *value = args
            .next()
            .and_then(|v| v.parse().ok())
            .ok_or_else(|| format!("{flag} requires a nonnegative integer"))?;
    }
    println!(
        "{}",
        serde_json::to_string(&measure(config)?).map_err(|e| e.to_string())?
    );
    Ok(())
}

fn main() {
    if let Err(error) = run() {
        eprintln!("{error}");
        std::process::exit(2);
    }
}
