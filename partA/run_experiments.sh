#!/usr/bin/env bash
set -e

cd "$(dirname "$0")"

echo "=== 1. Compiling server and client ==="
make

echo "=== 2. Generating workload files (A27) ==="
python3 generate_workload.py

# Ensure no old server is still listening on port 9000
pkill -f './server' 2>/dev/null || true
sleep 0.2

run_cell() {
    local label="$1"
    local server_args="$2"
    local client_cfg="$3"

    echo ""
    echo "------------------------------------------------------------"
    echo "Running: $label"
    echo "Command: ./server $server_args"
    echo "------------------------------------------------------------"

    ./server $server_args &
    local srv_pid=$!
    sleep 0.3

    ./client load ./workload --requests 1000 --config "$client_cfg"

    kill -INT "$srv_pid"
    wait "$srv_pid" || true
    sleep 0.2
}

# 1–4: Reference configuration (4 server threads, 8 client threads, Q = 4096)
run_cell "Run 1/6: FCFS (4 server threads)" "--sched fcfs --file ./workload --config config.json --metrics-out metrics_fcfs_4t.csv" "config.json"
run_cell "Run 2/6: SJF  (4 server threads)" "--sched sjf --file ./workload --config config.json --metrics-out metrics_sjf_4t.csv" "config.json"
run_cell "Run 3/6: RR   (4 server threads, Q=4096)" "--sched rr --quantum 4096 --file ./workload --config config.json --metrics-out metrics_rr_4t.csv" "config.json"
run_cell "Run 4/6: DRR  (4 server threads, Q=4096)" "--sched drr --quantum 4096 --file ./workload --config config.json --metrics-out metrics_drr_4t.csv" "config.json"

# 5–6: Single-worker configuration (1 server thread, 8 client threads, Q = 4096)
run_cell "Run 5/6: FCFS (1 server thread)" "--sched fcfs --file ./workload --config config_1t.json --metrics-out metrics_fcfs_1t.csv" "config_1t.json"
run_cell "Run 6/6: RR   (1 server thread, Q=4096)" "--sched rr --quantum 4096 --file ./workload --config config_1t.json --metrics-out metrics_rr_1t.csv" "config_1t.json"

echo ""
echo "=== All 6 runs completed! Computing A28 / A21 / A29 tables ==="
python3 analyze_metrics.py
