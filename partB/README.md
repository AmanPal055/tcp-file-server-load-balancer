# COL7524 — Assignment 2 (Part B)
## Load Balancing, Health Checking, and Fault Resilience

**Entry Numbers:** `2026MCS2258` and `2026MCS2655`

---

## 1. Overview
This repository implements a concurrent, transparent Layer-4/Layer-7 reverse proxy Load Balancer for the multithreaded file servers developed in Part A.

Key features include:
- **Wire Protocol Transparency (B1, B2):** Transparently proxies `GET`, `PUT`, and `HEALTH` requests without modifying the Part A client binary.
- **Concurrent Dispatch (B4):** Concurrently dispatches incoming client connections using multithreaded workers and POSIX `poll()`.
- **Independent Health Checking (B7–B10):** Dedicated per-backend background threads probe backends every `health_interval_ms` using `HEALTH\n`, logging RTT, status, and queue depth to a CSV telemetry log (`health.log`).
- **Two Selection Algorithms (B11, B12):**
  1. `--algo probe`: Probe-cadence snapshot algorithm reading reported queue depths.
  2. `--algo realtime`: Real-time in-flight algorithm tracking active requests dynamically at the proxy.
  3. *(Baseline `--algo rr` also supported).*
- **Failure Signaling (B6, B14):** Returns `ERR <reason>\n` if backend drops before emitting any response bytes; cleanly closes client connection on mid-stream failure.
- **Graceful Shutdown (B5):** Drains active exchanges on `SIGINT` or `SIGTERM` and prints per-backend dispatch counts.

---

## 2. Configuration File Format
Both parts read `config.json`. The Part B configuration file contains both `server` and `load_balancer` sections:

```json
{
  "server": {
    "ip": "127.0.0.1",
    "port": 8000,
    "server_threads": 4,
    "client_threads": 8
  },
  "load_balancer": {
    "ip": "127.0.0.1",
    "port": 8000,
    "health_interval_ms": 1000,
    "backends": [
      { "ip": "127.0.0.1", "port": 9001 },
      { "ip": "127.0.0.1", "port": 9002 },
      { "ip": "127.0.0.1", "port": 9003 },
      { "ip": "127.0.0.1", "port": 9004 }
    ]
  }
}
```

*Note: In accordance with Rule B2, the client reads `server.ip` and `server.port` from `config.json`. Setting `server.port = 8000` allows the unmodified Part A client to communicate directly with the Load Balancer.*

---

## 3. Directory Layout & Prerequisites
Part A and Part B are submitted as two separate zip archives per the assignment specification:
```text
Assignment_2/
├── partA/                   (Contains Part A server & client)
│   ├── server               (Built via 'make' in partA/)
│   └── workload/            (Workload files)
└── partB/                   (Contains Load Balancer)
    ├── load_balancer
    └── client_verifier
```

- **Sibling Layout (Standard):** When extracted as sibling folders `partA/` and `partB/`, `start_backends.sh` automatically invokes `../partA/server`.
- **Standalone Layout:** If running `partB/` independently without a sibling `partA/` folder, simply copy or symlink the compiled `server` binary into `partB/` (or export `export SERVER_BIN=/path/to/server`), and `start_backends.sh` will automatically locate and run it.

---

## 4. Build Instructions
To build both the load balancer and the client-side failure verifier:
```bash
make clean
make
```
This produces:
- `./load_balancer` — Concurrent Layer-4/Layer-7 reverse proxy
- `./client_verifier` — Multithreaded client-side failure verifier for Rule B14 (evaluates `ERR` messages, short reads, and mid-exchange aborts)

---

## 5. Running the System

### Step 1: Start the 4 Backend Servers
Run the provided helper script:
```bash
./start_backends.sh --sched fcfs
```
This script provisions 4 backends:
- Backend 1 (`127.0.0.1:9001`) with `server_threads = 1` (deliberately slow worker, B13)
- Backends 2, 3, 4 (`127.0.0.1:9002`--`9004`) with `server_threads = 4` each

