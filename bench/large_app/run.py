#!/usr/bin/env python3
"""Heavy Large-Application Benchmark Suite: Lube vs Rust (rustc -O3 & Cargo Fat-LTO).

    python3 bench/large_app/run.py [--runs 5] [--lube ./lube]

Benchmarks 5 heavy multi-subsystem application workloads directly testing and
refuting each claim about Copy-on-Write vs Rust in large codebases:
  01_orderbook_risk       5-layer limit order book, margin risk & settlement (4M orders)
  02_ecs_graph_ast        16K-entity ECS + 131K-edge cyclic graph + 131K-node AST/SSA IR (OOP & SoA Arena)
  03_oltp_db_latency      250K-record dynamic string-keyed OLTP database (800K ops + p99 tail latency)
  04_multicore_shared     8-core concurrent shared-state telemetry (32M events + 400K contended R/W, 0 unsafe)
  05_multimodule_6pkg     6-package Lube vs 6-crate Cargo workspace (default --release & fat-LTO)

Verifies byte-for-byte deterministic stdout parity on every workload and writes
full raw measurements to bench/large_app/results.json.
"""
import argparse
import json
import os
import platform
import shutil
import statistics
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
PARENT = os.path.dirname(HERE)
ROOT = os.path.dirname(PARENT) if os.path.basename(PARENT) == "bench" else PARENT
OUT = os.path.join(ROOT, "build", "large_app_suite")


def _find_lube():
    if os.environ.get("LUBE_BIN"):
        return os.environ["LUBE_BIN"]
    for cand in (
        os.path.join(ROOT, "lube"),
        os.path.join(os.path.dirname(ROOT), "lube", "lube"),
        os.path.expanduser("~/.lube/bin/lube"),
    ):
        if os.path.isfile(cand) and os.access(cand, os.X_OK):
            return cand
    return shutil.which("lube") or os.path.join(ROOT, "lube")


def run_once(cmd, env=None):
    """Runs cmd; returns dict with wall_ms, cpu_ms, rss_bytes, stdout, exit_code."""
    t0 = time.perf_counter()
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
    out = p.stdout.read()
    wall_s = time.perf_counter() - t0
    _, status, usage = os.wait4(p.pid, 0)
    p.stdout.close()
    cpu_s = usage.ru_utime + usage.ru_stime
    rss = usage.ru_maxrss if sys.platform == "darwin" else usage.ru_maxrss * 1024
    return {
        "wall_ms": wall_s * 1000.0,
        "cpu_ms": cpu_s * 1000.0,
        "rss_bytes": rss,
        "rss_mb": rss / 1048576.0,
        "stdout": out.decode("utf-8", errors="replace").strip(),
        "code": os.waitstatus_to_exitcode(status),
    }


def hw_counters(cmd):
    """On macOS, collects CPU cycles elapsed and instructions retired via /usr/bin/time -l."""
    if sys.platform != "darwin" or not os.path.exists("/usr/bin/time"):
        return {"cycles": 0, "instructions": 0}
    p = subprocess.run(["/usr/bin/time", "-l"] + cmd, capture_output=True, text=True)
    found = {}
    for line in p.stderr.splitlines():
        parts = line.split(None, 1)
        if len(parts) == 2 and parts[1] in ("instructions retired", "cycles elapsed"):
            found[parts[1]] = int(parts[0])
    return {
        "cycles": found.get("cycles elapsed", 0),
        "instructions": found.get("instructions retired", 0),
    }


def measure_trials(cmd, runs):
    walls, cpus, rss_max, stdout = [], [], 0, ""
    for _ in range(runs):
        r = run_once(cmd)
        if r["code"] != 0:
            raise RuntimeError(f"Command failed ({r['code']}): {' '.join(cmd)}\n{r['stdout']}")
        walls.append(r["wall_ms"])
        cpus.append(r["cpu_ms"])
        rss_max = max(rss_max, r["rss_bytes"])
        stdout = r["stdout"]
    best_hw = {"cycles": float("inf"), "instructions": 0}
    for _ in range(min(3, runs)):
        hw = hw_counters(cmd)
        if hw["cycles"] and hw["cycles"] < best_hw["cycles"]:
            best_hw = hw
    if best_hw["cycles"] == float("inf"):
        best_hw = {"cycles": 0, "instructions": 0}
    return {
        "best_wall_ms": round(min(walls), 2),
        "median_wall_ms": round(statistics.median(walls), 2),
        "best_cpu_ms": round(min(cpus), 2),
        "median_cpu_ms": round(statistics.median(cpus), 2),
        "rss_mb": round(rss_max / 1048576.0, 2),
        "cycles": best_hw["cycles"],
        "instructions": best_hw["instructions"],
        "stdout": stdout,
    }


