#!/usr/bin/env python3
"""Summarize Farlink's local ScreenCaptureKit native-start diagnostic lines."""

import argparse
import json
import math
import re
import statistics
from pathlib import Path

MARKER = "SCK startup: "
LINE = re.compile(
    r"generation=([0-9]+), result=(ready|recovery|stopped), "
    r"completion_us=(-1|[0-9]+), first_frame_us=(-1|[0-9]+), elapsed_us=([0-9]+)"
)


def summarize(lines):
    counts = dict.fromkeys(("ready", "recovery", "stopped"), 0)
    completion_us, first_frame_us, delta_us = [], [], []
    for lineno, line in enumerate(lines, 1):
        if MARKER not in line:
            continue
        values = LINE.fullmatch(line.rsplit(MARKER, 1)[1].strip())
        if not values:
            raise ValueError(f"malformed ScreenCaptureKit timing record at line {lineno}")
        _, result, completion, first_frame, elapsed = values.groups()
        completion, first_frame, elapsed = map(int, (completion, first_frame, elapsed))
        if (max(completion, first_frame) > elapsed or
                (min(completion, first_frame) >= 0) != (result == "ready")):
            raise ValueError(f"inconsistent ScreenCaptureKit timing record at line {lineno}")
        counts[result] += 1
        if result == "ready":
            completion_us.append(completion)
            first_frame_us.append(first_frame)
            delta_us.append(first_frame - completion)
    if not sum(counts.values()):
        raise ValueError("no ScreenCaptureKit startup timing records found")

    def stats(values):
        if not values:
            return None
        ordered = sorted(values)
        return {
            "median": statistics.median(ordered) / 1000,
            "p95": ordered[math.ceil(len(ordered) * 0.95) - 1] / 1000,
        }

    return {
        "attempts": counts,
        "request_to_completion_ms": stats(completion_us),
        "request_to_first_frame_ms": stats(first_frame_us),
        "completion_to_first_frame_ms": stats(delta_us),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", type=Path, nargs="+",
                        help="one local log per build/scenario; do not mix runs")
    args = parser.parse_args()
    results = []
    for path in args.logs:
        try:
            with path.open(encoding="utf-8", errors="replace") as logfile:
                summary = summarize(logfile)
        except (OSError, ValueError) as error:
            parser.exit(1, f"{path}: {error}\n")
        results.append({"log": str(path), **summary})
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
