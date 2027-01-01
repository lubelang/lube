#!/usr/bin/env python3
"""Bloodstat (Blood) against its two ports to Lube: importing events, and its ten benchmark questions.
   run.py --bloodstat ./bloodstat --lube ./lube --events ev.jsonl --tmp DIR [--port 1to1|tuned] [--rounds 5] [--times 25]
   1to1: each function as in Bloodstat (the files in one_to_one/, and the rest from here). tuned: the files here.
   Everything runs one after the other, each port and Bloodstat in turn. It fails if a part file or an answer differs."""
import argparse, datetime as D, filecmp, json, os, shutil, statistics as st, subprocess, sys, time, urllib.request
A = argparse.ArgumentParser()
for k in ('bloodstat', 'lube', 'events', 'tmp'): A.add_argument('--' + k, required=True)
A.add_argument('--port', choices=('1to1', 'tuned'), help='only this port (else both, one after the other)')
A.add_argument('--rounds', type=int, default=5, help='imports by each program, on each number of threads')
A.add_argument('--times', type=int, default=25, help='how often each question is asked, in each of two rounds')
A.add_argument('--json', default='results.json')
a = A.parse_args(); H = os.path.dirname(os.path.abspath(__file__)); T = os.path.abspath(a.tmp); os.makedirs(T, exist_ok=True)
lube, blood, events, N = os.path.abspath(a.lube), os.path.abspath(a.bloodstat), os.path.abspath(a.events), os.cpu_count()
month = D.datetime.now(D.timezone.utc).date() - D.timedelta(30); V = "event = '$pageview'"
Q = [('Events by name', "SELECT event, count() FROM events GROUP BY event ORDER BY count() DESC"),
 ('Page views per day', f"SELECT toStartOfDay(timestamp) AS day, count() FROM events WHERE {V} GROUP BY day ORDER BY day"),
 ('Visitors per day', f"SELECT toStartOfDay(timestamp) AS day, count(DISTINCT person_id) FROM events WHERE {V} GROUP BY day ORDER BY day"),
 ('Visitors in 30 days', f"SELECT count(DISTINCT person_id) FROM events WHERE timestamp >= toDateTime('{month} 00:00:00')"),
 ('Top pages', f"SELECT properties.$pathname AS page, count() AS views, count(DISTINCT person_id) AS visitors FROM events WHERE {V} GROUP BY page ORDER BY views DESC LIMIT 10"),
 ('Top sources', "SELECT properties.$referring_domain AS source, count(DISTINCT person_id) AS visitors FROM events GROUP BY source ORDER BY visitors DESC LIMIT 10"),
 ('Browsers per week', "SELECT toStartOfWeek(timestamp) AS week, properties.$browser AS browser, count() FROM events GROUP BY week, browser ORDER BY week, browser"),
 ('Revenue per day', "SELECT toStartOfDay(timestamp) AS day, sum(toFloat(properties.amount)) FROM events WHERE event = 'order paid' GROUP BY day ORDER BY day"),
 ('Page speed, 75th percentile', "SELECT quantile(0.75)(toFloat(properties.$web_vitals_LCP_value)) FROM events WHERE event = '$web_vitals'"),
 ('Newest events', "SELECT timestamp, event, distinct_id FROM events ORDER BY timestamp DESC LIMIT 100")]
open(f'{T}/questions.txt', 'w').write('\n'.join(q for _, q in Q) + '\n')

