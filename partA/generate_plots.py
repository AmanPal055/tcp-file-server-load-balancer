#!/usr/bin/env python3
import csv
import math
import os
from PIL import Image, ImageDraw, ImageFont

FONT_REG_PATH  = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
FONT_BOLD_PATH = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"

def get_font(bold=False, size=22):
    path = FONT_BOLD_PATH if bold else FONT_REG_PATH
    if os.path.exists(path):
        return ImageFont.truetype(path, size=size)
    return ImageFont.load_default()

SEED_COUNT = 5

def nearest_rank_percentile(sorted_vals, p):
    if not sorted_vals:
        return 0.0
    n = len(sorted_vals)
    idx = max(1, min(n, math.ceil((p / 100.0) * n))) - 1
    return sorted_vals[idx]

def size_class(b):
    if b <= 2048:
        return "Small (~1KB)"
    elif b <= 65536:
        return "Medium (~30KB)"
    else:
        return "Large (~150KB)"

def load_csv(path):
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
    rows.sort(key=lambda x: x["request_id"])
    if len(rows) > SEED_COUNT:
        rows = rows[SEED_COUNT:]
    return rows

def draw_grouped_bar_chart(
    filename_base, title, subtitle, categories, series_names, series_values,
    colors, y_label, log_scale=False, y_min=0.01, y_max=100.0, fmt="{:.2f}"
):
    W, H = 1400, 820
    img = Image.new("RGB", (W, H), (255, 255, 255))
    draw = ImageDraw.Draw(img)

    f_title = get_font(True, 30)
    f_sub   = get_font(False, 20)
    f_axis  = get_font(True, 22)
    f_tick  = get_font(False, 19)
    f_val   = get_font(True, 17)
    f_leg   = get_font(False, 20)

    # Title & subtitle
    draw.text((80, 28), title, fill=(20, 25, 35), font=f_title)
    draw.text((80, 68), subtitle, fill=(90, 95, 105), font=f_sub)

    # Plot box
    left, top, right, bottom = 140, 135, 1340, 680
    plot_w = right - left
    plot_h = bottom - top

    # Legend at top right
    leg_x = right - 260 * len(series_names)
    leg_y = 95
    for idx, sname in enumerate(series_names):
        lx = leg_x + idx * 250
        draw.rectangle([lx, leg_y, lx + 26, leg_y + 22], fill=colors[idx], outline=(40, 40, 40))
        draw.text((lx + 36, leg_y - 1), sname, fill=(30, 30, 30), font=f_leg)

    # Y gridlines
    if log_scale:
        log_min = math.log10(y_min)
        log_max = math.log10(y_max)
        exp_start = int(math.floor(log_min))
        exp_end   = int(math.ceil(log_max))
        for e in range(exp_start, exp_end + 1):
            v = 10 ** e
            if v < y_min * 0.999 or v > y_max * 1.001:
                continue
            frac = (math.log10(v) - log_min) / (log_max - log_min)
            y = bottom - frac * plot_h
            draw.line([(left, y), (right, y)], fill=(225, 228, 235), width=2)
            lbl = f"{v:g}"
            bbox = draw.textbbox((0, 0), lbl, font=f_tick)
            draw.text((left - 14 - (bbox[2] - bbox[0]), y - 11), lbl, fill=(60, 60, 60), font=f_tick)
    else:
        steps = 5
        for i in range(steps + 1):
            v = y_min + (y_max - y_min) * (i / steps)
            frac = i / steps
            y = bottom - frac * plot_h
            draw.line([(left, y), (right, y)], fill=(225, 228, 235), width=2)
            lbl = f"{v:.0f}" if y_max >= 50 else f"{v:.1f}"
            bbox = draw.textbbox((0, 0), lbl, font=f_tick)
            draw.text((left - 14 - (bbox[2] - bbox[0]), y - 11), lbl, fill=(60, 60, 60), font=f_tick)

    # Axes border
    draw.rectangle([left, top, right, bottom], outline=(60, 65, 75), width=2)
    draw.text((left, top - 34), y_label, fill=(30, 35, 45), font=f_axis)

    # Bars
    n_cats = len(categories)
    n_ser  = len(series_names)
    group_w = plot_w / n_cats
    bar_w   = min(68, (group_w * 0.68) / n_ser)

    for c_idx, cat in enumerate(categories):
        cx = left + (c_idx + 0.5) * group_w
        total_bars_w = n_ser * bar_w + (n_ser - 1) * 8
        start_x = cx - total_bars_w / 2

        for s_idx in range(n_ser):
            val = series_values[s_idx][c_idx]
            if log_scale:
                clamped = max(y_min, min(y_max, val))
                frac = (math.log10(clamped) - math.log10(y_min)) / (math.log10(y_max) - math.log10(y_min))
            else:
                clamped = max(y_min, min(y_max, val))
                frac = (clamped - y_min) / (y_max - y_min)

            bx0 = start_x + s_idx * (bar_w + 8)
            bx1 = bx0 + bar_w
            by0 = bottom - frac * plot_h
            by1 = bottom

            draw.rectangle([bx0, by0, bx1, by1], fill=colors[s_idx], outline=(35, 40, 50), width=1)

            v_str = fmt.format(val)
            vb = draw.textbbox((0, 0), v_str, font=f_val)
            vw = vb[2] - vb[0]
            draw.text(((bx0 + bx1) / 2 - vw / 2, max(top + 4, by0 - 24)), v_str, fill=(25, 25, 25), font=f_val)

        # Category label
        lines = cat.split("\n")
        for l_i, line_str in enumerate(lines):
            cb = draw.textbbox((0, 0), line_str, font=f_tick)
            cw = cb[2] - cb[0]
            draw.text((cx - cw / 2, bottom + 14 + l_i * 25), line_str, fill=(25, 30, 40), font=f_tick)

    img.save(filename_base + ".png", "PNG", dpi=(300, 300))
    img.save(filename_base + ".pdf", "PDF", resolution=300.0)
    print("Saved:", filename_base + ".png and .pdf")