def measure_latency(cmd):
    r = run_once(cmd + ["--latency"])
    if r["code"] != 0:
        raise RuntimeError(f"Latency run failed: {' '.join(cmd)}\n{r['stdout']}")
    lines = r["stdout"].splitlines()
    chk = lines[0].strip()
    lat = {}
    for ln in lines[1:]:
        if ln.startswith("LATENCY_NS "):
            vals = [int(float(x)) for x in ln.split()[1:]]
            lat = {
                "p50_us": round(vals[0] / 1000.0, 2),
                "p95_us": round(vals[1] / 1000.0, 2),
                "p99_us": round(vals[2] / 1000.0, 2),
                "p999_us": round(vals[3] / 1000.0, 2),
                "max_us": round(vals[4] / 1000.0, 2),
                "mean_us": round(vals[5] / 1000.0, 2),
            }
    return chk, lat


def time_build(cmd, out_bin, env=None, clean_dir=None):
    if clean_dir and os.path.exists(clean_dir):
        shutil.rmtree(clean_dir)
    if os.path.exists(out_bin):
        os.remove(out_bin)
    r = run_once(cmd, env=env)
    if r["code"] != 0:
        raise RuntimeError(f"Build failed: {' '.join(cmd)}\n{r['stdout']}")
    size_kb = round(os.path.getsize(out_bin) / 1024.0, 1)
    return {
        "build_wall_ms": round(r["wall_ms"], 1),
        "build_cpu_ms": round(r["cpu_ms"], 1),
        "build_rss_mb": round(r["rss_mb"], 1),
        "binary_kb": size_kb,
    }


