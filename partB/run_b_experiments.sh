#!/usr/bin/env bash
# run_b_experiments.sh
# Automates Experiment 1 (B13: Imbalance) and Experiment 2 (B14: Fault Injection)
set -e
cd "$(dirname "$0")"

echo "=== 1. Building Binaries ==="
cd ../partA && make && cd ../partB
make

# Cleanup any leftover processes and logs
./stop_backends.sh 2>/dev/null || true
pkill -f './load_balancer' 2>/dev/null || true
sleep 1

echo ""
echo "============================================================"
echo "Experiment 1A: Imbalance with --algo probe (B13)"
echo "Backend 9001 = 1 worker; Backends 9002-9004 = 4 workers"
echo "============================================================"
./start_backends.sh --sched fcfs
sleep 1.5

./load_balancer --algo probe --health-log health_probe.log > lb_probe.out 2>&1 &
LB_PID=$!
sleep 2

echo "Running client load (1000 requests)..."
../partA/client load ../partA/workload --requests 1000 --config config.json > client_probe.out 2>&1

echo "Stopping Load Balancer..."
kill -INT $LB_PID
wait $LB_PID || true
./stop_backends.sh
sleep 1

cat lb_probe.out | grep -A 10 "Load Balancer Shutdown Summary" > summary_probe.txt
cat summary_probe.txt

echo ""
echo "============================================================"
echo "Experiment 1B: Imbalance with --algo realtime (B13)"
echo "Backend 9001 = 1 worker; Backends 9002-9004 = 4 workers"
echo "============================================================"
./start_backends.sh --sched fcfs
sleep 1.5

./load_balancer --algo realtime --health-log health_realtime.log > lb_realtime.out 2>&1 &
LB_PID=$!
sleep 2

echo "Running client load (1000 requests)..."
../partA/client load ../partA/workload --requests 1000 --config config.json > client_realtime.out 2>&1

echo "Stopping Load Balancer..."
kill -INT $LB_PID
wait $LB_PID || true
./stop_backends.sh
sleep 1

cat lb_realtime.out | grep -A 10 "Load Balancer Shutdown Summary" > summary_realtime.txt
cat summary_realtime.txt

echo ""
echo "============================================================"
echo "Experiment 2: Fault Injection & Recovery (B14)"
echo "============================================================"
./start_backends.sh --sched fcfs
sleep 1.5

# Get PID of Backend 2 (port 9002)
B2_PID=$(sed -n '2p' backend_pids.txt)
echo "Target backend to kill: Port 9002 (PID $B2_PID)"

./load_balancer --algo realtime --health-log health_fault.log > lb_fault.out 2>&1 &
LB_PID=$!
sleep 2

echo "Starting client verifier load (2000 requests) in background..."
./client_verifier --config config.json --workload ../partA/workload --requests 2000 --out client_fault_summary.txt > client_fault.out 2>&1 &
CLIENT_PID=$!

# Let requests ramp up into active flight
sleep 0.40

T_KILL=$(python3 -c "import time; print(int(time.time()*1000))")
echo "Killing Backend 9002 at timestamp $T_KILL (kill -9 $B2_PID)..."
kill -9 $B2_PID 2>/dev/null || true

# Wait across health intervals while traffic continues routing to healthy backends
sleep 2.5

T_RESTART=$(python3 -c "import time; print(int(time.time()*1000))")
echo "Restarting Backend 9002 at timestamp $T_RESTART..."
../partA/server --sched fcfs --file backend_data/b9002 --config backend_cfg_9002.json --metrics-out metrics_b9002_restarted.csv >> backend_9002.log 2>&1 &
B2_NEW_PID=$!
echo "Backend 9002 restarted (PID $B2_NEW_PID)"

# Wait for client verifier load to complete
wait $CLIENT_PID || true
sleep 1

echo "Stopping Load Balancer..."
kill -INT $LB_PID
wait $LB_PID || true
./stop_backends.sh
kill -INT $B2_NEW_PID 2>/dev/null || true
sleep 1

cat lb_fault.out | grep -A 10 "Load Balancer Shutdown Summary" > summary_fault.txt
cat summary_fault.txt
cat client_fault_summary.txt

# Save timeline timestamps
cat > fault_timeline.txt <<EOF
kill_time_ms=$T_KILL
restart_time_ms=$T_RESTART
EOF

echo ""
echo "=== All Part B Experiments Completed Successfully! ==="
