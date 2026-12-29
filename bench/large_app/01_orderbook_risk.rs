// Heavy Large-App Benchmark 01 (Rust counterpart): Multi-Layer Limit Order Book, Margin Risk & Settlement Engine
use std::env;
use std::time::Instant;

#[derive(Clone, Copy)]
struct Account {
    cash: i64,
    pos: i64,
    margin: i64,
    trades: i64,
    limit: i64,
}

#[derive(Clone, Copy)]
struct PriceLevel {
    bid_qty: i64,
    ask_qty: i64,
    fills: i64,
    vwap_num: i64,
}

#[derive(Clone, Copy)]
struct Summary {
    filled_qty: i64,
    notional: i64,
    rejects: i64,
    audits: i64,
}

fn inspect_book_depth(levels: &[PriceLevel], price_idx: usize) -> i64 {
    let b0 = price_idx % 512;
    let b1 = (price_idx + 1) % 512;
    let b2 = (price_idx + 511) % 512;
    let l0 = &levels[b0];
    let l1 = &levels[b1];
    let l2 = &levels[b2];
    l0.bid_qty + l0.ask_qty + l1.bid_qty + l2.ask_qty
}

fn check_margin_risk(accounts: &[Account], acct_id: usize, side: i64, qty: i64, price: i64, depth: i64) -> bool {
    let a = &accounts[acct_id];
    let next_pos = if side == 0 { a.pos + qty } else { a.pos - qty };
    let abs_pos = next_pos.abs();
    let needed_margin = (abs_pos * price) / 4;
    if needed_margin > a.limit {
        return false;
    }
    if side == 0 && a.cash < (qty * price) / 8 {
        return false;
    }
    if depth <= 0 {
        return false;
    }
    true
}

fn match_order_level(levels: &mut [PriceLevel], side: i64, price_idx: usize, qty: i64, price: i64) -> i64 {
    let filled;
    if side == 0 {
        let avail = levels[price_idx].ask_qty;
        filled = if qty <= avail { qty } else { avail };
        levels[price_idx].ask_qty = avail - filled + (qty % 8) + 1;
        levels[price_idx].bid_qty += (qty / 4) + 1;
    } else {
        let avail = levels[price_idx].bid_qty;
        filled = if qty <= avail { qty } else { avail };
        levels[price_idx].bid_qty = avail - filled + (qty % 8) + 1;
        levels[price_idx].ask_qty += (qty / 4) + 1;
    }
    levels[price_idx].fills += 1;
    levels[price_idx].vwap_num += filled * price;
    filled
}

fn settle_fill(accounts: &mut [Account], summary: &mut Summary, acct_id: usize, side: i64, filled: i64, price: i64) {
    let trade_val = filled * price;
    let fee_adj = trade_val / 16;
    if side == 0 {
        accounts[acct_id].cash -= fee_adj;
        accounts[acct_id].pos += filled;
    } else {
        accounts[acct_id].cash += fee_adj;
        accounts[acct_id].pos -= filled;
    }
    accounts[acct_id].margin = (accounts[acct_id].pos.abs() * price) / 4;
    accounts[acct_id].trades += 1;
    summary.filled_qty += filled;
    summary.notional += trade_val;
}

fn run_order_batch(
    accounts: &mut [Account],
    levels: &mut [PriceLevel],
    summary: &mut Summary,
    seed_in: i64,
    batch_size: usize,
) -> i64 {
    let mut rng = seed_in;
    for _ in 0..batch_size {
        rng = (rng * 1664525 + 1013904223) % 2147483648;
        let acct_id = ((rng / 256) % 2048) as usize;
        let price_idx = ((rng / 65536) % 512) as usize;
        let side = (rng / 128) % 2;
        let qty = ((rng / 8) % 16) + 1;
        let price = 100 + price_idx as i64;

        let depth = inspect_book_depth(levels, price_idx);
        if check_margin_risk(accounts, acct_id, side, qty, price, depth) {
            let filled = match_order_level(levels, side, price_idx, qty, price);
            if filled > 0 {
                settle_fill(accounts, summary, acct_id, side, filled, price);
            }
        } else {
            summary.rejects += 1;
        }
    }
    rng
}

fn audit_checkpoint(accounts: &[Account], snap_summary: &Summary) -> i64 {
    let mut net_pos = 0i64;
    for a in accounts {
        net_pos += a.pos + a.trades.rem_euclid(16);
    }
    (net_pos + snap_summary.filled_qty).rem_euclid(1048576)
}

fn run_trading_day(
    accounts: &mut [Account],
    levels: &mut [PriceLevel],
    summary: &mut Summary,
    seed_in: i64,
    total_batches: usize,
    batch_orders: usize,
) -> i64 {
    let mut seed = seed_in;
    for b in 0..total_batches {
        seed = run_order_batch(accounts, levels, summary, seed, batch_orders);
        if (b + 1) % 100 == 0 {
            let chk = audit_checkpoint(accounts, summary);
            summary.audits += chk;
        }
    }
    seed
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    let measure_lat = args.first().map(|s| s == "--latency").unwrap_or(false);

    let mut accounts = Vec::with_capacity(2048);
    for i in 0..2048i64 {
        accounts.push(Account {
            cash: 5_000_000 + (i * 997) % 1_000_000,
            pos: (i % 21) - 10,
            margin: 0,
            trades: 0,
            limit: 4_000_000 + (i % 7) * 500_000,
        });
    }

    let mut levels = Vec::with_capacity(512);
    for p in 0..512i64 {
        levels.push(PriceLevel {
            bid_qty: 200 + (p * 37) % 150,
            ask_qty: 200 + (p * 53) % 150,
            fills: 0,
            vwap_num: 0,
        });
    }

    let mut summary = Summary {
        filled_qty: 0,
        notional: 0,
        rejects: 0,
        audits: 0,
    };

    let mut latencies: Vec<u128> = Vec::with_capacity(1000);
    let mut seed = 133742i64;
    let total_batches = 1000usize;
    let batch_orders = 4000usize;

    if !measure_lat {
        let _ = run_trading_day(&mut accounts, &mut levels, &mut summary, seed, total_batches, batch_orders);
    } else {
        for b in 0..total_batches {
            let start = Instant::now();
            seed = run_order_batch(&mut accounts, &mut levels, &mut summary, seed, batch_orders);
            if (b + 1) % 100 == 0 {
                let snap = summary;
                let chk = audit_checkpoint(&accounts, &snap);
                summary.audits += chk;
            }
            let dt = start.elapsed().as_nanos();
            if b >= 20 {
                latencies.push(dt);
            }
        }
    }

    let m = 1_000_000_007i64;
    let mut acct_hash = 0i64;
    for a in &accounts {
        acct_hash = (acct_hash * 131 + a.cash + a.pos * 17 + a.trades).rem_euclid(m);
    }

    let mut book_hash = 0i64;
    for l in &levels {
        book_hash = (book_hash * 137 + l.bid_qty + l.ask_qty * 19 + l.fills).rem_euclid(m);
    }

    println!(
        "orderbook {} {} {} {} {} {}",
        summary.filled_qty, summary.notional, summary.rejects, summary.audits, acct_hash, book_hash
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
