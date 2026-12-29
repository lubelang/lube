use pkg_grid::sample_stencil;
use pkg_math::{clamp_band, GlobalTelemetry, SimNode};

pub fn step_physics(nodes: &mut [SimNode], telem: &mut GlobalTelemetry, step_id: i64) {
    let n = nodes.len();
    let drive = ((step_id * 19).rem_euclid(64)) - 32;
    for i in 0..n {
        let lap = sample_stencil(nodes, i, n);
        let nu = clamp_band(
            (nodes[i].u * 15).div_euclid(16) + lap.div_euclid(4) + drive,
            -16384,
            16384,
        );
        let nv = clamp_band(
            (nodes[i].v * 15).div_euclid(16) - lap.div_euclid(8) + ((i as i64 % 17) - 8),
            -16384,
            16384,
        );
        let nt = clamp_band(
            (nodes[i].temp * 31).div_euclid(32) + (nu - nv).abs().div_euclid(16),
            0,
            32768,
        );
        nodes[i].u = nu;
        nodes[i].v = nv;
        nodes[i].temp = nt;
        telem.total_flux += lap.abs();
    }
}
