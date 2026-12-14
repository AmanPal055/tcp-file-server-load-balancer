# Assignment 2 (Part A) — Link Scheduling in a Multithreaded TCP File Server

## 1. Overview
This project implements a multithreaded TCP file transfer server (`server`) and closed-loop load generator/client (`client`) in C++17 using POSIX sockets and `pthread`. The server maintains an explicit shared request queue (`std::deque<Request>`) and supports four selectable link-scheduling policies:
- **`fcfs`** — First-Come, First-Served (non-preemptive, arrival order)
- **`sjf`** — Shortest Job First (non-preemptive, smallest declared byte count first)
- **`rr`** — Byte-Quantum Round Robin (preemptive, with Rule A14 overrun escape hatch)
- **`drr`** — Deficit Round Robin (preemptive, carries unused byte allowance across rounds in `deficit` without Rule A14)

---

## 2. Build Instructions
Compile both binaries (`server` and `client`) using `make`:
```bash
make
```
This runs:
```bash
g++ -std=c++17 -pthread server.cpp -o server
g++ -std=c++17 -pthread client.cpp -o client
```
To remove compiled binaries:
```bash
make clean
```

---

## 3. Configuration File (`config.json`)
Both `server` and `client` read `config.json` (or the file specified via `--config <path>`). Every field in the `server` section is strictly validated at startup (missing fields, wrong types, or malformed JSON exit non-zero naming the offending field):

```json
{
  "server": {
    "ip": "127.0.0.1",
    "port": 9000,
    "server_threads": 4,
    "client_threads": 8
  }
}
```

| Field | Type | Meaning |
|---|---|---|
| `server.ip` | `string` | IPv4 address the server binds to and the client connects to |
| `server.port` | `int` | TCP port number |
| `server.server_threads` | `int` | Number of concurrent worker threads draining the server's scheduler queue |
| `server.client_threads` | `int` | Number of concurrent closed-loop client threads spawned during `./client load` |

---

## 4. Command-Line Arguments

### Server (`./server`)
| Flag | Required? | Description |
|---|---|---|
| `--sched <policy>` | **Required** | Scheduling policy: one of `fcfs`, `sjf`, `rr`, `drr` |
| `--quantum <Q>` | **Conditional** | Service quantum in bytes (`Q > 0`). Required when `--sched` is `rr` or `drr`; rejected with `fcfs` or `sjf` |
| `--file <path>` | **Required** | Directory of text files served by `GET` and stored into by `PUT` |
| `--p <N>` | Optional | Packetization factor: gathers up to `N` whole lines per `send()` call on `GET` (default `1`) |
| `--config <path>` | Optional | Path to JSON configuration file (default `config.json`) |
| `--metrics-out <path>` | Optional | Path where per-request CSV metrics are written on shutdown (default `metrics.csv`) |

### Client (`./client`)
```bash
./client put <local-path> [--config <path>]
./client get <name> [--config <path>]
./client load <workload-dir> --requests <N> [--config <path>]
```
- `--config <path>`: JSON configuration file (default `config.json`).
- `--requests <N>`: Total measured requests to issue across `client_threads` threads; required for `load` and rejected for `put`/`get`.

---

## 5. Stated Design Choices
1. **Acceptor–Worker Architecture & Header Timeout (A5)**:
   - A dedicated main acceptor thread accepts connections, applies a **5-second `SO_RCVTIMEO`** socket timeout so slow/silent clients cannot stall admission, parses the request line (`GET`, `PUT`, or `HEALTH`), determines the exact request size (`byte_count`), records `arrival_ns` (`CLOCK_MONOTONIC`), and pushes the `Request` into `request_queue`.
   - `HEALTH` probes are answered immediately out-of-band by the acceptor thread with `OK <queue_depth>\n` and are excluded from `metrics.csv`.
2. **Header & Body Framing (Page 3)**:
   - `read_line()` reads the header one byte at a time up to `\n`, leaving any trailing payload bytes that arrived in the same TCP segment inside the kernel socket buffer for the subsequent body reader.
3. **Preemption State Preservation (A17) & Atomic File Replacement**:
   - Each `Request` struct retains its open `client_fd`, `bytes_sent` offset, `deficit` counter, `rounds` count, `forfeited_bytes`, and `put_buffer` across preemptions.
   - On `GET`, a resumed round opens the file and seeks directly to `req.bytes_sent` (`file.seekg(req.bytes_sent, std::ios::beg)`).
   - On `PUT`, incoming bytes are accumulated in `req.put_buffer` across rounds (`min(remaining_bytes, allowance)` per round) and written to a temporary file followed by an atomic POSIX `std::rename()` upon completion so concurrent `GET` requests never observe a truncated file.
4. **Quantum Selection (`Q = 4096` bytes) & Workload Composition (A27)**:
   - We selected `Q = 4096` bytes (4 KB, within the 2–16 KB range) so that ~30 KB files require ~8–14 rounds and ~150 KB files require ~38–48 rounds.
   - Our `workload/` directory contains 5 files spanning all three size classes and both line-length regimes:
     - `small_short.txt` (1,024 B, 16 lines of 64 B)
     - `medium_short.txt` (30,720 B, 480 lines of 64 B)
     - `medium_long.txt` (30,800 B, 14 lines of 2,200 B)
     - `large_short.txt` (153,600 B, 2,400 lines of 64 B)
     - `large_long.txt` (153,600 B, 16 repeating blocks of `[2200B, 2200B, 5200B]`, where `5200 B > Q = 4096 B`)

---

## 6. Reproducing the Experiments, Tables, and Plots
To run the entire experimental suite (compiling, generating `workload/`, executing all 6 runs of 1000 requests each from A28, and printing the A28, A21, and A29 tables):
```bash
bash run_experiments.sh
```
To regenerate the summary tables from the existing CSVs:
```bash
python3 analyze_metrics.py
```
To regenerate all PNG and PDF plots (`plot_waiting_times`, `plot_throughput`, `plot_slowdown`, `plot_rr_vs_drr`):
```bash
python3 generate_plots.py
```
To recompile the PDF report (`report.pdf`):
```bash
pdflatex report.tex
```
