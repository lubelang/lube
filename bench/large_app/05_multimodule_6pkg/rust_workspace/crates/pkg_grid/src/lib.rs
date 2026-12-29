use pkg_math::{nonlinear_flux, SimNode};

pub fn sample_stencil(nodes: &[SimNode], idx: usize, n: usize) -> i64 {
    let im2 = (idx + n - 2) % n;
    let im1 = (idx + n - 1) % n;
    let ip1 = (idx + 1) % n;
    let ip2 = (idx + 2) % n;

    let f_m2 = nonlinear_flux(nodes[im2].u, nodes[im2].v, nodes[im2].temp);
    let f_m1 = nonlinear_flux(nodes[im1].u, nodes[im1].v, nodes[im1].temp);
    let f_0 = nonlinear_flux(nodes[idx].u, nodes[idx].v, nodes[idx].temp);
    let f_p1 = nonlinear_flux(nodes[ip1].u, nodes[ip1].v, nodes[ip1].temp);
    let f_p2 = nonlinear_flux(nodes[ip2].u, nodes[ip2].v, nodes[ip2].temp);

    (f_m1 * 4 + f_p1 * 4 - f_m2 - f_p2 - f_0 * 6).div_euclid(8)
}

pub fn neighbor_spread(nodes: &[SimNode], idx: usize, n: usize) -> i64 {
    let im1 = (idx + n - 1) % n;
    let ip1 = (idx + 1) % n;
    let du = (nodes[ip1].u - nodes[im1].u).abs();
    let ds = (nodes[ip1].signal - nodes[im1].signal).abs();
    du + ds.div_euclid(2)
}
