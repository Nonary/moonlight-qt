#!/usr/bin/env python3
"""Tiny rolling-buffer sizing experiment; no production pacer or display model.

Each independent source slot has a known extra readiness delay. A slot succeeds
when delay - applied_buffer <= tolerance. This deliberately omits presentation
spacing, scanout constraints, recovery, drops, clock estimation and buffer slew.
It tests sizing from measured requirements, not physical display smoothness.
"""

from collections import deque


FPS = 100
HISTORY_SECONDS = 5
TOTAL_SECONDS = 20


def delays_for_second(second):
    # Seconds [4, 12): 90 ordinary frames, eight 3-ms delays, two 8-ms delays.
    # Interleave the delays instead of putting them in a single burst.
    if 4 <= second < 12:
        return [8 if i % 50 == 0 else 3 if i % 10 == 0 else 0
                for i in range(FPS)]
    return [0] * FPS


def run(goal_percent=99, tolerance_ms=1):
    history = deque(maxlen=FPS * HISTORY_SECONDS)
    applied_ms = 0
    rows = []
    for second in range(TOTAL_SECONDS):
        successes = 0
        for delay_ms in delays_for_second(second):
            successes += delay_ms - applied_ms <= tolerance_ms
            # Measure against the unbuffered slot, preserving spare time as well
            # as misses. The requirement stays independent of applied buffer.
            history.append(max(0, delay_ms - tolerance_ms))

        # Once per second: smallest buffer covering the selected frame share.
        rank = (len(history) * goal_percent + 99) // 100
        target_ms = sorted(history)[rank - 1]
        modeled_covered = sum(required <= target_ms for required in history)
        rows.append({
            "second": second + 1,
            "applied_ms": applied_ms,
            "actual_percent": successes * 100 / FPS,
            "next_ms": target_ms,
            "modeled_percent": modeled_covered * 100 / len(history),
        })
        # Immediate changes are intentional here: this is only a sizing test.
        applied_ms = target_ms
    return rows


def main():
    rows = run()
    assert rows[3]["next_ms"] == 0, "Clean input needs no buffer"
    assert rows[8]["next_ms"] == 7, "99% requires covering the 8-ms delays"
    assert rows[8]["actual_percent"] == 100, "Learned buffer absorbs all delays"
    assert rows[16]["next_ms"] == 0, "Old delays expire from the 5-second window"
    assert all(row["modeled_percent"] >= 99 for row in rows)
    assert run(goal_percent=98)[8]["next_ms"] == 2
    assert run(tolerance_ms=3)[8]["next_ms"] == 5

    print("100 FPS | history 5 s | tolerance 1 ms | goal 99%")
    print("Seconds 0-4 clean; 4-12 delayed; 12-20 clean.")
    print("Delayed input: 90% +0 ms, 8% +3 ms, 2% +8 ms.")
    print("Actual = outcomes this second; modeled = history at next buffer.\n")
    print(" End(s)  Applied(ms)  Actual(%)  Next(ms)  Modeled(%)")
    for row in rows:
        print(f"{row['second']:7d}  {row['applied_ms']:11d}"
              f"  {row['actual_percent']:9.1f}  {row['next_ms']:8d}"
              f"  {row['modeled_percent']:10.1f}")
    print("\nPASS: learning, absorption, expiry, goal and tolerance checks.")
    print("Steady targets: 99%/1ms -> 7ms; 98%/1ms -> 2ms; 99%/3ms -> 5ms.")
    print("Sizing concept only; presentation cadence and transition safety untested.")


if __name__ == "__main__":
    main()
