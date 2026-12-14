#!/usr/bin/env python3
import os
import shutil

WORKLOAD_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "workload")

def make_line(length, tag):
    """Create an ASCII text line of exact byte length (including trailing newline)."""
    assert length >= 2
    prefix = f"[{tag}] "
    body_len = length - 1 - len(prefix)
    if body_len < 0:
        return ("x" * (length - 1)) + "\n"
    pattern = "abcdefghijklmnopqrstuvwxyz0123456789 "
    repeats = (body_len // len(pattern)) + 1
    body = (pattern * repeats)[:body_len]
    line = prefix + body + "\n"
    assert len(line) == length
    return line

def main():
    if os.path.exists(WORKLOAD_DIR):
        shutil.rmtree(WORKLOAD_DIR)
    os.makedirs(WORKLOAD_DIR, exist_ok=True)

    # 1. small_short.txt: 1 KB (1,024 bytes), 16 lines of 64 bytes each
    with open(os.path.join(WORKLOAD_DIR, "small_short.txt"), "w") as f:
        for i in range(16):
            f.write(make_line(64, f"S{i:03d}"))

    # 2. medium_short.txt: 30 KB (30,720 bytes), 480 lines of 64 bytes each
    with open(os.path.join(WORKLOAD_DIR, "medium_short.txt"), "w") as f:
        for i in range(480):
            f.write(make_line(64, f"MS{i:04d}"))

    # 3. medium_long.txt: ~30 KB (30,800 bytes), 14 lines of 2,200 bytes each
    with open(os.path.join(WORKLOAD_DIR, "medium_long.txt"), "w") as f:
        for i in range(14):
            f.write(make_line(2200, f"ML{i:03d}"))

    # 4. large_short.txt: 150 KB (153,600 bytes), 2,400 lines of 64 bytes each
    with open(os.path.join(WORKLOAD_DIR, "large_short.txt"), "w") as f:
        for i in range(2400):
            f.write(make_line(64, f"LS{i:04d}"))

    # 5. large_long.txt: 150 KB (153,600 bytes), 16 blocks of [2200B, 2200B, 5200B (> Q=4096)]
    with open(os.path.join(WORKLOAD_DIR, "large_long.txt"), "w") as f:
        for i in range(16):
            f.write(make_line(2200, f"LL{i:02d}_A"))
            f.write(make_line(2200, f"LL{i:02d}_B"))
            f.write(make_line(5200, f"LL{i:02d}_LONG"))

    print("Generated workload files in:", WORKLOAD_DIR)
    for name in sorted(os.listdir(WORKLOAD_DIR)):
        p = os.path.join(WORKLOAD_DIR, name)
        print(f"  {name:18s} : {os.path.getsize(p):7d} bytes")

if __name__ == "__main__":
    main()
