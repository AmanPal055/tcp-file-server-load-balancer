#!/usr/bin/env python3
import csv
import math
import os
import re
from PIL import Image, ImageDraw, ImageFont

FONT_REG_PATH  = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
FONT_BOLD_PATH = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"

def get_font(bold=False, size=22):
    path = FONT_BOLD_PATH if bold else FONT_REG_PATH
    if os.path.exists(path):
        return ImageFont.truetype(path, size=size)
    return ImageFont.load_default()

def parse_summary(filename):
    if not os.path.exists(filename):
        return None
    counts = {}
    total = 0
    with open(filename, "r") as f:
        for line in f:
            m = re.search(r"Backend (\d) \(([^)]+)\): (\d+) requests", line)
            if m:
                counts[int(m.group(1))] = int(m.group(3))
            m_tot = re.search(r"Total Requests Forwarded: (\d+)", line)
            if m_tot:
                total = int(m_tot.group(1))
    return counts, total

def generate_distribution_plot():
    p_data = parse_summary("summary_probe.txt")
    r_data = parse_summary("summary_realtime.txt")

    if not p_data or not r_data:
        print("Missing summary files for distribution plot.")
        return

    p_counts, p_tot = p_data
    r_counts, r_tot = r_data

    categories = [
        "Backend 1 (9001)\n[1 worker thread]",
        "Backend 2 (9002)\n[4 worker threads]",
        "Backend 3 (9003)\n[4 worker threads]",
        "Backend 4 (9004)\n[4 worker threads]"
    ]

    p_pcts = [p_counts.get(i, 0) / p_tot * 100 for i in range(1, 5)]
    r_pcts = [r_counts.get(i, 0) / r_tot * 100 for i in range(1, 5)]

    W, H = 1350, 780
    img = Image.new("RGB", (W, H), (255, 255, 255))
    draw = ImageDraw.Draw(img)

    f_title = get_font(True, 28)
    f_sub   = get_font(False, 19)
    f_axis  = get_font(True, 20)
    f_tick  = get_font(False, 18)
    f_val   = get_font(True, 16)
    f_leg   = get_font(False, 19)

    draw.text((70, 25), "Request Distribution Across Heterogeneous Backends (Rule B13)", fill=(20, 25, 35), font=f_title)
    draw.text((70, 65), "Comparing Probe-Cadence (Snapshot) vs Real-Time (In-Flight) Load Balancing (N = 1000 requests)", fill=(90, 95, 105), font=f_sub)

    left, top, right, bottom = 120, 130, 1280, 640
    plot_w = right - left
    plot_h = bottom - top

    # Legend
    leg_x = right - 560
    leg_y = 90
    draw.rectangle([leg_x, leg_y, leg_x + 24, leg_y + 20], fill=(55, 125, 215), outline=(30, 30, 30))
    draw.text((leg_x + 34, leg_y - 2), "Probe-Cadence (--algo probe)", fill=(30, 30, 30), font=f_leg)

    draw.rectangle([leg_x + 290, leg_y, leg_x + 314, leg_y + 20], fill=(230, 90, 65), outline=(30, 30, 30))
    draw.text((leg_x + 324, leg_y - 2), "Real-Time (--algo realtime)", fill=(30, 30, 30), font=f_leg)

    # Y-axis ticks (0% to 40%)
    max_y = 40.0
    for tick in range(0, 45, 10):
        frac = tick / max_y
        y = bottom - frac * plot_h
        draw.line([(left, y), (right, y)], fill=(225, 228, 235), width=2)
        lbl = f"{tick}%"
        bbox = draw.textbbox((0, 0), lbl, font=f_tick)
        draw.text((left - 12 - (bbox[2] - bbox[0]), y - 10), lbl, fill=(60, 60, 60), font=f_tick)

    draw.rectangle([left, top, right, bottom], outline=(60, 65, 75), width=2)
    draw.text((left, top - 32), "Percentage of Total Requests Forwarded (%)", fill=(30, 35, 45), font=f_axis)

    # Bars
    n_cats = 4
    group_w = plot_w / n_cats
    bar_w = 75

    for c_idx in range(n_cats):
        cx = left + (c_idx + 0.5) * group_w

        # Probe bar
        val_p = p_pcts[c_idx]
        cnt_p = p_counts.get(c_idx + 1, 0)
        bx0_p = cx - bar_w - 6
        bx1_p = cx - 6
        by0_p = bottom - (val_p / max_y) * plot_h
        draw.rectangle([bx0_p, by0_p, bx1_p, bottom], fill=(55, 125, 215), outline=(30, 40, 50), width=1)
        str_p = f"{val_p:.1f}%\n({cnt_p})"
        draw.text((bx0_p + 10, by0_p - 40), f"{val_p:.1f}%", fill=(20, 20, 20), font=f_val)
        draw.text((bx0_p + 12, by0_p - 22), f"({cnt_p})", fill=(80, 80, 80), font=get_font(False, 14))

        # Realtime bar
        val_r = r_pcts[c_idx]
        cnt_r = r_counts.get(c_idx + 1, 0)
        bx0_r = cx + 6
        bx1_r = cx + bar_w + 6
        by0_r = bottom - (val_r / max_y) * plot_h
        draw.rectangle([bx0_r, by0_r, bx1_r, bottom], fill=(230, 90, 65), outline=(30, 40, 50), width=1)
        draw.text((bx0_r + 10, by0_r - 40), f"{val_r:.1f}%", fill=(20, 20, 20), font=f_val)
        draw.text((bx0_r + 12, by0_r - 22), f"({cnt_r})", fill=(80, 80, 80), font=get_font(False, 14))

        # Category label
        lines = categories[c_idx].split("\n")
        draw.text((cx - 85, bottom + 12), lines[0], fill=(20, 25, 35), font=f_tick)
        draw.text((cx - 75, bottom + 36), lines[1], fill=(100, 105, 115), font=get_font(False, 15))

    img.save("plot_b13_distribution.png", "PNG", dpi=(300, 300))
    img.save("plot_b13_distribution.pdf", "PDF", resolution=300.0)
    print("Saved: plot_b13_distribution.png and .pdf")

