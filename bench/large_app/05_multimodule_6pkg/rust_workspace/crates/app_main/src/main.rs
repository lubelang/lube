use pkg_dsp::filter_signals;
use pkg_math::{mix_hash, GlobalTelemetry, SimNode};
use pkg_phys::step_physics;
use pkg_risk::evaluate_risk;

fn run_pipeline(nodes: &mut [SimNode], telem: &mut GlobalTelemetry, steps: i64) -> i64 {
    for s in 0..steps {
        step_physics(nodes, telem, s);
        filter_signals(nodes, s);
        evaluate_risk(nodes, telem, 1800);
    }
    let mut h = 0i64;
    for node in nodes.iter() {
        h = mix_hash(h, node.u + node.v * 3 + node.signal * 7 + node.risk * 11);
    }
    h
}

fn main() {
    let mut nodes = Vec::with_capacity(4096);
    let mut rng = 551029i64;
    for i in 0..4096i64 {
        rng = (rng * 1664525 + 1013904223) % 2147483648;
        let u = ((rng / 64) % 2048) - 1024;
        rng = (rng * 1664525 + 1013904223) % 2147483648;
        let v = ((rng / 64) % 2048) - 1024;
        let temp = ((rng / 1024) % 1024) + (i % 64);
        nodes.push(SimNode::new(u, v, temp));
    }
    let mut telem = GlobalTelemetry::new();

    let chk = run_pipeline(&mut nodes, &mut telem, 1500);
    println!(
        "multimodule_6pkg {} {} {} {}",
        telem.total_flux, telem.alerts, telem.max_risk, chk
    );
}
