#!/usr/bin/env python3
import csv
import math
import os

SEED_COUNT = 5  # 5 files in workload/ are PUT once at the start of `client load` (A4)

RUNS = [
    ("FCFS (4 threads)", "metrics_fcfs_4t.csv", True),
    ("SJF  (4 threads)", "metrics_sjf_4t.csv",  True),
    ("RR   (4 threads)", "metrics_rr_4t.csv",   True),
    ("DRR  (4 threads)", "metrics_drr_4t.csv",  True),
    ("FCFS (1 thread)",  "metrics_fcfs_1t.csv", False),
    ("RR   (1 thread)",  "metrics_rr_1t.csv",   False),
]

def nearest_rank_percentile(sorted_vals, p):
    """A22: index = ceil(p/100 * N) - 1 over sorted sample."""
    if not sorted_vals:
        return 0.0
    n = len(sorted_vals)
    idx = max(1, min(n, math.ceil((p / 100.0) * n))) - 1
    return sorted_vals[idx]

def size_class(b):
    if b <= 2048:
        return "Small (~1 KB)"
    elif b <= 65536:
        return "Medium (~30 KB)"
    else:
        return "Large (~150 KB)"

def load_csv(path):
    if not os.path.exists(path):
        return None
    rows = []
    with open(path, "r", newline="") as f:
        reader = csv.DictReader(f)
        for r in reader:
            rows.append({
                "request_id": int(r["request_id"]),
                "op": r["op"],
                "filename": r["filename"],
                "bytes": int(r["bytes"]),
                "rounds": int(r["rounds"]),
                "forfeited_bytes": int(r["forfeited_bytes"]),
                "arrival_ns": int(r["arrival_ns"]),
                "start_ns": int(r["start_ns"]),
                "finish_ns": int(r["finish_ns"]),
            })
    # Sort by request_id and exclude initial seeding PUTs (A4)
    rows.sort(key=lambda x: x["request_id"])
    if len(rows) > SEED_COUNT:
        rows = rows[SEED_COUNT:]
    return rows

def main():
    print("=" * 78)
    print("A28: Per-Run Waiting Time (p50, p99) & Throughput (excluding seeding requests)")
    print("=" * 78)
    print(f"{'Run':<20} | {'N':>5} | {'Wait p50 (ms)':>13} | {'Wait p99 (ms)':>13} | {'Throughput (req/s)':>18}")
    print("-" * 78)

    loaded_data = {}
    for label, fname, is_ref in RUNS:
        rows = load_csv(fname)
        if not rows:
            print(f"{label:<20} | {'MISSING (' + fname + ')':>54}")
            continue
        loaded_data[fname] = rows
        n = len(rows)
        waits = sorted([(r["start_ns"] - r["arrival_ns"]) / 1e6 for r in rows])
        w_p50 = nearest_rank_percentile(waits, 50)
        w_p99 = nearest_rank_percentile(waits, 99)

        min_arr = min(r["arrival_ns"] for r in rows)
        max_fin = max(r["finish_ns"] for r in rows)
        tput = n / ((max_fin - min_arr) / 1e9) if max_fin > min_arr else 0.0

        print(f"{label:<20} | {n:>5} | {w_p50:>13.3f} | {w_p99:>13.3f} | {tput:>18.2f}")

    print("\n" + "=" * 78)
    print("A21: Normalised Slowdown (response_ns / bytes) by Size Class [Reference 4T]")
    print("=" * 78)
    print(f"{'Policy':<16} | {'Size Class':<16} | {'Count':>6} | {'Median (ns/B)':>14} | {'p99 (ns/B)':>14}")
    print("-" * 78)

    for label, fname, is_ref in RUNS:
        if not is_ref or fname not in loaded_data:
            continue
        rows = loaded_data[fname]
        for sclass in ["Small (~1 KB)", "Medium (~30 KB)", "Large (~150 KB)"]:
            sub = [r for r in rows if size_class(r["bytes"]) == sclass and r["bytes"] > 0]
            if not sub:
                continue
            slowdowns = sorted([(r["finish_ns"] - r["arrival_ns"]) / r["bytes"] for r in sub])
            s_p50 = nearest_rank_percentile(slowdowns, 50)
            s_p99 = nearest_rank_percentile(slowdowns, 99)
            print(f"{label:<16} | {sclass:<16} | {len(sub):>6} | {s_p50:>14.2f} | {s_p99:>14.2f}")
        print("-" * 78)

    print("\n" + "=" * 78)
    print("A29: RR vs DRR Comparison on Long-Line Files & Forfeited Bytes [Reference 4T]")
    print("=" * 78)
    for label, fname in [("RR (4T)", "metrics_rr_4t.csv"), ("DRR (4T)", "metrics_drr_4t.csv")]:
        if fname not in loaded_data:
            continue
        rows = loaded_data[fname]
        print(f"\n--- {label} ---")
        for sclass in ["Small (~1 KB)", "Medium (~30 KB)", "Large (~150 KB)"]:
            sub = [r for r in rows if size_class(r["bytes"]) == sclass]
            tot_forf = sum(r["forfeited_bytes"] for r in sub)
            avg_rounds = sum(r["rounds"] for r in sub) / len(sub) if sub else 0
            print(f"  {sclass:<16}: total forfeited_bytes = {tot_forf:>10}, avg rounds = {avg_rounds:>6.2f}")

        long_rows = [r for r in rows if "long" in r["filename"] and r["bytes"] > 0]
        if long_rows:
            sd = sorted([(r["finish_ns"] - r["arrival_ns"]) / r["bytes"] for r in long_rows])
            print(f"  Long-line files ({len(long_rows)} reqs): Slowdown p50 = {nearest_rank_percentile(sd, 50):.2f} ns/B, "
                  f"p99 = {nearest_rank_percentile(sd, 99):.2f} ns/B")

if __name__ == "__main__":
    main()