def generate_timeline_plot():
    if not os.path.exists("fault_timeline.txt") or not os.path.exists("health_fault.log"):
        print("Missing timeline or log files.")
        return

    timeline = {}
    with open("fault_timeline.txt") as f:
        for line in f:
            if "=" in line:
                k, v = line.strip().split("=")
                timeline[k] = int(v)

    k_time = timeline["kill_time_ms"]
    r_time = timeline["restart_time_ms"]

    probes = []
    with open("health_fault.log") as f:
        reader = csv.DictReader(f)
        for row in reader:
            probes.append({
                "ts": int(row["timestamp"]),
                "backend": row["backend"],
                "status": row["status"],
                "rtt_ms": float(row["rtt_ms"])
            })

    if not probes:
        return

    # Filter probes for 9002 around the fault window
    t0 = min(p["ts"] for p in probes)
    t_end = max(p["ts"] for p in probes)
    dt_total = t_end - t0
    if dt_total <= 0:
        dt_total = 1

    W, H = 1350, 720
    img = Image.new("RGB", (W, H), (255, 255, 255))
    draw = ImageDraw.Draw(img)

    f_title = get_font(True, 28)
    f_sub   = get_font(False, 19)
    f_axis  = get_font(True, 20)
    f_tick  = get_font(False, 18)
    f_val   = get_font(True, 16)
    f_leg   = get_font(False, 18)

    draw.text((70, 25), "Fault Injection & Recovery Telemetry Timeline (Rule B14)", fill=(20, 25, 35), font=f_title)
    draw.text((70, 65), "Detection Latency and Re-Entry Latency for Backend 2 (kill -9 and restart)", fill=(90, 95, 105), font=f_sub)

    left, top, right, bottom = 260, 140, 1280, 600
    plot_w = right - left

    # Backend rows
    backends = ["127.0.0.1:9001", "127.0.0.1:9002", "127.0.0.1:9003", "127.0.0.1:9004"]
    row_h = (bottom - top) / len(backends)

    for i, b_name in enumerate(backends):
        y_center = top + (i + 0.5) * row_h
        draw.line([(left, y_center), (right, y_center)], fill=(235, 238, 245), width=2)
        lbl = f"Backend {i+1} ({b_name})"
        draw.text((left - 245, y_center - 10), lbl, fill=(40, 45, 55), font=get_font(True, 14))

    # Event markers (vertical lines)
    def x_for_time(t):
        return left + ((t - t0) / dt_total) * plot_w

    x_kill = x_for_time(k_time)
    x_restart = x_for_time(r_time)

    # Draw Kill vertical line
    draw.line([(x_kill, top - 20), (x_kill, bottom + 10)], fill=(220, 50, 40), width=3)
    draw.text((x_kill - 45, top - 45), "kill -9 B2", fill=(220, 40, 30), font=get_font(True, 16))

    # Draw Restart vertical line
    draw.line([(x_restart, top - 20), (x_restart, bottom + 10)], fill=(40, 160, 80), width=3)
    draw.text((x_restart - 40, top - 45), "Restart B2", fill=(30, 140, 60), font=get_font(True, 16))

    # Plot probe points
    for p in probes:
        b_idx = -1
        for idx, b_name in enumerate(backends):
            if p["backend"] == b_name:
                b_idx = idx
                break
        if b_idx < 0:
            continue

        px = x_for_time(p["ts"])
        py = top + (b_idx + 0.5) * row_h

        color = (45, 170, 85) if p["status"] == "healthy" else (225, 50, 40)
        draw.ellipse([px - 6, py - 6, px + 6, py + 6], fill=color, outline=(30, 30, 30))

    # Outage annotation rectangle on Backend 2 row
    y_b2 = top + 1.5 * row_h
    # Find first down and first healthy after restart
    t_first_down = None
    t_first_healthy = None
    for p in probes:
        if p["backend"] == "127.0.0.1:9002":
            if p["ts"] >= k_time and p["status"] == "down" and t_first_down is None:
                t_first_down = p["ts"]
            if p["ts"] >= r_time and p["status"] == "healthy" and t_first_healthy is None:
                t_first_healthy = p["ts"]

    if t_first_down and t_first_healthy:
        x_fd = x_for_time(t_first_down)
        x_fh = x_for_time(t_first_healthy)
        draw.rectangle([x_fd, y_b2 - 18, x_fh, y_b2 + 18], fill=None, outline=(220, 50, 40), width=2)
        det_ms = t_first_down - k_time
        rec_ms = t_first_healthy - r_time
        draw.text((x_fd - 70, y_b2 + 25), f"Detection Latency: {det_ms} ms", fill=(210, 40, 30), font=get_font(True, 15))
        draw.text((x_fh + 15, y_b2 + 25), f"Re-entry: {rec_ms} ms", fill=(30, 140, 60), font=get_font(True, 15))

    # Axes border
    draw.rectangle([left, top, right, bottom], outline=(60, 65, 75), width=2)

    # Legend
    draw.ellipse([left + 30, bottom + 35, left + 46, bottom + 51], fill=(45, 170, 85), outline=(30, 30, 30))
    draw.text((left + 54, bottom + 33), "Probe Status: Healthy", fill=(30, 30, 30), font=f_leg)

    draw.ellipse([left + 300, bottom + 35, left + 316, bottom + 51], fill=(225, 50, 40), outline=(30, 30, 30))
    draw.text((left + 324, bottom + 33), "Probe Status: Down (Excluded from selection)", fill=(30, 30, 30), font=f_leg)

    img.save("plot_b14_fault_timeline.png", "PNG", dpi=(300, 300))
    img.save("plot_b14_fault_timeline.pdf", "PDF", resolution=300.0)
    print("Saved: plot_b14_fault_timeline.png and .pdf")

if __name__ == "__main__":
    generate_distribution_plot()
    generate_timeline_plot()