def env(w): return {**os.environ, 'TZ': 'UTC', 'BLOOD_THREADS': str(w), 'BLOODSTAT_KEY': 'k'}
def run(cmd, w=1):
    t = time.perf_counter(); p = subprocess.Popen(cmd, env=env(w), stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out = p.stdout.read().decode(); _, s, r = os.wait4(p.pid, 0); p.returncode = s
    if s: raise SystemExit(f'{cmd} failed: {out[-800:]}')
    return dict(wall_s=time.perf_counter() - t, cpu_s=r.ru_utime + r.ru_stime, rss_mb=r.ru_maxrss / (1 if sys.platform == 'darwin' else 1 / 1024) / (1 << 20))
def size(d): return sum(os.path.getsize(os.path.join(p, f)) for p, _, fs in os.walk(d) for f in fs) / 1e6
def load(who, w):
    d = f'{T}/{who}'; shutil.rmtree(d, ignore_errors=True); os.makedirs(d); shutil.copy(f'{T}/seed/seed', d); os.sync(); time.sleep(2)
    r = run([blood, 'import', events, '--data', d] if who == 'bloodstat' else [f'{T}/load', events, d, str(w)], w); r['disk_mb'] = size(d); return r
def bloodstat(w):
    port = '7893'; p = subprocess.Popen([blood, '--data', f'{T}/bloodstat', '--port', port], env=env(w), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    def ask(q):
        r = urllib.request.Request(f'http://localhost:{port}/api/projects/1/query/', json.dumps({'query': {'kind': 'HogQLQuery', 'query': q}, 'refresh': 'force_blocking'}).encode(), {'authorization': 'Bearer k', 'content-type': 'application/json'})
        return json.load(urllib.request.urlopen(r))
    try:
        for _ in range(200):
            try: urllib.request.urlopen(f'http://localhost:{port}/health'); break
            except OSError: time.sleep(.05)
        qs = [dict(answer=ask(q)['results'], runs=[ask(q)['seconds'] * 1000 for _ in range(a.times)]) for _, q in Q]
    finally:
        p.terminate(); _, p.returncode, r = os.wait4(p.pid, 0)
    return dict(questions=qs, rss_mb=r.ru_maxrss / (1 if sys.platform == 'darwin' else 1 / 1024) / (1 << 20))
def lubeq(w):
    r = run([f'{T}/query', f'{T}/lube', str(w), str(a.times), f'{T}/q.json', f'{T}/questions.txt']); return dict(questions=json.load(open(f'{T}/q.json'))['questions'], rss_mb=r['rss_mb'])
def norm(v):
    if isinstance(v, str) and len(v) > 10 and v[10:11] in 'T ' and v[4] == '-':
        t = D.datetime.fromisoformat(v.replace('Z', '+00:00')); t = t if t.tzinfo else t.replace(tzinfo=D.timezone.utc)
        return t.strftime('%Y-%m-%d') if t.time() == D.time() else int(t.timestamp())
    return '' if v is None else v
def same(x, y):   # (the same rows, in any order where the order says nothing; sums to 1e-9 of their size)
    x, y = (sorted([[norm(c) for c in r] for r in z], key=json.dumps) for z in (x, y))
    num = lambda c: isinstance(c, (int, float)) and not isinstance(c, bool)
    return len(x) == len(y) and all(len(r) == len(s) and all(c == d or (num(c) and num(d) and abs(c - d) <= 1e-9 * max(abs(c), abs(d))) for c, d in zip(r, s)) for r, s in zip(x, y))

ALL, good = {}, True
for port in (a.port,) if a.port else ('1to1', 'tuned'):
    src = f'{T}/src_{port}'; shutil.rmtree(src, ignore_errors=True); os.makedirs(src)
    for d in [H] + [f'{H}/one_to_one'] * (port == '1to1'):
        for f in os.listdir(d):
            if f.endswith('.lube'): shutil.copy(f'{d}/{f}', src)
    for n in ('load', 'query'): run([lube, '--build', '--native', '--fast', f'{src}/{n}.lube', '-o', f'{T}/{n}'])
    print(f'\n======== the {port} port ========', flush=True)
    R = ALL[port] = dict(date=str(D.date.today()), threads=N, load=os.getloadavg(), ingest={}, queries={})

    # ---------- importing ----------
    run(['/bin/sh', '-c', f'cat "{events}" > /dev/null'])   # (the file is in memory for both)
    shutil.rmtree(f'{T}/seed', ignore_errors=True)
    run([blood, 'import', f'{H}/one.jsonl', '--data', f'{T}/seed'])   # both get the seed of this folder: then their files can be compared
    for w in (N, 1):
        rs = {'bloodstat': [], 'lube': []}
        for k in range(a.rounds):
            for who in sorted(rs, reverse=k % 2 == 1): rs[who].append(load(who, w))
        for who, v in rs.items():
            m = R['ingest'][f'{who}_{w}'] = {k: st.median(r[k] for r in v) for k in v[0]}; m['all'] = sorted(round(r['wall_s'], 3) for r in v)
            print('import', who, w, {k: x if k == 'all' else round(x, 2) for k, x in m.items()}, flush=True)
    files = sorted(os.path.relpath(os.path.join(p, f), f'{T}/bloodstat') for p, _, fs in os.walk(f'{T}/bloodstat/parts') for f in fs) + ['people.ids', 'sessions.ids', 'people.merges']
    bad = [f for f in files if not os.path.exists(f'{T}/lube/{f}') or not filecmp.cmp(f'{T}/bloodstat/{f}', f'{T}/lube/{f}', shallow=False)]
    R['files'] = dict(compared=len(files), different=bad); print(len(files), 'files compared (1 thread),', 'DIFFERENT: ' + str(bad) if bad else 'all the same')

    # ---------- the questions ----------
    R['same_answers'] = True
    for w in (1, N):
        b, l, b2, l2 = bloodstat(w), lubeq(w), bloodstat(w), lubeq(w)
        print(f'\n{w} threads: ms, median of {2 * a.times}'.ljust(38) + 'Bloodstat     Lube  Bloodstat / Lube')
        for x, y in ((b, b2), (l, l2)):
            for p, q in zip(x['questions'], y['questions']): p['runs'] = [round(r, 4) for r in p['runs'] + q['runs']]; p['median'] = st.median(p['runs'])
            x['rss_mb'] = max(x['rss_mb'], y['rss_mb']); x['total'] = sum(q['median'] for q in x['questions'])
        for (n, _), p, q in zip(Q, b['questions'], l['questions']):
            ok = same(p['answer'], q['answer']); R['same_answers'] &= ok
            print(f"{n:38}{p['median']:8.2f} {q['median']:8.2f} {p['median'] / q['median']:8.2f}x" + ('' if ok else '  DIFFERENT ANSWER'))
            for z in (p, q): del z['answer']
        print(f"{'All ten':38}{b['total']:8.2f} {l['total']:8.2f} {b['total'] / l['total']:8.2f}x\n{'Memory (MB)':38}{b['rss_mb']:8.0f} {l['rss_mb']:8.0f}", flush=True)
        R['queries'][f'bloodstat_{w}'], R['queries'][f'lube_{w}'] = b, l
    print('\nanswers:', 'all the same' if R['same_answers'] else 'DIFFER'); good &= R['same_answers'] and not bad
json.dump(ALL, open(a.json, 'w'), indent=1)
sys.exit(0 if good else 1)
