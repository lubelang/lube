#!/usr/bin/env python3
"""Lube's web server against others: six kinds of answers, the same bytes from each.
   run.py --lube ./lube --tmp DIR [--seconds 1] [--rounds 3] [--connections 32] [--only lube,node] [--json FILE] [--quick]
   Needs wrk. Servers whose language isn't installed are left out (BLOOD, KOVA and V name those compilers, if they are not on
   the PATH). Each one runs alone, in turn, on one core (one thread of its own code), but for V and Kova, whose servers always
   use several; then Go and Rust on all cores. It fails if an answer differs from Lube's, or a request gets an error."""
import argparse, json, os, re, shutil, socket, statistics as st, subprocess, sys, time, urllib.request
A = argparse.ArgumentParser()
A.add_argument('--lube', required=True); A.add_argument('--tmp', required=True); A.add_argument('--only')
A.add_argument('--seconds', type=float, default=1); A.add_argument('--rounds', type=int, default=3)
A.add_argument('--connections', type=int, default=32); A.add_argument('--json', help='keep the results in this file')
A.add_argument('--quick', action='store_true', help='one short round, to see that everything works')
a = A.parse_args(); H = os.path.dirname(os.path.abspath(__file__)); T = os.path.abspath(a.tmp); lube = os.path.abspath(a.lube); out = a.json and os.path.abspath(a.json)
if a.quick: a.seconds, a.rounds = .5, 1
os.makedirs(T, exist_ok=True); os.chdir(H)
FORM = 'name=Blue+pen%21&price=250&count=12'
JOBS = [('text', '/'), ('route', '/hello/Ana%20Lim?greeting=Good+day'), ('form', '/form'), ('json', '/users'), ('page', '/page'), ('file', '/static/app.css')]
open(f'{T}/form.lua', 'w').write(f'wrk.method = "POST"\nwrk.body = "{FORM}"\nwrk.headers["Content-Type"] = "application/x-www-form-urlencoded"\n')

def build():
    if shutil.which('go'): subprocess.run(['go', 'build', '-o', f'{T}/go_server', '.'], cwd='go', check=True)
    if shutil.which('cargo'): subprocess.run(['cargo', 'build', '--release', '--quiet'], cwd='rust', env={**os.environ, 'CARGO_TARGET_DIR': f'{T}/target'}, check=True)
    if V: subprocess.run([V, '-prod', '-o', f'{T}/v_server', 'v'], env={**os.environ, 'VCACHE': f'{T}/vcache', 'VMODULES': f'{T}/vmodules'}, check=True)
    if KOVA: subprocess.run([KOVA, 'build', '--release', f'--out-dir={T}/kova', 'kova/server.kova'], stdout=subprocess.DEVNULL, check=True)
    if BLOOD: subprocess.run([BLOOD, 'build', '.', '--release', '-o', f'{T}/blood_server'], cwd='blood', stdout=subprocess.DEVNULL, check=True)
def compiler(name): return shutil.which(os.environ.get(name.upper(), name)) or next((p for p in [os.path.expanduser(f'~/.{name}/bin/{name}')] if os.path.exists(p)), None)
V, KOVA, BLOOD = compiler('v'), compiler('kova'), compiler('blood')
rust, N = f'{T}/target/release/vs_http', str(os.cpu_count())
SERVERS = {   # name: (command before the port, after it, environment)
    'Lube': ([lube, 'server.lube'], [], {}), 'Node': (['node', 'node.mjs'], [], {}), 'Bun': (['bun', 'bun.mjs'], [], {}),
    'Deno': (['deno', 'run', '-A', 'deno.mjs'], [], {}), 'Go': ([f'{T}/go_server'], [], {'GOMAXPROCS': '1'}),
    'Rust (axum)': ([rust], [], {}), 'Python': ([sys.executable, 'server.py'], [], {}),
    'Blood': ([f'{T}/blood_server'], [], {}), 'Kova *': ([f'{T}/kova/server'], [], {}), 'V *': ([f'{T}/v_server'], [], {})}   # (*: on several cores)
EXTRA = {     # (only some jobs)
    **{f'{k}, bare': (c, d, {**e, 'BARE': '1'}) for k, (c, d, e) in SERVERS.items() if k != 'Lube'},
    'Go, all cores': ([f'{T}/go_server'], [], {}), 'Rust (axum), all cores': ([rust], [N], {})}

def port():
    s = socket.socket(); s.bind(('127.0.0.1', 0)); n = s.getsockname()[1]; s.close(); return n
def cpu(pid):   # seconds of processor time so far
    t = subprocess.check_output(['ps', '-o', 'cputime=' if sys.platform != 'darwin' else 'time=', '-p', str(pid)], text=True).strip()
    return sum(float(x) * 60 ** i for i, x in enumerate(reversed(re.split('[:-]', t))))
def rss(pid): return int(subprocess.check_output(['ps', '-o', 'rss=', '-p', str(pid)], text=True)) / 1024
def ask(p, path):
    r = urllib.request.urlopen(urllib.request.Request(f'http://127.0.0.1:{p}{path}', FORM.encode() if path == '/form' else None), timeout=5)
    h = {k.lower(): v for k, v in r.headers.items() if k.lower() in KEPT}; return r.status, r.read(), h
