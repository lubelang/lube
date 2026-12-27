#!/usr/bin/env python3
"""Lube vs Blood vs Kova benchmark suite.

Measures:
  1. Cold Dev Compile      (Wall ms, CPU ms, CPU %, Peak RSS MB, Binary Size KB)
  2. Cold Release Compile  (Wall ms, CPU ms, CPU %, Peak RSS MB, Binary Size KB)
     - plus Warm/Cached Release Compile comparison on representative workloads
  3. Startup Speed (hello) (Best & Median Wall ms, CPU ms, Peak RSS MB)
  4. Runtime Calculations  (Wall ms, CPU ms, CPU %, Peak RSS MB, Output Parity)

Usage:
    python3 run.py [--runs N] [--compile-runs N] [--startup-runs N] [--json results.json] [NAME ...]
"""
import argparse
import json
import math
import os
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

def _find_bin(env_key, name, fallbacks):
    if os.environ.get(env_key):
        return os.environ[env_key]
    w = shutil.which(name)
    if w:
        return w
    for fb in fallbacks:
        p = os.path.abspath(os.path.expanduser(fb))
        if os.path.isfile(p) and os.access(p, os.X_OK):
            return p
    return name


HERE = os.path.dirname(os.path.abspath(__file__))
LUBE_BIN = _find_bin("LUBE_BIN", "lube", [os.path.join(HERE, "../../lube"), "~/.lube/bin/lube"])
BLOOD_BIN = _find_bin("BLOOD_BIN", "blood", ["~/.blood/bin/blood"])
KOVA_BIN = _find_bin("KOVA_BIN", "kova", ["~/.local/bin/kova", "~/.kova/bin/kova"])

ALL_BENCHMARKS = [
    "hello",
    "fib",
    "loop",
    "sieve",
    "matmul",
    "nbody",
    "sort",
    "maps",
    "strings",
]


