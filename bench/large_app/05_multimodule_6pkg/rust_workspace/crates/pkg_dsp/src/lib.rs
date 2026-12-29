use pkg_math::{clamp_band, SimNode};

pub fn filter_signals(nodes: &mut [SimNode], phase: i64) {
    let n = nodes.len();
    let bias = (phase * 7).rem_euclid(32);
    for i in 0..n {
        let raw = nodes[i].u - nodes[i].v + nodes[i].temp.div_euclid(4) + bias;
        let sig = clamp_band((nodes[i].signal * 3 + raw).div_euclid(4), -32768, 32768);
        nodes[i].signal = sig;
        nodes[i].energy = (nodes[i].energy * 7).div_euclid(8) + sig.abs().div_euclid(8);
    }
}
