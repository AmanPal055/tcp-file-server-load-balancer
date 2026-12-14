#!/usr/bin/env bash
# start_backends.sh
# Starts 4 Part A server instances (one per backend port).
# Usage: bash start_backends.sh [--sched <policy>] [--quantum <Q>]
#
# Backends:
#   Backend 1  port 9001  server_threads=1  (deliberately slow, B13)
#   Backend 2  port 9002  server_threads=4
#   Backend 3  port 9003  server_threads=4
#   Backend 4  port 9004  server_threads=4

set -e
cd "$(dirname "$0")"

# Find server binary
if [ -n "$SERVER_BIN" ] && [ -f "$SERVER_BIN" ]; then
    SERVER="$SERVER_BIN"
elif [ -f "../partA/server" ]; then
    SERVER="../partA/server"
elif [ -f "./server" ]; then
    SERVER="./server"
elif [ -f "../server" ]; then
    SERVER="../server"
else
    echo "error: server binary not found. Please compile partA ('make' in partA/) or place 'server' in partB/."
    exit 1
fi

SCHED="fcfs"
QUANTUM_ARGS=""

# Parse optional --sched and --quantum flags
while [[ $# -gt 0 ]]; do
    case "$1" in
        --sched)   SCHED="$2";   shift 2 ;;
        --quantum) QUANTUM_ARGS="--quantum $2"; shift 2 ;;
        *) shift ;;
    esac
done

# Require --quantum for rr/drr
if [[ "$SCHED" == "rr" || "$SCHED" == "drr" ]] && [[ -z "$QUANTUM_ARGS" ]]; then
    echo "error: --quantum is required when --sched is rr or drr"
    exit 1
fi

# Create per-backend data directories and config files
for PORT in 9001 9002 9003 9004; do
    DIR="backend_data/b$PORT"
    mkdir -p "$DIR"

    # Copy workload files from partA so every backend has the same files seeded
    if [ -d "../partA/workload" ]; then
        cp -n ../partA/workload/* "$DIR/" 2>/dev/null || true
    fi

    # Pick server_threads: backend 9001 is deliberately slow (B13)
    if [ "$PORT" -eq 9001 ]; then
        THREADS=1
    else
        THREADS=4
    fi

    cat > "backend_cfg_$PORT.json" <<EOF
{
  "server": {
    "ip": "127.0.0.1",
    "port": $PORT,
    "server_threads": $THREADS,
    "client_threads": 8
  }
}
EOF
done

echo "Starting backends with --sched $SCHED $QUANTUM_ARGS ..."

# Launch all 4 backends and record their PIDs
PIDS=()
for PORT in 9001 9002 9003 9004; do
    DIR="backend_data/b$PORT"
    $SERVER --sched "$SCHED" $QUANTUM_ARGS \
            --file "$DIR" \
            --config "backend_cfg_$PORT.json" \
            --metrics-out "metrics_b$PORT.csv" \
            >> "backend_$PORT.log" 2>&1 &
    PIDS+=($!)
    echo "  Backend $PORT started (PID ${PIDS[-1]}, threads=$([ $PORT -eq 9001 ] && echo 1 || echo 4))"
done

# Save PIDs so stop_backends.sh can cleanly shut them down
printf "%s\n" "${PIDS[@]}" > backend_pids.txt
echo "All 4 backends started. PIDs saved to backend_pids.txt"
echo "Logs: backend_9001.log ... backend_9004.log"
