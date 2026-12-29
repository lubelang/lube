// Heavy Large-App Benchmark 03 (Rust counterpart): In-Memory OLTP Key-Value & Ledger Engine
use std::collections::HashMap;
use std::env;
use std::time::Instant;

fn db_get_balance(accounts_db: &HashMap<String, i64>, key: &str) -> i64 {
    *accounts_db.get(key).unwrap_or(&0)
}

fn db_multi_point_read(accounts_db: &HashMap<String, i64>, id0: i64, id1: i64, id2: i64) -> i64 {
    let k0 = format!("u:{}", id0);
    let k1 = format!("u:{}", id1);
    let k2 = format!("u:{}", id2);
    db_get_balance(accounts_db, &k0) + db_get_balance(accounts_db, &k1) + db_get_balance(accounts_db, &k2)
}

fn db_settle_transfer(
    accounts_db: &mut HashMap<String, i64>,
    merch_db: &mut HashMap<String, i64>,
    src_id: i64,
    dst_id: i64,
    merch_id: i64,
    amt: i64,
) -> i64 {
    let sk = format!("u:{}", src_id);
    let sb = *accounts_db.get(&sk).unwrap_or(&0);
    if sb < amt {
        return 0;
    }
    let dk = format!("u:{}", dst_id);
    let mk = format!("m:{}", merch_id);
    accounts_db.insert(sk, sb - amt);
    let db = *accounts_db.get(&dk).unwrap_or(&0);
    accounts_db.insert(dk, db + amt - 1);
    let mb = *merch_db.get(&mk).unwrap_or(&0);
    merch_db.insert(mk, mb + 1);
    amt
}

fn db_churn_session(accounts_db: &mut HashMap<String, i64>, slot_id: i64, val: i64, do_del: bool) -> i64 {
    let tk = format!("t:{}", slot_id);
    if do_del {
        accounts_db.remove(&tk).unwrap_or(0)
    } else {
        accounts_db.insert(tk, val);
        val
    }
}

fn audit_merch_index(merch_db: &HashMap<String, i64>, window_idx: usize) -> i64 {
    let mut acc = 0i64;
    let base = (window_idx * 37) % 8192;
    for k in 0..128usize {
        let mid = (base + k * 19) % 8192;
        let mk = format!("m:{}", mid);
        acc += *merch_db.get(&mk).unwrap_or(&0);
    }
    acc
}

fn execute_tx_window(
    accounts_db: &mut HashMap<String, i64>,
    merch_db: &mut HashMap<String, i64>,
    stats: &mut [i64; 4],
    seed_in: i64,
    ops_count: usize,
) -> i64 {
    let mut rng = seed_in;
    let mut rsum = stats[0];
    let mut wsum = stats[1];
    let mut csum = stats[2];
    let m = 1_000_000_007i64;

    for _ in 0..ops_count {
        rng = (rng * 1664525 + 1013904223) % 2147483648;
        let kind = (rng / 64) % 100;
        let id0 = (rng / 128) % 250_000;

        if kind < 55 {
            let k0 = format!("u:{}", id0);
            rsum = (rsum + db_get_balance(accounts_db, &k0)) % m;
        } else if kind < 85 {
            rng = (rng * 1664525 + 1013904223) % 2147483648;
            let id1 = (rng / 128) % 250_000;
            let mid = (rng / 4096) % 8192;
            let amt = (rng % 50) + 5;
            if id0 != id1 {
                wsum = (wsum + db_settle_transfer(accounts_db, merch_db, id0, id1, mid, amt)) % m;
            }
        } else if kind < 95 {
            let id1 = (id0 + 997) % 250_000;
            let id2 = (id0 + 104_729) % 250_000;
            rsum = (rsum + db_multi_point_read(accounts_db, id0, id1, id2)) % m;
        } else {
            let slot = (rng / 256) % 16384;
            let do_del = (rng % 2) == 1;
            csum = (csum + db_churn_session(accounts_db, slot, (id0 % 500) + 1, do_del)) % m;
        }
    }

    stats[0] = rsum;
    stats[1] = wsum;
    stats[2] = csum;
    rng
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    let measure_lat = args.first().map(|s| s == "--latency").unwrap_or(false);

    let mut accounts_db: HashMap<String, i64> = HashMap::with_capacity(300_000);
    for i in 0..250_000i64 {
        accounts_db.insert(format!("u:{}", i), 10_000 + (i * 97) % 50_000);
    }
    let mut merch_db: HashMap<String, i64> = HashMap::with_capacity(16_384);
    for m_id in 0..8192i64 {
        merch_db.insert(format!("m:{}", m_id), 0);
    }

    let mut stats = [0i64; 4];
    let mut seed = 884211i64;
    let total_windows = 4000usize;
    let ops_per_window = 200usize;
    let mut latencies: Vec<u128> = Vec::with_capacity(total_windows);

    for w in 0..total_windows {
        let t0 = if measure_lat { Some(Instant::now()) } else { None };
        seed = execute_tx_window(&mut accounts_db, &mut merch_db, &mut stats, seed, ops_per_window);
        if (w + 1) % 400 == 0 {
            stats[3] = (stats[3] + audit_merch_index(&merch_db, w)) % 1_000_000_007;
        }
        if let Some(start) = t0 {
            let dt = start.elapsed().as_nanos();
            if w >= 50 {
                latencies.push(dt);
            }
        }
    }

    let mut mhash = 0i64;
    for m_id in 0..8192i64 {
        let v = *merch_db.get(&format!("m:{}", m_id)).unwrap_or(&0);
        mhash = (mhash * 131 + v) % 1_000_000_007;
    }

    println!(
        "oltp_db {} {} {} {} {} {}",
        accounts_db.len(),
        stats[0],
        stats[1],
        stats[2],
        stats[3],
        mhash
    );

    if measure_lat {
        latencies.sort_unstable();
        let n = latencies.len();
        let p50 = latencies[(n as f64 * 0.50) as usize];
        let p95 = latencies[(n as f64 * 0.95) as usize];
        let p99 = latencies[(n as f64 * 0.99) as usize];
        let p999 = latencies[(n as f64 * 0.999) as usize];
        let mx = latencies[n - 1];
        let sum_ns: u128 = latencies.iter().sum();
        println!("LATENCY_NS {} {} {} {} {} {}", p50, p95, p99, p999, mx, sum_ns / n as u128);
    }
}
