// Heavy Large-App Benchmark 04 (Rust counterpart): 8-Core Concurrent Shared-State Telemetry & Histogram Engine
// Supports BOTH:
// - Default: Lock-free Safe Rust (`Arc<Vec<AtomicI64>>` + `std::thread::scope`, 0 `unsafe`)
// - `--rwlock`: Critique's recommended `Arc<RwLock<Vec<i64>>>` + `std::thread::scope` (0 `unsafe`)
use std::env;
use std::sync::atomic::{AtomicI64, Ordering};
use std::sync::{Arc, Barrier, RwLock};
use std::thread;

#[derive(Clone, Copy)]
struct Bucket {
    sum: i64,
    peak: i64,
}

fn compute_telemetry_shard(buckets: &mut [Bucket], wid: i64, events: usize) -> i64 {
    let mut rng = ((wid + 1) * 73856093) % 2147483648;
    let mut anom = 0i64;
    for _ in 0..events {
        rng = (rng * 1664525 + 1013904223) % 2147483648;
        let b = ((rng / 512) % 4096) as usize;
        let raw = ((rng / 64) % 1024) + 1;
        let score = (raw * raw + (wid * 17) + (b as i64 % 64)) / 16;
        buckets[b].sum += score;
        if score > buckets[b].peak {
            buckets[b].peak = score;
        }
        if score > 58000 {
            anom += 1;
        }
    }
    anom
}

fn run_atomic_mode(n_workers: usize) {
    let sbuf: Arc<Vec<AtomicI64>> = Arc::new((0..4096).map(|_| AtomicI64::new(0)).collect());
    let total_anom = Arc::new(AtomicI64::new(0));
    let global_peak = Arc::new(AtomicI64::new(0));
    let guard_sink = Arc::new(AtomicI64::new(0));
    let bar = Arc::new(Barrier::new(n_workers));

    thread::scope(|s| {
        for wid in 0..n_workers {
            let sbuf = Arc::clone(&sbuf);
            let total_anom = Arc::clone(&total_anom);
            let global_peak = Arc::clone(&global_peak);
            let guard_sink = Arc::clone(&guard_sink);
            let bar = Arc::clone(&bar);
            s.spawn(move || {
                let mut rng = (((wid as i64) + 11) * 19349663) % 2147483648;
                let mut local_guard = 0i64;
                for step in 0..50_000usize {
                    rng = (rng * 1664525 + 1013904223) % 2147483648;
                    let slot = ((rng / 256) % 4096) as usize;
                    if step % 5 == 0 {
                        let delta = (rng % 31) + 1;
                        sbuf[slot].fetch_add(delta, Ordering::SeqCst);
                    } else {
                        let cur = sbuf[slot].load(Ordering::SeqCst);
                        if cur < -1 {
                            local_guard += 1;
                        }
                    }
                }
                if local_guard != 0 {
                    guard_sink.fetch_add(local_guard, Ordering::SeqCst);
                }
                bar.wait();

                let mut buckets = vec![Bucket { sum: 0, peak: 0 }; 4096];
                let anom = compute_telemetry_shard(&mut buckets, wid as i64, 4_000_000);
                total_anom.fetch_add(anom, Ordering::SeqCst);

                let mut worker_peak = 0i64;
                for b in 0..4096 {
                    let sv = buckets[b].sum;
                    if sv != 0 {
                        sbuf[b].fetch_add(sv, Ordering::SeqCst);
                    }
                    if buckets[b].peak > worker_peak {
                        worker_peak = buckets[b].peak;
                    }
                }
                global_peak.fetch_max(worker_peak, Ordering::SeqCst);
            });
        }
    });

    let mut total_sum = 0i64;
    let mut table_hash = 0i64;
    let m = 1_000_000_007i64;
    for b in 0..4096 {
        let v = sbuf[b].load(Ordering::SeqCst);
        total_sum += v;
        table_hash = (table_hash * 131 + (v % m)) % m;
    }

    println!(
        "multicore_shared {} {} {} {} {}",
        total_sum,
        total_anom.load(Ordering::SeqCst),
        global_peak.load(Ordering::SeqCst),
        table_hash,
        guard_sink.load(Ordering::SeqCst)
    );
}

fn run_rwlock_mode(n_workers: usize) {
    let sbuf: Arc<RwLock<Vec<i64>>> = Arc::new(RwLock::new(vec![0i64; 4096]));
    let total_anom = Arc::new(AtomicI64::new(0));
    let global_peak = Arc::new(AtomicI64::new(0));
    let guard_sink = Arc::new(AtomicI64::new(0));
    let bar = Arc::new(Barrier::new(n_workers));

    thread::scope(|s| {
        for wid in 0..n_workers {
            let sbuf = Arc::clone(&sbuf);
            let total_anom = Arc::clone(&total_anom);
            let global_peak = Arc::clone(&global_peak);
            let guard_sink = Arc::clone(&guard_sink);
            let bar = Arc::clone(&bar);
            s.spawn(move || {
                let mut rng = (((wid as i64) + 11) * 19349663) % 2147483648;
                let mut local_guard = 0i64;
                for step in 0..50_000usize {
                    rng = (rng * 1664525 + 1013904223) % 2147483648;
                    let slot = ((rng / 256) % 4096) as usize;
                    if step % 5 == 0 {
                        let delta = (rng % 31) + 1;
                        let mut w = sbuf.write().unwrap();
                        w[slot] += delta;
                    } else {
                        let r = sbuf.read().unwrap();
                        let cur = r[slot];
                        if cur < -1 {
                            local_guard += 1;
                        }
                    }
                }
                if local_guard != 0 {
                    guard_sink.fetch_add(local_guard, Ordering::SeqCst);
                }
                bar.wait();

                let mut buckets = vec![Bucket { sum: 0, peak: 0 }; 4096];
                let anom = compute_telemetry_shard(&mut buckets, wid as i64, 4_000_000);
                total_anom.fetch_add(anom, Ordering::SeqCst);

                let mut worker_peak = 0i64;
                {
                    let mut w = sbuf.write().unwrap();
                    for b in 0..4096 {
                        let sv = buckets[b].sum;
                        if sv != 0 {
                            w[b] += sv;
                        }
                        if buckets[b].peak > worker_peak {
                            worker_peak = buckets[b].peak;
                        }
                    }
                }
                global_peak.fetch_max(worker_peak, Ordering::SeqCst);
            });
        }
    });

    let r = sbuf.read().unwrap();
    let mut total_sum = 0i64;
    let mut table_hash = 0i64;
    let m = 1_000_000_007i64;
    for b in 0..4096 {
        let v = r[b];
        total_sum += v;
        table_hash = (table_hash * 131 + (v % m)) % m;
    }

    println!(
        "multicore_shared {} {} {} {} {}",
        total_sum,
        total_anom.load(Ordering::SeqCst),
        global_peak.load(Ordering::SeqCst),
        table_hash,
        guard_sink.load(Ordering::SeqCst)
    );
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    let use_rwlock = args.first().map(|s| s == "--rwlock").unwrap_or(false);
    if use_rwlock {
        run_rwlock_mode(8);
    } else {
        run_atomic_mode(8);
    }
}