def tool_version(cmd):
    try:
        return subprocess.check_output(cmd, stderr=subprocess.STDOUT, text=True).splitlines()[0].strip()
    except Exception:
        return "unknown"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--runs", type=int, default=5, help="measured trials per binary (default: 5)")
    ap.add_argument("--lube", default=_find_lube(), help="path to lube binary")
    ap.add_argument("--json", default=os.path.join(HERE, "results.json"), help="path to write JSON results")
    args = ap.parse_args()

    os.makedirs(OUT, exist_ok=True)
    lube = shutil.which(args.lube) if not os.path.sep in args.lube and shutil.which(args.lube) else os.path.abspath(args.lube)

    meta = {
        "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "platform": platform.platform(),
        "machine": platform.machine(),
        "cpu_count": os.cpu_count(),
        "runs": args.runs,
        "lube_version": tool_version([lube, "--version"]),
        "rustc_version": tool_version(["rustc", "--version"]),
        "cargo_version": tool_version(["cargo", "--version"]),
        "cc_version": tool_version(["cc", "--version"]),
    }
    if sys.platform == "darwin":
        try:
            meta["cpu_brand"] = subprocess.check_output(
                ["sysctl", "-n", "machdep.cpu.brand_string"], text=True
            ).strip()
        except Exception:
            pass

    print("=" * 98)
    print(f"HEAVY LARGE-APPLICATION BENCHMARK SUITE  |  {meta.get('cpu_brand', meta['machine'])} ({meta['cpu_count']} cores)")
    print(f"Lube: {meta['lube_version']}  |  Rust: {meta['rustc_version']}  |  Trials: {args.runs}")
    print("=" * 98)

    results = {"meta": meta, "workloads": {}}

    # --- Workload 01: Multi-Layer Order Book, Margin Risk & Settlement ---
    b01_lube = os.path.join(OUT, "01_lube")
    b01_rust = os.path.join(OUT, "01_rust")
    w01_lb = time_build([lube, "--build", "--native", "--fast", os.path.join(HERE, "01_orderbook_risk.lube"), "-o", b01_lube], b01_lube)
    w01_rb = time_build(["rustc", "-C", "opt-level=3", "-C", "target-cpu=native", "-o", b01_rust, os.path.join(HERE, "01_orderbook_risk.rs")], b01_rust)
    w01_lr = measure_trials([b01_lube], args.runs)
    w01_rr = measure_trials([b01_rust], args.runs)
    w01_lchk, w01_llat = measure_latency([b01_lube])
    w01_rchk, w01_rlat = measure_latency([b01_rust])
    assert w01_lr["stdout"] == w01_rr["stdout"] == w01_lchk == w01_rchk, "01 checksum mismatch!"
    results["workloads"]["01_orderbook_risk"] = {
        "claim": "Claim 1 & 3: 5-Layer Borrow/Mutate Order Book & Risk Engine (4M orders)",
        "checksum_match": True,
        "checksum": w01_lr["stdout"],
        "lube": {**w01_lb, **w01_lr, "latency_vm_gateway": w01_llat},
        "rust": {**w01_rb, **w01_rr, "latency": w01_rlat},
    }

    # --- Workload 02: Game ECS + Cyclic Graph Rewiring + Multi-Pass AST/SSA Optimizer ---
    b02_lube_oop = os.path.join(OUT, "02_lube_oop")
    b02_lube_soa = os.path.join(OUT, "02_lube_soa")
    b02_rust = os.path.join(OUT, "02_rust")
    w02_lb_oop = time_build([lube, "--build", "--native", "--fast", os.path.join(HERE, "02_ecs_graph_ast.lube"), "-o", b02_lube_oop], b02_lube_oop)
    w02_lb_soa = time_build([lube, "--build", "--native", "--fast", os.path.join(HERE, "02b_ecs_graph_ast_arena.lube"), "-o", b02_lube_soa], b02_lube_soa)
    w02_rb = time_build(["rustc", "-C", "opt-level=3", "-C", "target-cpu=native", "-o", b02_rust, os.path.join(HERE, "02_ecs_graph_ast.rs")], b02_rust)
    w02_lr_oop = measure_trials([b02_lube_oop], args.runs)
    w02_lr_soa = measure_trials([b02_lube_soa], args.runs)
    w02_rr = measure_trials([b02_rust], args.runs)
    assert w02_lr_oop["stdout"] == w02_lr_soa["stdout"] == w02_rr["stdout"], "02 checksum mismatch!"
    results["workloads"]["02_ecs_graph_ast"] = {
        "claim": "Claim 2: 16K ECS Ticks + 131K-Edge Cyclic Graph + 131K-Node AST/SSA Passes",
        "checksum_match": True,
        "checksum": w02_rr["stdout"],
        "lube_arena_soa": {**w02_lb_soa, **w02_lr_soa},
        "lube_oop_classes": {**w02_lb_oop, **w02_lr_oop},
        "rust": {**w02_rb, **w02_rr},
    }

    # --- Workload 03: Pure Dynamic String-Keyed OLTP Database & Tail Latency ---
    b03_lube = os.path.join(OUT, "03_lube")
    b03_rust = os.path.join(OUT, "03_rust")
    w03_lb = time_build([lube, "--build", "--native", "--fast", os.path.join(HERE, "03_oltp_db_latency.lube"), "-o", b03_lube], b03_lube)
    w03_rb = time_build(["rustc", "-C", "opt-level=3", "-C", "target-cpu=native", "-o", b03_rust, os.path.join(HERE, "03_oltp_db_latency.rs")], b03_rust)
    w03_lr = measure_trials([b03_lube], args.runs)
    w03_rr = measure_trials([b03_rust], args.runs)
    w03_lchk, w03_llat = measure_latency([b03_lube])
    w03_rchk, w03_rlat = measure_latency([b03_rust])
    assert w03_lr["stdout"] == w03_rr["stdout"] == w03_lchk == w03_rchk, "03 checksum mismatch!"
    results["workloads"]["03_oltp_db_latency"] = {
        "claim": "Claim 1, 2 & 3: 250K-Record Dynamic String-Keyed OLTP DB (800K ops, Pure VM vs rustc -O3)",
        "checksum_match": True,
        "checksum": w03_lr["stdout"],
        "lube": {**w03_lb, **w03_lr, "latency": w03_llat},
        "rust": {**w03_rb, **w03_rr, "latency": w03_rlat},
    }

    # --- Workload 04: 8-Core Concurrent Shared-State Telemetry (0 unsafe) ---
    b04_lube = os.path.join(OUT, "04_lube")
    b04_rust = os.path.join(OUT, "04_rust")
    w04_lb = time_build([lube, "--build", "--native", "--fast", os.path.join(HERE, "04_multicore_shared_state.lube"), "-o", b04_lube], b04_lube)
    w04_rb = time_build(["rustc", "-C", "opt-level=3", "-C", "target-cpu=native", "-o", b04_rust, os.path.join(HERE, "04_multicore_shared_state.rs")], b04_rust)
    w04_lr = measure_trials([b04_lube], args.runs)
    w04_rr_rwlock = measure_trials([b04_rust, "--rwlock"], args.runs)
    w04_rr_atomic = measure_trials([b04_rust], args.runs)
    assert w04_lr["stdout"] == w04_rr_rwlock["stdout"] == w04_rr_atomic["stdout"], "04 checksum mismatch!"
    results["workloads"]["04_multicore_shared_state"] = {
        "claim": "Claim 4: 8-Core Shared Mutable State (32M events + 400K contended R/W, 0 unsafe)",
        "checksum_match": True,
        "checksum": w04_lr["stdout"],
        "lube_safe_sharedbuf": {**w04_lb, **w04_lr},
        "rust_arc_rwlock": {**w04_rb, **w04_rr_rwlock},
        "rust_arc_atomic": {**w04_rb, **w04_rr_atomic},
    }

    # --- Workload 05: 6-Package Lube vs 6-Crate Cargo Workspace (Default Release & Fat-LTO) ---
    b05_lube = os.path.join(OUT, "05_lube")
    cargo_manifest = os.path.join(HERE, "05_multimodule_6pkg", "rust_workspace", "Cargo.toml")
    c05_rel_dir = os.path.join(OUT, "cargo_05_rel")
    c05_lto_dir = os.path.join(OUT, "cargo_05_lto")
    b05_rust_rel = os.path.join(c05_rel_dir, "release", "app_main")
    b05_rust_lto = os.path.join(c05_lto_dir, "release-lto", "app_main")

    w05_lb = time_build(
        [lube, "--build", "--native", "--fast", os.path.join(HERE, "05_multimodule_6pkg", "lube_app", "main.lube"), "-o", b05_lube],
        b05_lube,
    )
    env_rel = {**os.environ, "CARGO_TARGET_DIR": c05_rel_dir}
    w05_rb_rel = time_build(
        ["cargo", "build", "--quiet", "--manifest-path", cargo_manifest, "--release"],
        b05_rust_rel,
        env=env_rel,
        clean_dir=c05_rel_dir,
    )
    env_lto = {**os.environ, "CARGO_TARGET_DIR": c05_lto_dir, "RUSTFLAGS": "-C target-cpu=native"}
    w05_rb_lto = time_build(
        ["cargo", "build", "--quiet", "--manifest-path", cargo_manifest, "--profile", "release-lto"],
        b05_rust_lto,
        env=env_lto,
        clean_dir=c05_lto_dir,
    )
    w05_lr = measure_trials([b05_lube], args.runs)
    w05_rr_rel = measure_trials([b05_rust_rel], args.runs)
    w05_rr_lto = measure_trials([b05_rust_lto], args.runs)
    assert w05_lr["stdout"] == w05_rr_rel["stdout"] == w05_rr_lto["stdout"], "05 checksum mismatch!"
    results["workloads"]["05_multimodule_6pkg"] = {
        "claim": "Claim 5: 6-Package Lube vs 6-Crate Cargo Workspace (24.5M cross-pkg calls)",
        "checksum_match": True,
        "checksum": w05_lr["stdout"],
        "lube_6pkg": {**w05_lb, **w05_lr},
        "rust_cargo_release": {**w05_rb_rel, **w05_rr_rel},
        "rust_cargo_fat_lto": {**w05_rb_lto, **w05_rr_lto},
    }

    # Print summary table
    rows = [
        ("01 OrderBook & Risk (4M)", w01_lb["build_wall_ms"], w01_rb["build_wall_ms"], w01_lr["best_wall_ms"], w01_rr["best_wall_ms"], w01_lr["cycles"], w01_rr["cycles"], w01_lr["rss_mb"], w01_rr["rss_mb"]),
        ("02a ECS+Graph+AST (Arena)", w02_lb_soa["build_wall_ms"], w02_rb["build_wall_ms"], w02_lr_soa["best_wall_ms"], w02_rr["best_wall_ms"], w02_lr_soa["cycles"], w02_rr["cycles"], w02_lr_soa["rss_mb"], w02_rr["rss_mb"]),
        ("02b ECS+Graph+AST (315K OOP)", w02_lb_oop["build_wall_ms"], w02_rb["build_wall_ms"], w02_lr_oop["best_wall_ms"], w02_rr["best_wall_ms"], w02_lr_oop["cycles"], w02_rr["cycles"], w02_lr_oop["rss_mb"], w02_rr["rss_mb"]),
        ("03 OLTP DB (Pure VM 800K)", w03_lb["build_wall_ms"], w03_rb["build_wall_ms"], w03_lr["best_wall_ms"], w03_rr["best_wall_ms"], w03_lr["cycles"], w03_rr["cycles"], w03_lr["rss_mb"], w03_rr["rss_mb"]),
        ("04 8-Core vs Arc<RwLock>", w04_lb["build_wall_ms"], w04_rb["build_wall_ms"], w04_lr["best_wall_ms"], w04_rr_rwlock["best_wall_ms"], w04_lr["cycles"], w04_rr_rwlock["cycles"], w04_lr["rss_mb"], w04_rr_rwlock["rss_mb"]),
        ("04 8-Core vs AtomicI64", w04_lb["build_wall_ms"], w04_rb["build_wall_ms"], w04_lr["best_wall_ms"], w04_rr_atomic["best_wall_ms"], w04_lr["cycles"], w04_rr_atomic["cycles"], w04_lr["rss_mb"], w04_rr_atomic["rss_mb"]),
        ("05 6-Pkg vs Cargo Release", w05_lb["build_wall_ms"], w05_rb_rel["build_wall_ms"], w05_lr["best_wall_ms"], w05_rr_rel["best_wall_ms"], w05_lr["cycles"], w05_rr_rel["cycles"], w05_lr["rss_mb"], w05_rr_rel["rss_mb"]),
        ("05 6-Pkg vs Cargo Fat-LTO", w05_lb["build_wall_ms"], w05_rb_lto["build_wall_ms"], w05_lr["best_wall_ms"], w05_rr_lto["best_wall_ms"], w05_lr["cycles"], w05_rr_lto["cycles"], w05_lr["rss_mb"], w05_rr_lto["rss_mb"]),
    ]

    print(f"{'Workload':28} | {'Build L/R (ms)':>15} | {'Wall L/R (ms)':>15} | {'Mcycles L/R':>15} | {'RSS L/R (MB)':>14} | Parity")
    print("-" * 98)
    for name, bl, br, wl, wr, cl, cr, ml, mr in rows:
        print(
            f"{name:28} | {bl:6.0f} / {br:6.0f} | {wl:6.1f} / {wr:6.1f} | "
            f"{cl/1e6:6.1f} / {cr/1e6:6.1f} | {ml:5.1f} / {mr:6.1f} |  same"
        )

    print("\n--- Tail Latency Distribution (microseconds per 200-op OLTP DB request window, 3,950 windows) ---")
    print(f"Lube (Pure VM + CoW + &):  p50={w03_llat['p50_us']:.1f}us  p95={w03_llat['p95_us']:.1f}us  p99={w03_llat['p99_us']:.1f}us  p99.9={w03_llat['p999_us']:.1f}us  mean={w03_llat['mean_us']:.1f}us")
    print(f"Rust (rustc -O3 HashMap):  p50={w03_rlat['p50_us']:.1f}us  p95={w03_rlat['p95_us']:.1f}us  p99={w03_rlat['p99_us']:.1f}us  p99.9={w03_rlat['p999_us']:.1f}us  mean={w03_rlat['mean_us']:.1f}us")

    print("\n--- Tail Latency Distribution (microseconds per 4,000-order batch, 980 batches) ---")
    print(f"Lube (VM->Native gateway): p50={w01_llat['p50_us']:.1f}us  p95={w01_llat['p95_us']:.1f}us  p99={w01_llat['p99_us']:.1f}us  p99.9={w01_llat['p999_us']:.1f}us  max={w01_llat['max_us']:.1f}us")
    print(f"Rust (rustc -O3 in-proc):  p50={w01_rlat['p50_us']:.1f}us  p95={w01_rlat['p95_us']:.1f}us  p99={w01_rlat['p99_us']:.1f}us  p99.9={w01_rlat['p999_us']:.1f}us  max={w01_rlat['max_us']:.1f}us")

    out_json = os.path.abspath(args.json)
    with open(out_json, "w", encoding="utf-8") as f:
        json.dump(results, f, indent=2)
    print(f"\nSaved full benchmark results to {out_json}")


if __name__ == "__main__":
    main()
