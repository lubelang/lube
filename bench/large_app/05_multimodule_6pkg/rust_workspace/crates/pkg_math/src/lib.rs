#[derive(Clone, Copy)]
pub struct SimNode {
    pub u: i64,
    pub v: i64,
    pub temp: i64,
    pub signal: i64,
    pub risk: i64,
    pub energy: i64,
}

impl SimNode {
    pub fn new(u: i64, v: i64, temp: i64) -> Self {
        Self {
            u,
            v,
            temp,
            signal: 0,
            risk: 0,
            energy: 0,
        }
    }
}

#[derive(Clone, Copy)]
pub struct GlobalTelemetry {
    pub total_flux: i64,
    pub alerts: i64,
    pub max_risk: i64,
}

impl GlobalTelemetry {
    pub fn new() -> Self {
        Self {
            total_flux: 0,
            alerts: 0,
            max_risk: 0,
        }
    }
}

pub fn clamp_band(val: i64, lo: i64, hi: i64) -> i64 {
    if val < lo {
        lo
    } else if val > hi {
        hi
    } else {
        val
    }
}

pub fn nonlinear_flux(u: i64, v: i64, temp: i64) -> i64 {
    let prod = (u * v).div_euclid(64);
    let thermal = (temp * 3).div_euclid(8);
    clamp_band(prod + thermal, -32768, 32768)
}

pub fn mix_hash(h: i64, val: i64) -> i64 {
    let m = 1_000_000_007i64;
    let v = val.rem_euclid(m);
    (h * 131 + v).rem_euclid(m)
}
