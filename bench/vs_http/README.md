# Lube's web server against others

Ten web servers give the same six answers, and [wrk](https://github.com/wg/wrk) asks for them:

| | the request | what the server does |
|---|---|---|
| text | `GET /` | answers "Hello, World!" |
| route | `GET /hello/Ana%20Lim?greeting=Good+day` | takes a name from the path and a field from the query |
| form | `POST /form` | reads a form's three fields and multiplies two of them |
| json | `GET /users` | writes 20 objects as JSON (1.5 KB) |
| page | `GET /page` | writes a table of 100 rows as HTML, each text escaped (7.7 KB) |
| file | `GET /static/app.css` | reads a file of 8 KB and sends it |

Each server is written the way its language does it with what comes with it: Lube's `web` and `json`, Node's `http`, `Bun.serve`, `Deno.serve`, Go's `net/http`, Python's `http.server`, Blood's `http` package, Kova's `std::http` and V's `veb`. Rust, which has none of its own, uses axum.

## Results

Apple M5 (10 cores), macOS 26.7.1, 2 January 2027. Lube 0.1.3 and the work after it, Node 24.11, Bun 1.4.3, Deno 2.9.8, Go 1.27.5, Rust 1.99 with axum 0.8.9, Python 3.15.2, Blood 0.0.23, Kova 0.2.0, V 0.5.3, wrk 4.2.0. The median of three rounds.

- **Blood is the fastest in all six by processor time**, and Rust is ahead of Lube or level with it in all but the file.
- **Lube is close behind them for text, routes and forms** (within 18% of Blood's processor time), and ahead of Bun, Go, Deno, Node and Python there.
- **JSON**: Lube is fourth, after Blood, Rust and Bun.
- **The HTML page is where Lube loses most**: it takes 3.4 times Blood's processor time and 3 times Rust's. Go and Bun are ahead of it too; Deno, Node and Python are behind.
- **The file**: Lube takes the least processor time after Blood. Bun, Rust, Blood and V answer more requests a second; all of them but Blood use more than four cores to do so. The slowest 1 in 100 of Lube's answers took 2.3 ms or more, longer than all but Python's and Kova's.

### Processor time for a request (microseconds; less is better)

| | text | route | form | json | page | file |
|---|---:|---:|---:|---:|---:|---:|
| **Lube** | 4.7 | 5.0 | 5.3 | 6.7 | 27.2 | 14.8 |
| Blood | 4.3 | 4.3 | 4.5 | 5.3 | 7.9 | 13.0 |
| Rust (axum) | 4.5 | 5.0 | 5.2 | 5.5 | 8.9 | 49.9 |
| Bun | 4.9 | 5.4 | 6.2 | 5.8 | 25.7 | 49.2 |
| Go | 6.8 | 7.1 | 7.9 | 9.4 | 21.4 | 19.0 |
| Deno | 8.3 | 9.4 | 9.5 | 9.4 | 29.9 | 61.8 |
| Node | 8.2 | 8.1 | 9.9 | 10.3 | 34.5 | 54.1 |
| Python | 31.9 | 33.2 | 35.2 | 34.4 | 64.7 | 106.7 |
| Kova \* | 55.5 | 54.6 | 55.0 | 58.7 | 57.6 | 101.7 |
| V \* | 38.6 | 60.7 | 58.1 | 90.4 | 145.5 | 94.4 |

### Requests a second (more is better)

| | text | route | form | json | page | file |
|---|---:|---:|---:|---:|---:|---:|
| **Lube** | 213,204 | 197,091 | 187,315 | 148,281 | 36,461 | 65,774 |
| Blood | 228,367 | 226,777 | 222,268 | 177,563 | 124,746 | 76,274 |
| Rust (axum) | 222,006 | 192,677 | 189,147 | 179,386 | 111,786 | 90,873 |
| Bun | 203,886 | 187,536 | 162,153 | 174,736 | 40,667 | 97,290 |
| Go | 147,015 | 139,001 | 125,990 | 105,380 | 46,829 | 52,055 |
| Deno | 121,056 | 105,539 | 105,287 | 105,981 | 33,708 | 60,425 |
| Node | 125,492 | 124,692 | 101,522 | 96,824 | 28,945 | 46,375 |
| Python | 43,900 | 40,235 | 36,197 | 37,245 | 17,698 | 20,278 |
| Kova \* | 106,980 | 108,084 | 107,748 | 106,125 | 104,831 | 65,348 |
| V \* | 140,052 | 102,305 | 104,746 | 70,852 | 43,916 | 67,352 |

\* on about six cores; all others on one, with two exceptions. For the file, Node used 2.5 cores, Deno 3.7, Rust 4.5 and Bun 4.8, as they read files on other threads. Python used 1.1 to 1.4, and 2.2 for the file.

### 99 of 100 answers took at most (milliseconds)

| | text | route | form | json | page | file |
|---|---:|---:|---:|---:|---:|---:|
| **Lube** | 0.29 | 0.36 | 0.33 | 0.42 | 1.70 | 2.34 |
| Blood | 0.26 | 0.26 | 0.27 | 0.45 | 0.50 | 0.84 |
| Rust (axum) | 0.17 | 0.50 | 0.38 | 0.21 | 0.32 | 0.54 |
| Bun | 0.29 | 0.33 | 0.41 | 0.36 | 1.74 | 0.70 |
| Go | 0.48 | 0.50 | 0.57 | 0.70 | 1.41 | 1.54 |
| Deno | 0.32 | 0.40 | 0.37 | 0.36 | 1.40 | 1.69 |
| Node | 0.67 | 0.50 | 0.62 | 0.65 | 2.18 | 1.39 |
| Python | 4.42 | 3.05 | 8.56 | 7.44 | 38.72 | 3.94 |
| Kova \* | 2.52 | 4.00 | 5.31 | 6.15 | 5.62 | 6.88 |
| V \* | 0.89 | 1.21 | 1.29 | 1.77 | 2.41 | 1.73 |

### Memory (MB)

| | at the start | after all six |
|---|---:|---:|
| Lube | 3 | 4 |
| Blood | 2 | 2 |
| Rust (axum) | 2 | 4 |
| Bun | 19 | 61 |
| Go | 11 | 16 |
| Deno | 46 | 118 |
| Node | 57 | 136 |
| Python | 22 | 25 |
| Kova \* | 3 | 35 |
| V \* | 5 | 38 |

### What the six security headers cost (plain text, requests a second)

Lube always sends them, so it has no number without them.

| | with the headers | without |
|---|---:|---:|
| Blood | 228,367 | 266,668 |
| Rust (axum) | 222,006 | 228,318 |
| Bun | 203,886 | 216,103 |
| Go | 147,015 | 170,343 |
| Deno | 121,056 | 189,489 |
| Node | 125,492 | 138,039 |
| Python | 43,900 | 48,330 |
| Kova \* | 106,980 | 106,539 |
| V \* | 140,052 | 176,480 |

### Before and after

Lube's processor time for a request (microseconds), measured in the same session: release 0.1.3, where the program had to write its JSON itself, and now, with faster HTML and the `json` package.

| | text | route | form | json | page | file |
|---|---:|---:|---:|---:|---:|---:|
| Lube 0.1.3 | 4.6 | 4.8 | 5.3 | 9.7 | 79.6 | 15.2 |
| Lube now | 4.7 | 5.0 | 5.3 | 6.7 | 27.2 | 14.8 |

On all cores, Go answers 171,751 texts and 71,827 pages a second, and Rust 186,449 and 171,700. wrk runs on the same machine and takes up to five of its cores then, so this is not the most they can do. Lube's server has one thread, and was not measured this way.

`results.json` has every round.

## How it measures

- **The same answers.** Before it is measured, every server must give Lube's status, body and headers for all six requests, or `run.py` stops. Lube's web server always sends six security headers (Content-Security-Policy and five more). The others send them too, as their programs add them. A table above shows what those cost the others.
- **One core.** Lube's server runs on one thread. Node, Bun, Deno, Python and Blood are run as they are, one process each; Go is held to one thread of its own code with `GOMAXPROCS=1`, and axum to one worker. Some still use other threads for part of the work, mostly to read files: the results say where. Then compare processor time.
- **Kova and V (\*) can't be held to one core**: on macOS, Kova's server gives each connection a thread, and V's starts one for each core. So compare their processor time for a request with the others', not their requests a second.
- **In turn.** Every round runs each server alone, and starts with another one. Each job has a second to warm up before it is measured. The tables show the median of the rounds.
- wrk asks from two threads, over 32 connections that stay open, on the same machine.

```sh
python3 bench/vs_http/run.py --lube ./lube --tmp /tmp/vs_http            # everything: about 8 minutes (--json FILE keeps the results)
python3 bench/vs_http/run.py --lube ./lube --tmp /tmp/vs_http --quick    # one short round, to see that it all works
python3 bench/vs_http/run.py --lube ./lube --tmp /tmp/vs_http --only go,node
```

It needs wrk. Languages that aren't installed are left out; `BLOOD=`, `KOVA=` and `V=` name those compilers if they are not on the PATH.