KEPT = ('content-type', 'cache-control', 'content-length', 'content-security-policy', 'x-content-type-options', 'referrer-policy', 'cross-origin-opener-policy', 'cross-origin-resource-policy', 'x-frame-options')
MS = {'us': 1e-3, 'ms': 1, 's': 1e3}
def load(p, name, path, seconds, many=False):   # (many: more to ask with, for a server on all cores)
    cmd = ['wrk', '-t5' if many else '-t2', f'-c{a.connections * (4 if many else 1)}', f'-d{max(1, round(seconds))}s', '--latency'] + (['-s', f'{T}/form.lua'] if name == 'form' else []) + [f'http://127.0.0.1:{p}{path}']
    o = subprocess.check_output(cmd, text=True)
    if 'Non-2xx' in o or 'Socket errors' in o: raise SystemExit(f'{name}: {o}')
    lat = {q: float(v) * MS[u] for q, v, u in re.findall(r'^\s+(50|99)%\s+([\d.]+)(us|ms|s)$', o, re.M)}
    return int(re.search(r'(\d+) requests in', o)[1]), float(re.search(r'Requests/sec:\s+([\d.]+)', o)[1]), lat['50'], lat['99']
want = {}
def turn(who, jobs, res):
    cmd, after, env = {**SERVERS, **EXTRA}[who]; p = port()
    s = subprocess.Popen([*cmd, str(p), *after], env={**os.environ, **env}, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(200):
            try: socket.create_connection(('127.0.0.1', p), .2).close(); break
            except OSError: time.sleep(.05)
        for name, path in JOBS:
            got = ask(p, path)
            if 'bare' in who: got = got[:2] + ({k: v for k, v in want[name][2].items() if k in KEPT[:3]},) if got[2].keys() == set(KEPT[:3]) else got
            if who == 'Lube': want.setdefault(name, got)
            w = want[name] if 'bare' not in who else want[name][:2] + ({k: v for k, v in want[name][2].items() if k in KEPT[:3]},)
            if got != w: raise SystemExit(f'{who} answers {name} differently:\n{got}\n{w}')
        idle = rss(s.pid)
        for name, path in jobs:
            load(p, name, path, 1, 'all' in who)   # (compilers that work while it runs get a second first)
            c = cpu(s.pid); n, rps, p50, p99 = load(p, name, path, a.seconds, 'all' in who); c = cpu(s.pid) - c
            res.setdefault(who, {}).setdefault(name, []).append(dict(rps=rps, p50_ms=p50, p99_ms=p99, cpu_us=c / n * 1e6))
        res[who].setdefault('_rss', []).append(dict(idle_mb=idle, loaded_mb=rss(s.pid)))
    finally:
        s.terminate()
        try: s.wait(5)
        except subprocess.TimeoutExpired: s.kill(); s.wait()
build()
have = [k for k, (c, _, _) in SERVERS.items() if (shutil.which(c[0]) or os.path.exists(c[0])) and (not a.only or k.split()[0].lower() in ('lube', *a.only.lower().split(',')))]
res = {}
for r in range(a.rounds):   # Lube first in the first round (its answers are the ones to match), then each round starts one further on
    for k in have[r % len(have):] + have[:r % len(have)]: turn(k, JOBS, res)
    for k in EXTRA:
        if k.split(',')[0] in have: turn(k, [JOBS[0]] if 'bare' in k else [JOBS[0], JOBS[4]], res)
if out: json.dump(dict(seconds=a.seconds, rounds=a.rounds, connections=a.connections, cores=os.cpu_count(), runs=res), open(out, 'w'), indent=1)
med = lambda k, j, f: st.median(x[f] for x in res[k][j])
def table(title, f, fmt, names, jobs=[j for j, _ in JOBS]):
    print(f'\n{title}\n\n| | ' + ' | '.join(jobs) + ' |\n|---|' + '---:|' * len(jobs))
    for k in names: print(f'| {k} | ' + ' | '.join(fmt(med(k, j, f)) for j in jobs) + ' |')
table('Requests a second', 'rps', lambda x: f'{x:,.0f}', have)
table('Processor time for a request (microseconds)', 'cpu_us', lambda x: f'{x:.1f}', have)
table('Half of the answers took at most (ms)', 'p50_ms', lambda x: f'{x:.2f}', have)
table('99 of 100 took at most (ms)', 'p99_ms', lambda x: f'{x:.2f}', have)
ex = [k for k in EXTRA if k in res]
table('Plain text without the security headers', 'rps', lambda x: f'{x:,.0f}', [k for k in ex if 'bare' in k], ['text'])
table('All cores (5 threads ask, over 4 times the connections)', 'rps', lambda x: f'{x:,.0f}', [k for k in ex if 'all' in k], ['text', 'page'])
print('\nMemory (MB): at the start, and after all jobs\n')
for k in have: print(f"| {k} | {st.median(x['idle_mb'] for x in res[k]['_rss']):.0f} | {st.median(x['loaded_mb'] for x in res[k]['_rss']):.0f} |")
print('\nSpread of requests a second (lowest to highest round, in % of the median)')
for k in have: print(k, {j: f"{(min(x['rps'] for x in res[k][j]) / med(k, j, 'rps') - 1) * 100:+.0f} {(max(x['rps'] for x in res[k][j]) / med(k, j, 'rps') - 1) * 100:+.0f}" for j, _ in JOBS})