def main():
    runs_spec = [
        ("FCFS\n(4 threads)", "metrics_fcfs_4t.csv"),
        ("SJF\n(4 threads)",  "metrics_sjf_4t.csv"),
        ("RR\n(4 threads)",   "metrics_rr_4t.csv"),
        ("DRR\n(4 threads)",  "metrics_drr_4t.csv"),
        ("FCFS\n(1 thread)",  "metrics_fcfs_1t.csv"),
        ("RR\n(1 thread)",    "metrics_rr_1t.csv"),
    ]

    data = {fn: load_csv(fn) for _, fn in runs_spec}

    # 1. Waiting time p50 & p99 across all 6 runs (A28)
    cats_6 = [lbl for lbl, _ in runs_spec]
    w_p50_list, w_p99_list, tput_list = [], [], []
    for _, fn in runs_spec:
        rows = data[fn]
        waits = sorted([(r["start_ns"] - r["arrival_ns"]) / 1e6 for r in rows])
        w_p50_list.append(nearest_rank_percentile(waits, 50))
        w_p99_list.append(nearest_rank_percentile(waits, 99))
        min_a = min(r["arrival_ns"] for r in rows)
        max_f = max(r["finish_ns"] for r in rows)
        tput_list.append(len(rows) / ((max_f - min_a) / 1e9))

    draw_grouped_bar_chart(
        "plot_waiting_times",
        "Queue Waiting Time (p50 and p99) Across All 6 Experimental Runs (A28)",
        "Waiting = start_ns - arrival_ns (log scale, milliseconds; N = 1000 requests/run, Q = 4096 B)",
        cats_6,
        ["Waiting p50 (ms)", "Waiting p99 (ms)"],
        [w_p50_list, w_p99_list],
        [(52, 120, 215), (230, 85, 60)],
        "Waiting Time (ms, log scale)",
        log_scale=True, y_min=0.01, y_max=30.0, fmt="{:.3f}"
    )

    # 2. Throughput across all 6 runs (A20, A28)
    draw_grouped_bar_chart(
        "plot_throughput",
        "System Throughput Across All 6 Experimental Runs (A20, A28)",
        "Throughput = N / (max(finish) - min(arrival)) in requests/sec (N = 1000 requests/run)",
        cats_6,
        ["Throughput (req/s)"],
        [tput_list],
        [(46, 160, 115)],
        "Throughput (requests / second)",
        log_scale=False, y_min=0.0, y_max=6500.0, fmt="{:.1f}"
    )

    # 3. Normalised Slowdown by Size Class at Reference Configuration (A21)
    ref_specs = [
        ("FCFS (4T)", "metrics_fcfs_4t.csv"),
        ("SJF (4T)",  "metrics_sjf_4t.csv"),
        ("RR (4T)",   "metrics_rr_4t.csv"),
        ("DRR (4T)",  "metrics_drr_4t.csv"),
    ]
    sclasses = ["Small (~1KB)", "Medium (~30KB)", "Large (~150KB)"]
    sd_p50_by_class = [[], [], []]
    sd_p99_by_class = [[], [], []]

    for _, fn in ref_specs:
        rows = data[fn]
        for sc_i, sc in enumerate(sclasses):
            sub = [r for r in rows if size_class(r["bytes"]) == sc]
            sds = sorted([(r["finish_ns"] - r["arrival_ns"]) / r["bytes"] for r in sub])
            sd_p50_by_class[sc_i].append(nearest_rank_percentile(sds, 50))
            sd_p99_by_class[sc_i].append(nearest_rank_percentile(sds, 99))

    draw_grouped_bar_chart(
        "plot_slowdown",
        "Normalised Slowdown (p99) by Size Class at Reference Configuration (A21)",
        "Slowdown = (finish_ns - arrival_ns) / bytes in ns/byte (4 server threads, 8 client threads)",
        [lbl for lbl, _ in ref_specs],
        sclasses,
        sd_p99_by_class,
        [(235, 95, 70), (245, 175, 55), (65, 135, 220)],
        "p99 Normalised Slowdown (ns/byte, log scale)",
        log_scale=True, y_min=10.0, y_max=10000.0, fmt="{:.1f}"
    )

    # 4. RR vs DRR on Long-Line Files (A29)
    rr_rows  = data["metrics_rr_4t.csv"]
    drr_rows = data["metrics_drr_4t.csv"]

    def get_long_stats(rows, wf):
        sub_all = [r for r in rows if r["filename"] == wf]
        sub_get = [r for r in sub_all if r["op"] == "GET"]
        avg_get_rounds = sum(r["rounds"] for r in sub_get) / len(sub_get)
        sds = sorted([(r["finish_ns"] - r["arrival_ns"]) / r["bytes"] for r in sub_all])
        return avg_get_rounds, nearest_rank_percentile(sds, 99)

    rr_ml_rnd,  rr_ml_p99  = get_long_stats(rr_rows,  "medium_long.txt")
    drr_ml_rnd, drr_ml_p99 = get_long_stats(drr_rows, "medium_long.txt")
    rr_ll_rnd,  rr_ll_p99  = get_long_stats(rr_rows,  "large_long.txt")
    drr_ll_rnd, drr_ll_p99 = get_long_stats(drr_rows, "large_long.txt")

    draw_grouped_bar_chart(
        "plot_rr_vs_drr",
        "RR vs DRR on Long-Line Files: GET Rounds & p99 Slowdown (A29)",
        "Deficit counter recovers forfeited allowance on 2200B & 5200B lines (Q = 4096 B)",
        ["medium_long.txt\nGET Rounds", "large_long.txt\nGET Rounds", "medium_long.txt\np99 Slowdown (ns/B)", "large_long.txt\np99 Slowdown (ns/B)"],
        ["RR (Forfeits Remainder + A14)", "DRR (Retains Deficit, No A14)"],
        [[rr_ml_rnd, rr_ll_rnd, rr_ml_p99, rr_ll_p99], [drr_ml_rnd, drr_ll_rnd, drr_ml_p99, drr_ll_p99]],
        [(225, 90, 65), (45, 160, 120)],
        "Rounds / Slowdown (ns/byte)",
        log_scale=False, y_min=0.0, y_max=115.0, fmt="{:.1f}"
    )

if __name__ == "__main__":
    main()
