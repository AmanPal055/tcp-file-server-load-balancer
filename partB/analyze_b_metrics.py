#!/usr/bin/env python3
import csv
import os
import re

def parse_summary(filename):
    if not os.path.exists(filename):
        return None
    counts = {}
    total = 0
    with open(filename, "r") as f:
        for line in f:
            m = re.search(r"Backend (\d) \(([^)]+)\): (\d+) requests", line)
            if m:
                b_id = int(m.group(1))
                b_addr = m.group(2)
                cnt = int(m.group(3))
                counts[b_id] = (b_addr, cnt)
            m_tot = re.search(r"Total Requests Forwarded: (\d+)", line)
            if m_tot:
                total = int(m_tot.group(1))
            m_f1 = re.search(r"Requests Failed \(before response - ERR sent\): (\d+)", line)
            if m_f1:
                counts["failed_err"] = int(m_f1.group(1))
            m_f2 = re.search(r"Requests Failed \(midstream - short read\): (\d+)", line)
            if m_f2:
                counts["failed_midstream"] = int(m_f2.group(1))
    return counts, total

def main():
    print("=" * 76)
    print("B.3 Selection Algorithms: Imbalance Experiment (Rule B13)")
    print("=" * 76)
    
    probe_res = parse_summary("summary_probe.txt")
    rt_res    = parse_summary("summary_realtime.txt")

    if probe_res and rt_res:
        p_counts, p_tot = probe_res
        r_counts, r_tot = rt_res

        print(f"{'Backend':<22} | {'Threads':<8} | {'Probe Count (%)':<20} | {'Realtime Count (%)':<20}")
        print("-" * 76)
        for b_id in [1, 2, 3, 4]:
            threads = 1 if b_id == 1 else 4
            p_addr, p_cnt = p_counts.get(b_id, ("N/A", 0))
            r_addr, r_cnt = r_counts.get(b_id, ("N/A", 0))

            p_pct = (p_cnt / p_tot * 100) if p_tot > 0 else 0
            r_pct = (r_cnt / r_tot * 100) if r_tot > 0 else 0

            p_str = f"{p_cnt:>5} ({p_pct:5.1f}%)"
            r_str = f"{r_cnt:>5} ({r_pct:5.1f}%)"
            b_str = f"Backend {b_id} ({p_addr})"

            print(f"{b_str:<22} | {threads:<8} | {p_str:<20} | {r_str:<20}")
        print("-" * 76)
        print(f"{'Total Forwarded':<22} | {'':<8} | {p_tot:<20} | {r_tot:<20}")
    else:
        print("Summary files missing. Run run_b_experiments.sh first.")

    print("\n" + "=" * 76)
    print("B.4 Fault Injection & Recovery Experiment (Rule B14)")
    print("=" * 76)

    timeline = {}
    if os.path.exists("fault_timeline.txt"):
        with open("fault_timeline.txt") as f:
            for line in f:
                if "=" in line:
                    k, v = line.strip().split("=")
                    timeline[k] = int(v)

    fault_summary = parse_summary("summary_fault.txt")
    if fault_summary:
        f_counts, f_tot = fault_summary
        print(f"Total requests dispatched during fault run: {f_tot}")
        print(f"Requests failed (ERR sent before response): {f_counts.get('failed_err', 0)}")
        print(f"Requests failed (short read midstream):     {f_counts.get('failed_midstream', 0)}")
        print("-" * 76)
        print(f"{'Backend':<22} | {'Requests Received':<20}")
        print("-" * 76)
        for b_id in [1, 2, 3, 4]:
            addr, cnt = f_counts.get(b_id, ("N/A", 0))
            print(f"Backend {b_id} ({addr:<14}) | {cnt:>5} requests")

    if os.path.exists("client_fault_summary.txt"):
        print("\nClient-Observed Request Outcome Verification (Rule B14 & B6):")
        with open("client_fault_summary.txt") as f:
            for line in f:
                if line.strip():
                    print("  " + line.strip())

    # Analyze detection and recovery from health_fault.log
    if os.path.exists("health_fault.log") and "kill_time_ms" in timeline:
        k_time = timeline["kill_time_ms"]
        r_time = timeline["restart_time_ms"]
        target = "127.0.0.1:9002"

        detect_time = None
        recover_time = None

        with open("health_fault.log") as f:
            reader = csv.DictReader(f)
            for row in reader:
                ts = int(row["timestamp"])
                b_name = row["backend"]
                status = row["status"]

                if b_name == target:
                    if ts >= k_time and status == "down" and detect_time is None:
                        detect_time = ts
                    if ts >= r_time and status == "healthy" and recover_time is None:
                        recover_time = ts

        print("\nFault Injection Telemetry Analysis:")
        if detect_time:
            det_delay = detect_time - k_time
            print(f"  Backend killed at:          {k_time} ms")
            print(f"  First marked DOWN at:       {detect_time} ms")
            print(f"  Detection latency:          {det_delay} ms (Relative to 1000ms health interval: {det_delay/1000.0:.2f}x interval)")
        else:
            print("  Detection event not found in log.")

        if recover_time:
            rec_delay = recover_time - r_time
            print(f"  Backend restarted at:       {r_time} ms")
            print(f"  First marked HEALTHY at:    {recover_time} ms")
            print(f"  Recovery / Re-entry latency:{rec_delay} ms (Relative to 1000ms health interval: {rec_delay/1000.0:.2f}x interval)")
        else:
            print("  Recovery event not found in log.")

if __name__ == "__main__":
    main()
