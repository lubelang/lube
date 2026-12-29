use pkg_grid::neighbor_spread;
use pkg_math::{clamp_band, GlobalTelemetry, SimNode};

pub fn evaluate_risk(nodes: &mut [SimNode], telem: &mut GlobalTelemetry, threshold: i64) {
    let n = nodes.len();
    for i in 0..n {
        let spread = neighbor_spread(nodes, i, n);
        let r = clamp_band((spread * 3).div_euclid(4) + nodes[i].energy.div_euclid(2), 0, 65536);
        nodes[i].risk = r;
        if r > threshold {
            telem.alerts += 1;
        }
        if r > telem.max_risk {
            telem.max_risk = r;
        }
    }
}