### Step 2: Start the Load Balancer
Start the load balancer selecting either algorithm:
```bash
# Using Probe-Cadence (Queue Depth Snapshot)
./load_balancer --algo probe --config config.json --health-log health.log

# OR using Real-Time In-Flight Connections
./load_balancer --algo realtime --config config.json --health-log health.log
```

### Step 3: Run Client Requests
Use the unmodified Part A client binary:
```bash
# Single PUT request
../partA/client put ../partA/workload/small_short.txt --config config.json

# Single GET request
../partA/client get small_short.txt --config config.json

# Multithreaded closed-loop load benchmark (N = 1000 requests)
../partA/client load ../partA/workload --requests 1000 --config config.json
```

### Step 4: Graceful Shutdown
To stop the load balancer, send `SIGINT` (`Ctrl+C`):
```bash
kill -INT <lb_pid>
```
The load balancer will drain all active in-flight requests and output the per-backend request dispatch summary.

To stop all 4 backend servers:
```bash
./stop_backends.sh
```

---

## 6. Health-Check Architecture & Selection Algorithms

### Health-Check Design (B7–B10)
- **Independent Cadence:** 4 independent background threads probe each backend concurrently every `health_interval_ms` ($1000\text{ ms}$). Slow or dead backends never block probes to other backends.
- **Queue Depth Tracking:** Probes issue `HEALTH\n` and parse `OK <queue_depth>\n`.
- **Telemetry Schema:** Every probe appends a record to the health log CSV:
  ```csv
  timestamp,backend,status,rtt_ms,queue_depth
  ```
- **Dynamic Pool Management:** Unreachable backends are immediately marked `down` and excluded from routing; once they answer again, they are automatically restored to rotation.

### Selection Algorithms (B11–B12)
1. **Probe-Cadence (`--algo probe`):** Dispatches to the healthy backend with the minimum reported queue depth from the last `HEALTH` snapshot. Between $1000\text{ ms}$ probes, the snapshot is static.
2. **Real-Time (`--algo realtime`):** Dispatches to the healthy backend with the minimum active in-flight connections tracked dynamically at the load balancer via atomic counters upon every client dispatch and disconnect.

---

## 7. Reproducing Experiments & Plots
To automatically reproduce all Part B experiments (B13 imbalance and B14 fault injection), analyze metrics, and generate the plots:

```bash
# 1. Run all experiments
./run_b_experiments.sh

# 2. Print quantitative analysis and latency metrics
python3 analyze_b_metrics.py

# 3. Generate figures (PNG and PDF)
python3 generate_b_plots.py

# 4. Compile the 4-page LaTeX report
pdflatex report.tex
```

---

## 8. Deliverables File Index
- `load_balancer.cpp` — Main Load Balancer source code
- `client_verifier.cpp` — Client-side outcome and failure verifier for Rule B14
- `Makefile` — Build system
- `config.json` — System configuration file
- `start_backends.sh` — Script to launch the 4 backend server instances
- `stop_backends.sh` — Script to gracefully stop all backend instances
- `run_b_experiments.sh` — Automated experiment runner for B13 and B14
- `analyze_b_metrics.py` — Metric analysis and latency computation script
- `generate_b_plots.py` — Publication-grade plotting script
- `client_fault_summary.txt` — Verified client failure breakdown for B14
- `health_probe.log` — Telemetry log from `--algo probe` run
- `health_realtime.log` — Telemetry log from `--algo realtime` run
- `health_fault.log` — Telemetry log from B14 fault injection run
- `plot_b13_distribution.pdf` / `.png` — Figure 1: B13 Request distribution plot
- `plot_b14_fault_timeline.pdf` / `.png` — Figure 2: B14 Telemetry timeline plot
- `report.tex` — LaTeX source for 4-page report
- `report.pdf` — Compiled 4-page report
- `README.md` — This file
