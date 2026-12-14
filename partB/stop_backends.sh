#!/usr/bin/env bash
# stop_backends.sh
# Gracefully stops all 4 backend servers by sending SIGINT (same as Ctrl+C),
# which triggers the Part A server's graceful shutdown and CSV output (A26).

cd "$(dirname "$0")"

if [ ! -f backend_pids.txt ]; then
    echo "No backend_pids.txt found — killing by port scan..."
    for PORT in 9001 9002 9003 9004; do
        PID=$(lsof -ti tcp:$PORT 2>/dev/null || true)
        if [ -n "$PID" ]; then
            kill -INT "$PID" 2>/dev/null && echo "  Stopped backend on port $PORT (PID $PID)"
        fi
    done
    exit 0
fi

while read -r PID; do
    if kill -INT "$PID" 2>/dev/null; then
        echo "  Sent SIGINT to PID $PID"
    fi
done < backend_pids.txt

# Wait for all backends to drain and write CSVs
sleep 1
echo "All backends stopped."
rm -f backend_pids.txt
