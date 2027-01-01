# Lube vs Bloodstat

[Bloodstat](https://github.com/ogentoai/bloodstat) 0.4.0 is a product analytics server written in Blood. Here the two paths that its speed depends on are ported to Lube: importing events, and answering the ten questions of its own `bench/questions.mjs`. There are two ports:

- **1:1** compares the languages. Each function of Bloodstat's on those paths has one in Lube that does the same job, in the same way, on the same layout of data. It is the seven files in `one_to_one/`, and the rest from this folder.
- **Tuned** shows how fast Lube gets when the code is changed to suit it. It is the files in this folder. [What it does differently](#what-the-tuned-port-does-differently) could be done in Bloodstat too, so its lead says nothing about Lube against Blood.

Both read and write Bloodstat's own files. With one thread and the same seed, the files they write are the same as Bloodstat's, byte for byte, and `run.py` fails if one isn't, or if an answer differs.

## Results

1 January 2027, Apple M5 (10 cores), 16 GB, macOS, Lube 0.1.2 with the changes these ports led to, Bloodstat's released macOS binary. A million made-up events from `bloodstat demo` (2.6 GB of JSON). Lube is built with `--build --native --fast`.

In brackets: how many times as fast as Bloodstat. Each port was measured in turn with Bloodstat, and is compared with Bloodstat's times from that same run. The Bloodstat column is from the run with the 1:1 port.

### The ten questions (ms, median of 50)

| 1 thread | Bloodstat | Lube, 1:1 | Lube, tuned |
|---|---:|---:|---:|
| Events by name | 2.78 | 2.78 (1.00x) | 1.81 (1.53x) |
| Page views per day | 3.00 | 2.78 (1.08x) | 1.90 (1.55x) |
| Visitors per day | 8.19 | 7.76 (1.06x) | 6.63 (1.23x) |
| Visitors in 30 days | 2.98 | 2.73 (1.09x) | 2.36 (1.27x) |
| Top pages | 5.31 | 4.74 (1.12x) | 3.97 (1.34x) |
| Top sources | 7.15 | 6.88 (1.04x) | 5.91 (1.20x) |
| Browsers per week | 5.05 | 4.80 (1.05x) | 2.34 (2.15x) |
| Revenue per day | 2.94 | 2.28 (1.29x) | 1.76 (1.67x) |
| Page speed, 75th percentile | 11.29 | 4.95 (2.28x) | 5.44 (2.09x) |
| Newest events | 0.17 | 0.15 (1.11x) | 0.12 (1.42x) |
| **All ten** | **48.9** | **39.9 (1.23x)** | **32.2 (1.51x)** |
| Memory | 17 MB | 18 MB | 17 MB |

| 10 threads | Bloodstat | Lube, 1:1 | Lube, tuned |
|---|---:|---:|---:|
| Events by name | 0.70 | 0.99 (0.71x) | 0.56 (1.21x) |
| Page views per day | 0.76 | 0.96 (0.80x) | 0.65 (1.15x) |
| Visitors per day | 1.96 | 2.23 (0.88x) | 1.77 (1.09x) |
| Visitors in 30 days | 0.80 | 0.88 (0.91x) | 0.73 (0.98x) |
| Top pages | 2.27 | 2.52 (0.90x) | 2.08 (1.09x) |
| Top sources | 2.45 | 2.77 (0.88x) | 2.04 (1.22x) |
| Browsers per week | 1.06 | 1.35 (0.79x) | 0.59 (1.83x) |
| Revenue per day | 0.73 | 0.86 (0.86x) | 0.47 (1.57x) |
| Page speed, 75th percentile | 6.15 | 2.20 (2.80x) | 1.65 (3.65x) |
| Newest events | 0.19 | 0.17 (1.10x) | 0.12 (1.53x) |
| **All ten** | **17.1** | **14.9 (1.14x)** | **10.7 (1.58x)** |
| Memory | 37 MB | 72 MB | 74 MB |

- **1:1, one thread:** Lube is ahead on nine questions and even on one.
- **1:1, ten threads:** Bloodstat is ahead on eight questions, where Lube has 0.71 to 0.91 times its speed. Lube's total is lower because of the percentile.
- **Tuned:** Lube is ahead on all ten with one thread, and with ten threads on all but "Visitors in 30 days", which is even.
- **Memory:** with ten threads Lube needs twice as much, as each isolate has its own.

These are times for a million events. In a quick check with 60,000 (6 runs a question, so only a rough guide), Bloodstat was faster than the 1:1 port, 5.3 ms against 9.5 for all ten on one thread, and even with the tuned one.

### Importing the events (median of 5)

| | Bloodstat | Lube, 1:1 | Lube, tuned |
|---|---:|---:|---:|
| Time, 1 thread | 5.99 s | 5.48 s (1.09x) | 5.32 s (1.12x) |
| CPU time, 1 thread | 5.1 s | 4.6 s | 4.4 s |
| Memory, 1 thread | 74 MB | 75 MB | 76 MB |
| Time, 10 threads | 2.84 s | 3.29 s (0.86x) | 2.32 s (1.29x) |
| CPU time, 10 threads | 7.9 s | 8.2 s | 7.5 s |
| Memory, 10 threads | 245 MB | 272 MB | 262 MB |

With ten threads the times vary too much to say which is faster for the 1:1 port: 2.5 to 3.4 s for Bloodstat, 2.4 to 4.0 s for Lube. A virtual machine kept one core busy during the runs. Every single time is in `results.json`.

## Which function is which

| Bloodstat | Lube | What |
|---|---|---|
| `std.json.Pull` (Blood's library) | `pull.lube` | reading JSON in one pass, 32 bytes of text at a time |
| `Vec<T>` (Blood's library) | `heap.lube` | tables that grow |
| `dict.blood` | `dict.lube` | a column's values, each stored once |
| `hot.blood` | `hot.lube` | the newest events, in memory |
| `ingest.blood` | `ingest.lube` | events from JSON into columns |
| `trouble.blood` | `trouble.lube` | errors, grouped into issues |
| `part.blood` | `part.lube` (reading), `encode.lube` (writing) | the files |
| `ids.blood`, `people.blood` | `people.lube` | numbers for people and sessions, and who is who |
| `store.blood` | `shard.lube`, `recent.lube` (adding), `store.lube` (reading) | tables, their logs, events sent twice |
| `value.blood`, `funcs.blood` | `value.lube`, `funcs.lube` | values, and what SQL functions do with them |
| `sql.blood` | `sql.lube` | the SQL parser |
| `engine.blood` | `plan.lube` (planning), `engine.lube` (working it out), `query.lube` (threads, adding up) | the answers |
| `main.blood`: `import_file`, `import_lines` | `load.lube` | the import |

Functions keep their names where they can (`Dict.intern` is `dict_intern`, `Plan.choose` is `choose`).

## Where Lube and Bloodstat differ

In both ports. Lube's machine code works on Numbers and `Bytes`, and its threads (isolates) share no values. That forces these differences:

- A struct with tables in it is a place in one `Bytes` (`heap.lube`), and a plan is written into `Bytes` before the machine code walks it.
- Bloodstat's threads share the book of people and the newest events under a lock. In Lube one isolate owns both, and the others ask it, once for every batch of events.
- Blood syncs a file with a barrier; the port uses `fsync`.

Not ported, as neither path needs it with this data: everything else a server does (HTTP, the dashboard, accounts), heatmaps, the cost of AI models, compressed uploads, reading back a log after a crash, the lock on the folder, time zones other than UTC, and the SQL that the ten questions don't use. The ports say so when they meet one of them; they don't skip it silently.

Bloodstat's times for questions are the `seconds` it reports itself, without HTTP. Lube's are measured over the same work: from the question's text to the rows of its answer.

## What the tuned port does differently

- **Grouping by one thing** goes straight from a value to its group, without first numbering the combinations within a part (`group_rows`). With more, the first of them has a shorter loop (`combine_first`).
- **Counting** keeps four counters for each group and adds them up at the end, so one event needn't wait for the one before it (`count_groups`).
- **Counting different people** does the common cases in the loop itself, without a call for each event (`engine.lube`).
- **Steps of time** that follow each other with the same value share one entry (`lane_steps`), and days and weeks are worked out without the rest of the calendar (`funcs.lube`). A time zone's offset is found by halving (`value.lube`).
- **Which values occur** is only noted where something asks for it (`lane_opt`).
- **Loops** that unpack, fill and look up do two to eight values a turn (`part.lube`, `heap.lube`, `engine.lube`).
- **Files** stay open between questions, pieces next to each other are read in one go, and the buffers are used again (`query.lube`, `part.lube`).
- **Adding up** starts from the first thread's answer, not from an empty one (`query.lube`).
- **The import** keeps each table's log open. The 1:1 port opens it for every batch, and puts it back as it was if writing fails; the tuned port doesn't put it back (`shard.lube`).

## Running it

```sh
./bloodstat demo --print --events 1000000 > ev.jsonl      # made-up events, 2.6 GB
python3 run.py --bloodstat ./bloodstat --lube ../../lube --events ev.jsonl --tmp /tmp/vs     # both ports, about 5 minutes
```

`--port 1to1` or `--port tuned` runs only one of them.