def run_measured(cmd, cwd=None, env=None):
    """Run cmd and capture wall time, user+sys CPU time, and peak RSS via os.wait4."""
    t0 = time.perf_counter()
    p = subprocess.Popen(
        cmd,
        cwd=cwd,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    out = p.stdout.read()
    err = p.stderr.read()
    p.stdout.close()
    p.stderr.close()
    _, status, usage = os.wait4(p.pid, 0)
    wall = time.perf_counter() - t0
    user_s = usage.ru_utime
    sys_s = usage.ru_stime
    cpu_s = user_s + sys_s
    rss_bytes = usage.ru_maxrss if sys.platform == "darwin" else usage.ru_maxrss * 1024
    code = os.waitstatus_to_exitcode(status)
    return {
        "wall_s": wall,
        "cpu_s": cpu_s,
        "user_s": user_s,
        "sys_s": sys_s,
        "cpu_pct": (cpu_s / wall * 100.0) if wall > 0 else 0.0,
        "rss_bytes": rss_bytes,
        "rss_mb": rss_bytes / 1048576.0,
        "stdout": out.decode("utf-8", errors="replace"),
        "stderr": err.decode("utf-8", errors="replace"),
        "code": code,
    }


def best_run(cmd, runs, cwd=None, env=None, warmup=1):
    first_wall_s = None
    for w in range(warmup):
        res = run_measured(cmd, cwd=cwd, env=env)
        if res["code"] != 0:
            raise RuntimeError(
                f"Command failed ({res['code']}): {' '.join(cmd)}\n"
                f"stdout: {res['stdout']}\nstderr: {res['stderr']}"
            )
        if w == 0:
            first_wall_s = res["wall_s"]
    samples = []
    for _ in range(runs):
        res = run_measured(cmd, cwd=cwd, env=env)
        if res["code"] != 0:
            raise RuntimeError(
                f"Command failed ({res['code']}): {' '.join(cmd)}\n"
                f"stdout: {res['stdout']}\nstderr: {res['stderr']}"
            )
        samples.append(res)
    best = min(samples, key=lambda r: r["wall_s"])
    best = dict(best)
    best["first_wall_s"] = first_wall_s if first_wall_s is not None else samples[0]["wall_s"]
    best["median_wall_s"] = statistics.median(r["wall_s"] for r in samples)
    best["median_cpu_s"] = statistics.median(r["cpu_s"] for r in samples)
    best["max_rss_mb"] = max(r["rss_mb"] for r in samples)
    return best


def clean_env(xdg_cache):
    env = os.environ.copy()
    env["PATH"] = f"{os.path.dirname(BLOOD_BIN)}:{os.path.dirname(KOVA_BIN)}:{env.get('PATH', '')}"
    env["XDG_CACHE_HOME"] = xdg_cache
    return env


def compile_once(target, name, work_dir, cold=True, shared_xdg=None, shared_db=None):
    """Compile one benchmark for target; return (metrics_dict, exe_path)."""
    run_tmp = tempfile.mkdtemp(prefix=f"{target}_{name}_", dir=work_dir)
    xdg = tempfile.mkdtemp(prefix="xdg_", dir=run_tmp) if cold else shared_xdg
    env = clean_env(xdg)

    if target == "lube_build":
        src = os.path.join(HERE, "lube", f"{name}.lube")
        out = os.path.join(run_tmp, name)
        res = run_measured([LUBE_BIN, "--build", src, "-o", out], env=env)
    elif target == "lube_native":
        src = os.path.join(HERE, "lube", f"{name}.lube")
        out = os.path.join(run_tmp, name)
        res = run_measured([LUBE_BIN, "--build", "--native", src, "-o", out], env=env)
    elif target == "lube_fast":
        src = os.path.join(HERE, "lube", f"{name}.lube")
        out = os.path.join(run_tmp, name)
        res = run_measured([LUBE_BIN, "--build", "--native", "--fast", src, "-o", out], env=env)
    elif target == "blood_dev":
        pkg = os.path.join(HERE, "blood", name)
        db = os.path.join(run_tmp, "db") if cold else shared_db
        out = os.path.join(run_tmp, name)
        res = run_measured([BLOOD_BIN, "build", "--db", db, "--dev", "-o", out], cwd=pkg, env=env)
    elif target == "blood_release":
        pkg = os.path.join(HERE, "blood", name)
        db = os.path.join(run_tmp, "db") if cold else shared_db
        out = os.path.join(run_tmp, name)
        res = run_measured([BLOOD_BIN, "build", "--db", db, "--release", "-o", out], cwd=pkg, env=env)
    elif target == "kova_dev":
        src = os.path.join(HERE, "kova", f"{name}.kova")
        out_dir = os.path.join(run_tmp, "out")
        os.makedirs(out_dir, exist_ok=True)
        cmd = [KOVA_BIN, "build", f"--out-dir={out_dir}"]
        if cold:
            cmd.append("--no-cache")
        cmd.append(src)
        res = run_measured(cmd, cwd=run_tmp, env=env)
        out = os.path.join(out_dir, name)
    elif target == "kova_release":
        src = os.path.join(HERE, "kova", f"{name}.kova")
        out_dir = os.path.join(run_tmp, "out")
        os.makedirs(out_dir, exist_ok=True)
        cmd = [KOVA_BIN, "build", "--release", f"--out-dir={out_dir}"]
        if cold:
            cmd.append("--no-cache")
        cmd.append(src)
        res = run_measured(cmd, cwd=run_tmp, env=env)
        out = os.path.join(out_dir, name)
    else:
        raise ValueError(f"Unknown target: {target}")

    if res["code"] != 0 or not os.path.exists(out):
        raise RuntimeError(
            f"Compile failed for {target}/{name} (code={res['code']}):\n"
            f"stdout: {res['stdout']}\nstderr: {res['stderr']}"
        )
    res["bin_bytes"] = os.path.getsize(out)
    res["bin_kb"] = res["bin_bytes"] / 1024.0
    return res, out, run_tmp


def bench_compile(target, name, runs, work_dir, keep_bin_dir, cold=True):
    """Measure cold compile across `runs` trials; copy final binary to keep_bin_dir and clean temps."""
    samples = []
    final_exe = os.path.join(keep_bin_dir, f"{target}_{name}")
    for i in range(runs):
        res, exe, run_tmp = compile_once(target, name, work_dir, cold=cold)
        if i == runs - 1:
            shutil.copy2(exe, final_exe)
        shutil.rmtree(run_tmp, ignore_errors=True)
        samples.append(res)
    best = min(samples, key=lambda r: r["wall_s"])
    return {
        "wall_ms": best["wall_s"] * 1000.0,
        "median_wall_ms": statistics.median(r["wall_s"] for r in samples) * 1000.0,
        "cpu_ms": best["cpu_s"] * 1000.0,
        "cpu_pct": best["cpu_pct"],
        "rss_mb": max(r["rss_mb"] for r in samples),
        "bin_kb": best["bin_kb"],
        "exe": final_exe,
    }


def bench_warm_release(name, work_dir):
    """Measure warm/cached release compile (stdlib cache warm, fresh rebuild) for Blood & Kova."""
    out = {}
    # Blood: warm global cache (XDG_CACHE_HOME populated once), then fresh --db (project-cold) & same --db (warm)
    b_tmp = tempfile.mkdtemp(prefix=f"warm_blood_{name}_", dir=work_dir)
    b_xdg = os.path.join(b_tmp, "xdg")
    b_db1 = os.path.join(b_tmp, "db1")
    b_db2 = os.path.join(b_tmp, "db2")
    os.makedirs(b_xdg, exist_ok=True)
    # Prime cache
    _, _, rt0 = compile_once("blood_release", name, work_dir, cold=False, shared_xdg=b_xdg, shared_db=b_db1)
    shutil.rmtree(rt0, ignore_errors=True)
    # Warm stdlib cache, fresh project db
    r_proj, _, rt1 = compile_once("blood_release", name, work_dir, cold=False, shared_xdg=b_xdg, shared_db=b_db2)
    shutil.rmtree(rt1, ignore_errors=True)
    # Same db, no-op / incremental rebuild
    r_inc, _, rt2 = compile_once("blood_release", name, work_dir, cold=False, shared_xdg=b_xdg, shared_db=b_db1)
    shutil.rmtree(rt2, ignore_errors=True)
    shutil.rmtree(b_tmp, ignore_errors=True)
    out["blood_release_stdlib_cached"] = {
        "wall_ms": r_proj["wall_s"] * 1000.0,
        "cpu_ms": r_proj["cpu_s"] * 1000.0,
        "cpu_pct": r_proj["cpu_pct"],
        "rss_mb": r_proj["rss_mb"],
    }
    out["blood_release_warm_db"] = {
        "wall_ms": r_inc["wall_s"] * 1000.0,
        "cpu_ms": r_inc["cpu_s"] * 1000.0,
        "cpu_pct": r_inc["cpu_pct"],
        "rss_mb": r_inc["rss_mb"],
    }

    # Kova: default cached build (without --no-cache) into same output dir after priming
    k_tmp = tempfile.mkdtemp(prefix=f"warm_kova_{name}_", dir=work_dir)
    k_xdg = os.path.join(k_tmp, "xdg")
    k_out = os.path.join(k_tmp, "out")
    os.makedirs(k_xdg, exist_ok=True)
    os.makedirs(k_out, exist_ok=True)
    env = clean_env(k_xdg)
    src = os.path.join(HERE, "kova", f"{name}.kova")
    # Prime
    run_measured([KOVA_BIN, "build", "--release", f"--out-dir={k_out}", src], cwd=k_tmp, env=env)
    # Warm rebuild into fresh out-dir (stdlib/module cache warm)
    k_out2 = os.path.join(k_tmp, "out2")
    os.makedirs(k_out2, exist_ok=True)
    r_kw = run_measured([KOVA_BIN, "build", "--release", f"--out-dir={k_out2}", src], cwd=k_tmp, env=env)
    # Warm rebuild into same out-dir
    r_kinc = run_measured([KOVA_BIN, "build", "--release", f"--out-dir={k_out}", src], cwd=k_tmp, env=env)
    shutil.rmtree(k_tmp, ignore_errors=True)
    out["kova_release_cached_new_out"] = {
        "wall_ms": r_kw["wall_s"] * 1000.0,
        "cpu_ms": r_kw["cpu_s"] * 1000.0,
        "cpu_pct": r_kw["cpu_pct"],
        "rss_mb": r_kw["rss_mb"],
    }
    out["kova_release_warm_out"] = {
        "wall_ms": r_kinc["wall_s"] * 1000.0,
        "cpu_ms": r_kinc["cpu_s"] * 1000.0,
        "cpu_pct": r_kinc["cpu_pct"],
        "rss_mb": r_kinc["rss_mb"],
    }
    return out


def geomean(vals):
    pos = [v for v in vals if v > 0]
    if not pos:
        return 0.0
    return math.exp(sum(math.log(v) for v in pos) / len(pos))


def get_versions():
    def ver(cmd):
        r = run_measured(cmd)
        return (r["stdout"] + r["stderr"]).strip().splitlines()[0] if (r["stdout"] + r["stderr"]).strip() else "unknown"

    return {
        "lube": ver([LUBE_BIN, "--version"]),
        "blood": ver([BLOOD_BIN, "--version"]),
        "kova": ver([KOVA_BIN, "version"]),
        "os": f"{platform.system()} {platform.mac_ver()[0]} {platform.machine()}",
        "cpus": os.cpu_count(),
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--runs", type=int, default=5, help="execution runs per benchmark (best wall counts)")
    ap.add_argument("--compile-runs", type=int, default=3, help="cold compile runs per benchmark (best wall counts)")
    ap.add_argument("--startup-runs", type=int, default=15, help="startup runs for hello")
    ap.add_argument("--json", default=os.path.join(HERE, "results.json"), help="path to save JSON results")
    ap.add_argument("names", nargs="*", help="subset of benchmarks to run")
    args = ap.parse_args()

    names = args.names or ALL_BENCHMARKS
    versions = get_versions()
    print("=== Environment ===")
    for k, v in versions.items():
        print(f"  {k:6}: {v}")
    print()

    work_dir = tempfile.mkdtemp(prefix="lbk_work_")
    bin_dir = os.path.join(work_dir, "bins")
    os.makedirs(bin_dir, exist_ok=True)

    results = {
        "meta": versions,
        "benchmarks": names,
        "cold_dev_compile": {},
        "cold_release_compile": {},
        "warm_release_compile": {},
        "startup": {},
        "runtime": {},
    }

    try:
        # 1. Cold Dev Compile (hello, nbody, all selected)
        dev_targets = ["lube_build", "blood_dev", "kova_dev"]
        print("=== 1. Cold Dev Compile (empty cache, from scratch) ===")
        print(f"{'bench':8} {'target':12} {'wall ms':>9} {'cpu ms':>9} {'cpu%':>6} {'rss MB':>8} {'bin KB':>9}")
        for name in names:
            results["cold_dev_compile"][name] = {}
            for t in dev_targets:
                m = bench_compile(t, name, args.compile_runs, work_dir, bin_dir, cold=True)
                results["cold_dev_compile"][name][t] = {k: v for k, v in m.items() if k != "exe"}
                print(f"{name:8} {t:12} {m['wall_ms']:9.1f} {m['cpu_ms']:9.1f} {m['cpu_pct']:5.0f}% {m['rss_mb']:8.1f} {m['bin_kb']:9.1f}")
        print()

        # 2. Cold Release Compile (all selected)
        rel_targets = ["lube_native", "lube_fast", "blood_release", "kova_release"]
        built_bins = {name: {} for name in names}
        print("=== 2. Cold Release Compile (empty cache, from scratch) ===")
        print(f"{'bench':8} {'target':14} {'wall ms':>9} {'cpu ms':>9} {'cpu%':>6} {'rss MB':>8} {'bin KB':>9}")
        for name in names:
            results["cold_release_compile"][name] = {}
            for t in rel_targets:
                m = bench_compile(t, name, args.compile_runs, work_dir, bin_dir, cold=True)
                built_bins[name][t] = m["exe"]
                results["cold_release_compile"][name][t] = {k: v for k, v in m.items() if k != "exe"}
                print(f"{name:8} {t:14} {m['wall_ms']:9.1f} {m['cpu_ms']:9.1f} {m['cpu_pct']:5.0f}% {m['rss_mb']:8.1f} {m['bin_kb']:9.1f}")
        print()

        # 2b. Warm/Cached Release Compile (hello & nbody if selected)
        warm_names = [n for n in ("hello", "nbody") if n in names]
        if warm_names:
            print("=== 2b. Warm / Cached Release Compile (Blood & Kova) ===")
            print(f"{'bench':8} {'mode':28} {'wall ms':>9} {'cpu ms':>9} {'cpu%':>6} {'rss MB':>8}")
            for name in warm_names:
                w = bench_warm_release(name, work_dir)
                results["warm_release_compile"][name] = w
                for mode, m in w.items():
                    print(f"{name:8} {mode:28} {m['wall_ms']:9.1f} {m['cpu_ms']:9.1f} {m['cpu_pct']:5.0f}% {m['rss_mb']:8.1f}")
            print()

        # 3. Startup Speed (hello)
        if "hello" in names:
            print(f"=== 3. Startup Speed (hello, {args.startup_runs} runs) ===")
            startup_cmds = [
                ("lube_interp", [LUBE_BIN, os.path.join(HERE, "lube", "hello.lube")]),
                ("lube_build", [os.path.join(bin_dir, "lube_build_hello")]),
                ("lube_native", [built_bins["hello"]["lube_native"]]),
                ("blood_dev", [os.path.join(bin_dir, "blood_dev_hello")]),
                ("blood_release", [built_bins["hello"]["blood_release"]]),
                ("kova_dev", [os.path.join(bin_dir, "kova_dev_hello")]),
                ("kova_release", [built_bins["hello"]["kova_release"]]),
            ]
            print(f"{'target':14} {'1st ms':>9} {'best ms':>9} {'med ms':>9} {'cpu ms':>9} {'rss MB':>8} {'bin KB':>9}")
            for label, cmd in startup_cmds:
                r = best_run(cmd, args.startup_runs)
                bsize = os.path.getsize(cmd[0]) / 1024.0
                results["startup"][label] = {
                    "first_launch_ms": r["first_wall_s"] * 1000.0,
                    "best_wall_ms": r["wall_s"] * 1000.0,
                    "median_wall_ms": r["median_wall_s"] * 1000.0,
                    "best_cpu_ms": r["cpu_s"] * 1000.0,
                    "median_cpu_ms": r["median_cpu_s"] * 1000.0,
                    "rss_mb": r["max_rss_mb"],
                    "bin_kb": bsize,
                }
                print(
                    f"{label:14} {r['first_wall_s']*1000:9.2f} {r['wall_s']*1000:9.2f} {r['median_wall_s']*1000:9.2f} "
                    f"{r['cpu_s']*1000:9.2f} {r['max_rss_mb']:8.2f} {bsize:9.1f}"
                )
            print()

        # 4. Calculations & Workloads Execution
        print(f"=== 4. Calculations & Workloads (best of {args.runs} runs) ===")
        print(f"{'bench':8} {'target':14} {'wall ms':>9} {'cpu ms':>9} {'cpu%':>6} {'rss MB':>8}  parity")
        run_targets = ["lube_interp", "lube_native", "lube_fast", "blood_release", "kova_release"]
        for name in names:
            results["runtime"][name] = {}
            ref_out = None
            nruns = args.startup_runs if name == "hello" else args.runs
            for t in run_targets:
                if t == "lube_interp":
                    cmd = [LUBE_BIN, os.path.join(HERE, "lube", f"{name}.lube")]
                else:
                    cmd = [built_bins[name][t]]
                r = best_run(cmd, nruns)
                if ref_out is None:
                    ref_out = r["stdout"]
                same = (r["stdout"] == ref_out)
                results["runtime"][name][t] = {
                    "wall_ms": r["wall_s"] * 1000.0,
                    "median_wall_ms": r["median_wall_s"] * 1000.0,
                    "cpu_ms": r["cpu_s"] * 1000.0,
                    "cpu_pct": r["cpu_pct"],
                    "rss_mb": r["max_rss_mb"],
                    "same": same,
                }
                tag = "same" if same else f"DIFF({r['stdout'].strip()!r} vs {ref_out.strip()!r})"
                print(
                    f"{name:8} {t:14} {r['wall_s']*1000:9.2f} {r['cpu_s']*1000:9.2f} "
                    f"{r['cpu_pct']:5.0f}% {r['max_rss_mb']:8.2f}  {tag}"
                )

        # Geometric mean summary across non-hello calculation benchmarks
        calc_names = [n for n in names if n != "hello"]
        if calc_names:
            print()
            print("=== 5. Geometric Mean Summary (Calculations, excluding hello) ===")
            print(f"{'target':14} {'geo wall ms':>12} {'geo cpu ms':>12} {'geo rss MB':>12}")
            for t in run_targets:
                gw = geomean([results["runtime"][n][t]["wall_ms"] for n in calc_names])
                gc = geomean([results["runtime"][n][t]["cpu_ms"] for n in calc_names])
                gm = geomean([results["runtime"][n][t]["rss_mb"] for n in calc_names])
                print(f"{t:14} {gw:12.2f} {gc:12.2f} {gm:12.2f}")

        if args.json:
            with open(args.json, "w") as f:
                json.dump(results, f, indent=2)
            print(f"\nSaved JSON results to {args.json}")
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


if __name__ == "__main__":
    main()
