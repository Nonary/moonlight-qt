#!/usr/bin/env python3
"""Reproducible VRR20 concept experiments, independent of production code.

Requires NumPy; matplotlib is optional for the final plot. Units are seconds.
Run: python3 scripts/vrr-buffer-experiments.py --output /tmp/vrr20-experiments

Model: exact source timestamps, known frame readiness, ordered presentation,
120-Hz physical floor, tolerance-bounded recovery, one target update per second, and
feedback available only after that frame has presented. No drops, packet loss,
clock estimation, GPU contention, native scheduling noise, LFC or scanout model.
The output compares algorithms in this model, not against VRR19 production.

Primary score: each frame's actual presentation minus its own deadline
(mapped source slot + the buffer assigned to that frame). Only positive
lateness strictly above tolerance is a miss. Interval cadence is separate.
"""

import argparse
from dataclasses import asdict, dataclass, replace
import hashlib
import json
import math
import os
from pathlib import Path
import time

import numpy as np


EPS = 1e-10
NAMES = (
    "clean", "white_jitter", "isolated_hitches", "clustered_hitches",
    "rare_outliers", "offset_plateau", "changing_jitter", "slow_drift",
    "near_ceiling", "variable_source", "source_idle", "missing_feedback",
)


@dataclass(frozen=True)
class Policy:
    name: str = "required"
    history: float = 15
    goal: float = .995
    tolerance: float = .001
    rise: float = .004
    fall: float = .001
    tail_factor: float = 1
    guard: float = 0
    deadband: float = 0
    cap: float = .020
    # The same recovery law is used for every policy, including zero-buffer.
    recovery: float = .001


def nearest_rank(values, probability):
    if not len(values):
        return 0.
    rank = max(0, min(len(values) - 1, math.ceil(probability * len(values) - EPS) - 1))
    return float(np.partition(values, rank)[rank])


def ordered_present(source, lower_bound, previous, floor):
    """Vectorized p[i] = max(lower_bound[i], p[i-1] + floor[i])."""
    if not len(source):
        return np.empty(0)
    cumulative = np.cumsum(floor)
    return cumulative + np.maximum.accumulate(
        np.maximum(lower_bound - cumulative, previous))


def make_workload(name, seed, duration=180):
    rng = np.random.default_rng(seed)
    # Seed zero and unseen seeds use the same distributions, independent draws.
    source = []
    at = 0.
    while at < duration:
        source.append(at)
        if name in ("variable_source", "source_idle") and 45 <= at < 105:
            period = 1 / 30
        elif name == "near_ceiling":
            period = 1 / 119.5
        else:
            period = 1 / 116
        if name == "variable_source":
            period += rng.uniform(-.0002, .0002)
        if name == "source_idle" and 45 <= at < 105:
            period = .051 if rng.random() < .15 else period
        at += period
    source = np.asarray(source)
    count = len(source)
    delay = np.zeros(count)
    observed = np.ones(count, dtype=bool)
    if name in ("white_jitter", "missing_feedback"):
        delay = rng.gamma(1.5, .00045, count)
        mask = rng.random(count) < .025
        delay[mask] += rng.uniform(.002, .009, mask.sum())
    elif name in ("isolated_hitches", "near_ceiling", "variable_source"):
        delay = rng.uniform(0, .0002, count)
        mask = rng.random(count) < .03
        delay[mask] += rng.uniform(.004, .010, mask.sum())
    elif name == "clustered_hitches":
        delay = rng.uniform(0, .0002, count)
        mask = np.mod(source, 4) < .12
        delay[mask] += rng.uniform(.006, .009, mask.sum())
    elif name == "rare_outliers":
        delay = rng.uniform(0, .0002, count)
        mask = rng.random(count) < .001
        delay[mask] += rng.uniform(.025, .045, mask.sum())
    elif name == "offset_plateau":
        delay[(source >= 45) & (source < 105)] = .008
    elif name == "changing_jitter":
        delay = rng.uniform(0, .0002, count)
        mask = (source >= 45) & (source < 105) & (rng.random(count) < .06)
        delay[mask] += rng.uniform(.004, .012, mask.sum())
    elif name == "slow_drift":
        delay = np.maximum(0, 1 - np.abs(source - 90) / 60) * .008
    if name == "missing_feedback":
        observed = rng.random(count) >= .25
    return {"name": name, "seed": seed, "source": source, "delay": delay,
            "observed": observed, "duration": duration}


def prepare(work, policy):
    source, delay = work["source"], work["delay"]
    intervals = np.diff(source, prepend=source[0] - 1 / 116)
    # Recovery never compresses by more than the selected interval tolerance.
    room = np.minimum(np.minimum(policy.recovery, policy.tolerance),
                      np.maximum(0, intervals - 1 / 120))
    floor = intervals - room
    zero = ordered_present(source, source + delay, -1e6, floor)
    carry = zero - source
    preceding = np.r_[0., carry[:-1]]
    # At constant B, presentation delay is max(B, carry). A stretched interval
    # exceeds T exactly when delay > preceding_carry+T and delay > B+T.
    events = delay - preceding > policy.tolerance + EPS
    interval_required = np.where(events, np.maximum(0, delay - policy.tolerance), 0.)
    # At any fixed B, p[i]-source[i] = max(B, zero_buffer_carry[i]).
    # Thus this requirement scores each frame's own deadline, including any
    # lateness inherited from a prior frame through the scanout spacing floor.
    required = np.where(carry > policy.tolerance + EPS, carry - policy.tolerance, 0.)
    eligible = work["observed"] & np.r_[False, work["observed"][:-1]]
    return intervals, floor, zero, required, interval_required, eligible


def simulate(work, policy, detail=False):
    source, delay = work["source"], work["delay"]
    intervals, floor, zero, required, interval_required, eligible = prepare(work, policy)
    count = len(source)
    presented = np.empty(count)
    buffers = np.empty(count)
    residual = np.empty(count)
    lateness = np.empty(count)
    previous_p, previous_b, target = -1e6, 0., 0.
    completed = 0
    ticks = []
    for second in range(work["duration"]):
        first, last = np.searchsorted(source, [second, second + 1])
        slots = source[first:last]
        # The target selected on the previous tick affects future source slots.
        # Immediate movement is a deliberate comparison baseline.
        if policy.name == "zero":
            current = np.zeros(len(slots))
        elif policy.name.endswith("_step"):
            current = np.full(len(slots), target)
        elif policy.name.endswith("_bounded"):
            # No rates in ms/second: growth spends at most T per frame;
            # release also respects that frame's actual scanout recovery room.
            if target >= previous_b:
                current = np.minimum(target, previous_b + policy.tolerance * np.arange(1, len(slots) + 1))
            else:
                release = np.cumsum(intervals[first:last] - floor[first:last])
                current = np.maximum(target, previous_b - release)
        else:
            dt = np.cumsum(intervals[first:last])
            if target >= previous_b:
                current = np.minimum(target, previous_b + policy.rise * dt)
            else:
                current = np.maximum(target, previous_b - policy.fall * dt)
        buffers[first:last] = current
        lower = np.maximum(slots + delay[first:last], slots + current)
        shown = ordered_present(slots, lower, previous_p, floor[first:last])
        presented[first:last] = shown
        # Freeze each frame's deadline before applying its readiness bound.
        lateness[first:last] = shown - (slots + current)
        residual[first:last] = np.diff(shown, prepend=previous_p) - intervals[first:last]
        if first == 0:
            residual[0] = 0
        previous_p = shown[-1]
        previous_b = current[-1]

        # Read only feedback which is actually available by this wall-clock tick.
        completed = int(np.searchsorted(presented[:last], second + 1, side="right"))
        oldest = int(np.searchsorted(presented[:completed], second + 1 - policy.history,
                                     side="right"))
        valid = eligible[oldest:completed]
        history = required[oldest:completed][valid]
        actual_misses = lateness[oldest:completed][valid] > policy.tolerance + EPS
        observed_miss_rate = float(np.mean(actual_misses)) if len(history) else 0.
        tail = (1 - policy.goal) * policy.tail_factor
        probability = 1 - tail
        strategy = policy.name.removesuffix("_step").removesuffix("_bounded")
        if not len(history):
            candidate = target
        elif strategy == "mean":
            candidate = float(np.mean(np.maximum(0, delay[oldest:completed][valid]
                                                  - policy.tolerance))) if len(history) else target
        elif strategy == "mean_hitches":
            positive = history[history > 0]
            candidate = float(np.mean(positive)) if len(positive) else 0.
        elif strategy == "raw":
            candidate = nearest_rank(np.maximum(0, delay[oldest:completed][valid]
                                                 - policy.tolerance), probability)
        elif strategy == "binary":
            if observed_miss_rate > 1 - policy.goal:
                candidate = target + .001
            elif observed_miss_rate < (1 - policy.goal) / 2:
                candidate = target - .00025
            else:
                candidate = target
        elif strategy == "zero":
            candidate = 0
        elif strategy == "interval":
            candidate = nearest_rank(interval_required[oldest:completed][valid], probability)
        else:
            if strategy == "calibrated" and observed_miss_rate > 1 - policy.goal:
                tail *= (1 - policy.goal) / observed_miss_rate
                probability = 1 - tail
            candidate = nearest_rank(history, probability) if len(history) else target
        if strategy in ("raw", "required", "calibrated", "interval") and candidate > EPS:
            candidate += policy.guard
        candidate = float(np.clip(candidate, 0, policy.cap))
        if abs(candidate - target) > policy.deadband:
            target = candidate
        ticks.append((second + 1, target, observed_miss_rate, completed, len(history)))

    # Thirty seconds are a fixed startup reporting period, independent of policy.
    score = (source >= 30) & eligible
    errors = lateness[score]
    ticks = np.asarray(ticks)
    window_ticks = (ticks[:, 0] >= max(30, policy.history)) & (ticks[:, 4] > 0)
    deficit = np.maximum(0, ticks[window_ticks, 2] - (1 - policy.goal))
    window_rates = ticks[window_ticks, 2]
    # Truth includes unknown feedback too; unknowns are excluded only from learning.
    truth_score = (source >= 30) & (np.arange(count) > 0)
    truth_errors = lateness[truth_score]
    extra = np.maximum(0, presented[truth_score] - zero[truth_score])
    steady = score & ~((source >= 45) & (source < 60)) & ~((source >= 105) & (source < 135))
    jerk = np.abs(np.diff(np.diff(presented)))
    result = {
        "workload": work["name"], "seed": work["seed"], "policy": asdict(policy),
        "frames": count, "eligible_percent": 100 * np.mean(eligible[truth_score]),
        "actual_smooth_percent": 100 * float(np.mean(errors <= policy.tolerance + EPS)) if len(errors) else None,
        "truth_smooth_percent": 100 * np.mean(truth_errors <= policy.tolerance + EPS),
        "steady_smooth_percent": 100 * float(np.mean(lateness[steady] <= policy.tolerance + EPS)) if np.any(steady) else None,
        "worst_window_smooth_percent": 100 * (1 - max(window_rates)) if len(window_rates) else None,
        "windows_meeting_goal_percent": 100 * float(np.mean(window_rates <= 1 - policy.goal + EPS)) if len(window_rates) else None,
        "window_deficit_mean_pp": 100 * float(np.mean(deficit)) if len(deficit) else None,
        "added_latency_mean_ms": 1000 * float(np.mean(extra)),
        "added_latency_p95_ms": 1000 * float(np.quantile(extra, .95)),
        "added_latency_p99_ms": 1000 * float(np.quantile(extra, .99)),
        "buffer_mean_ms": 1000 * float(np.mean(buffers[truth_score])),
        "buffer_max_ms": 1000 * float(np.max(buffers)),
        "frame_lateness_p99_ms": 1000 * float(np.quantile(truth_errors, .99)),
        "frame_lateness_max_ms": 1000 * float(np.max(truth_errors)),
        "cadence_residual_p99_ms": 1000 * float(np.quantile(np.abs(residual[truth_score]), .99)),
        "cadence_within_tolerance_percent": 100 * float(np.mean(np.abs(residual[truth_score]) <= policy.tolerance + EPS)),
        "constant_cap_smooth_percent": 100 * float(np.mean(required[score] <= policy.cap + EPS)) if np.any(score) else None,
        "presented_jerk_p99_ms": 1000 * float(np.quantile(jerk, .99)),
        "presented_jerk_over_2ms_percent": 100 * float(np.mean(jerk > .002)),
        "target_changes": int(np.count_nonzero(np.diff(ticks[:, 1]) > EPS)
                              + np.count_nonzero(np.diff(ticks[:, 1]) < -EPS)),
        "capped_ticks": int(np.count_nonzero(ticks[:, 1] >= policy.cap - EPS)),
        "minimum_presented_interval_ms": 1000 * float(np.min(np.diff(presented))),
    }
    if detail:
        result["timeline"] = {"source": source, "presented": presented,
                              "delay": delay, "buffer": buffers,
                              "required": required, "ticks": ticks}
    return result


def self_checks():
    rng = np.random.default_rng(901)
    p = Policy()
    w = make_workload("white_jitter", 17, 20)
    intervals, floor, zero, requirements, interval_requirements, _ = prepare(w, p)
    # Verify both vectorized presentation and the fixed-buffer event estimator
    # against direct recurrences; these are separate implementation paths.
    lower = w["source"] + w["delay"]
    slow = []
    previous = -1e6
    for bound, minimum in zip(lower, floor):
        previous = max(bound, previous + minimum)
        slow.append(previous)
    np.testing.assert_allclose(zero, slow, atol=1e-10, rtol=0)
    for b in np.r_[0., rng.uniform(0, .020, 40)]:
        shown = ordered_present(w["source"], np.maximum(lower, w["source"] + b), -1e6, floor)
        actual = np.abs(np.diff(shown) - intervals[1:]) > p.tolerance + EPS
        predicted = interval_requirements[1:] > b + EPS
        assert np.array_equal(actual, predicted), "Fixed-buffer predictor disagrees with presentation"
        frame_misses = shown - w["source"] - b > p.tolerance + EPS
        assert np.array_equal(frame_misses, requirements > b + EPS), "Frame deadline predictor disagrees with presentation"
    q = nearest_rank(requirements, p.goal)
    assert np.mean(requirements <= q + EPS) >= p.goal
    if q > 0:
        assert np.mean(requirements <= q - 1e-8) < p.goal
    assert nearest_rank(np.array([0.] * 98 + [.002, .007]), .98) == 0
    assert nearest_rank(np.array([0.] * 98 + [.002, .007]), .99) == .002
    assert nearest_rank(np.array([0.] * 98 + [.002, .007]), .995) == .007
    for name in ("clean", "source_idle"):
        result = simulate(make_workload(name, 0), p)
        assert result["actual_smooth_percent"] == 100
        assert result["buffer_max_ms"] == 0, name
    # A sustained eight-ms delay misses each frame's unshifted deadline until
    # sufficient protection is learned. Cadence and frame deadlines differ.
    w = make_workload("offset_plateau", 0)
    assert np.count_nonzero(prepare(w, p)[4]) == 1
    assert np.count_nonzero(prepare(w, p)[3]) > 1000
    assert abs(simulate(w, p)["buffer_max_ms"] - .007 * 1000) < 1e-5
    # Exact tolerance is accepted; unavailable feedback supplies no observations.
    w = make_workload("clean", 0, 40)
    w["delay"][500] = p.tolerance
    assert not np.any(prepare(w, p)[3])
    w["observed"][:] = False
    r = simulate(w, p)
    assert r["buffer_max_ms"] == 0 and r["eligible_percent"] == 0
    assert r["actual_smooth_percent"] is None and r["windows_meeting_goal_percent"] is None
    w = make_workload("clean", 0, 40)
    w["delay"][(w["source"] > .95) & (w["source"] < 1)] = .100
    r = simulate(w, p, detail=True)
    assert r["timeline"]["ticks"][0, 1] == 0, "Future feedback leaked into first update"
    # A controller must release demand when the evidence expires.
    w = make_workload("changing_jitter", 18)
    r = simulate(w, p, detail=True)
    assert np.max(r["timeline"]["ticks"][50:105, 1]) > 0
    assert r["timeline"]["ticks"][-1, 1] == 0
    # Avoid scoring an empty evidence population as a successful observation.
    for name in NAMES:
        work = make_workload(name, 4, 40)
        assert simulate(work, p)["minimum_presented_interval_ms"] >= 1000 / 120 - 1e-6
        bounded = replace(p, name="required_bounded", guard=p.tolerance)
        result = simulate(work, bounded, detail=True)
        intervals, floor, *_ = prepare(work, bounded)
        movement = np.diff(result["timeline"]["buffer"], prepend=0.)
        assert np.all(movement <= bounded.tolerance + EPS)
        assert np.all(-movement <= intervals - floor + EPS)
        assert result["minimum_presented_interval_ms"] >= 1000 / 120 - 1e-6
    return "PASS: recurrence, 82 fixed-buffer equivalences, minimum sufficient percentile, clean/idle, per-frame plateau, tolerance, unknowns, causal feedback, expiry, physical floor, bounded movement in all 12 workloads"


def aggregate(rows):
    fields = ("actual_smooth_percent", "truth_smooth_percent", "steady_smooth_percent", "added_latency_mean_ms",
              "added_latency_p95_ms", "buffer_mean_ms", "target_changes",
              "windows_meeting_goal_percent", "window_deficit_mean_pp")
    out = {key: float(np.mean([r[key] for r in rows])) for key in fields}
    out["worst_workload_smooth_percent"] = min(r["actual_smooth_percent"] for r in rows)
    out["worst_window_smooth_percent"] = min(r["worst_window_smooth_percent"] for r in rows)
    out["runs"] = len(rows)
    goal = rows[0]["policy"]["goal"] * 100
    out["runs_meeting_goal_percent"] = 100 * np.mean([r["actual_smooth_percent"] >= goal - EPS for r in rows])
    feasible = [r for r in rows if r["constant_cap_smooth_percent"] >= goal - EPS]
    out["feasible_runs"] = len(feasible)
    out["feasible_runs_meeting_goal_percent"] = 100 * float(np.mean([r["actual_smooth_percent"] >= goal - EPS for r in feasible])) if feasible else None
    return out


def policy_key(policy):
    return json.dumps(asdict(policy), sort_keys=True)


def evaluate(policies, works, stage):
    all_rows = []
    summaries = []
    start = time.monotonic()
    for index, policy in enumerate(policies):
        rows = [simulate(w, policy) for w in works]
        all_rows.extend(rows)
        summary = {"policy": asdict(policy), **aggregate(rows)}
        summaries.append(summary)
        if index % 8 == 0 or index == len(policies) - 1:
            print(f"{stage}: {index + 1}/{len(policies)} policies, "
                  f"{(index + 1) * len(works)} runs, {time.monotonic() - start:.1f}s", flush=True)
    return all_rows, summaries


def ranking(summary):
    # Predeclared objective: meet the goal on individual post-startup runs first;
    # minimize excess rolling-window misses next, then added latency. Aggregate
    # quality alone cannot hide failing workloads.
    return (-summary["runs_meeting_goal_percent"],
            summary["window_deficit_mean_pp"], summary["added_latency_mean_ms"])


def print_table(summaries):
    print("policy       hist rise fall tail guard smooth% steady% runs-at-goal% windows% extra-ms budget-ms")
    for r in summaries:
        p = r["policy"]
        print(f"{p['name']:12s} {p['history']:4.0f} {p['rise'] * 1000:4.1f}"
              f" {p['fall'] * 1000:4.1f} {p['tail_factor']:4.2f}"
              f" {p['guard'] * 1000:5.2f} {r['actual_smooth_percent']:7.3f} {r['steady_smooth_percent']:7.3f} {r['runs_meeting_goal_percent']:13.1f}"
              f" {r['windows_meeting_goal_percent']:8.1f} {r['added_latency_mean_ms']:8.3f}"
              f" {r['buffer_mean_ms']:9.3f}")


def plot_example(directory, selected):
    os.environ.setdefault("MPLCONFIGDIR", "/tmp/vrr20-matplotlib")
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    fig, axes = plt.subplots(3, 1, figsize=(12, 9), sharex=True, constrained_layout=True)
    for name, color in (("raw", "#bf616a"), ("required", "#5e81ac")):
        policy = replace(selected, name=name)
        result = simulate(make_workload("changing_jitter", 5001), policy, detail=True)
        t = result["timeline"]
        axes[0].plot(t["source"][::12], 1000 * t["buffer"][::12], color=color, label=name)
        axes[1].plot(t["ticks"][:, 0], 100 * (1 - t["ticks"][:, 2]), color=color, label=name)
        axes[2].plot(t["source"][::12], 1000 * (t["presented"] - t["source"])[::12], color=color, alpha=.8)
    axes[0].set_ylabel("Applied buffer (ms)")
    axes[1].set_ylabel("Frames within deadline + tolerance (%)")
    axes[1].axhline(selected.goal * 100, color="black", linestyle="--", label="goal")
    axes[2].set_ylabel("Source-slot to presentation (ms)")
    axes[2].set_xlabel("Time (s)")
    for ax in axes:
        ax.axvspan(45, 105, color="gray", alpha=.1)
        ax.grid(alpha=.2)
    axes[0].legend()
    axes[1].legend()
    fig.suptitle("Synthetic changing jitter: one-second target updates\n"
                 "Shading marks changed input conditions; model timings, not measured scanout")
    fig.savefig(directory / "example.png", dpi=150)
    plt.close(fig)


def confirm(directory, quick=False, bounded=False):
    """Fresh confirmation of a simple rule, keeping history fixed at 120 s."""
    start = time.monotonic()
    print(self_checks(), flush=True)
    base = Policy(history=120, guard=.001, tail_factor=1)
    # Chosen from the earlier family comparison, with no hidden increase to the
    # user's selected percentile. The reserve equals tolerance in this example.
    policies = ([base, replace(base, name="raw"), replace(base, name="binary"),
                 replace(base, cap=.050), replace(base, cap=.050, tail_factor=.25)] if not bounded else
                [base, replace(base, name="required_bounded"),
                 replace(base, name="required_bounded", cap=.050),
                 replace(base, name="required_bounded", cap=.050, tail_factor=.5),
                 replace(base, name="required_bounded", cap=.050, tail_factor=.25)])
    seeds = list(range(23001, 23003 if quick else 23017)) if not bounded else list(range(31001, 31003 if quick else 31017))
    works = [make_workload(n, s, 600) for s in seeds for n in NAMES]
    rows, summary = evaluate(policies, works, "bounded confirmation" if bounded else "confirmation")
    print_table(summary)
    # Never silently drop the difficult case from the primary summary. Also
    # report the cap-feasible group so infeasibility does not hide differences.
    feasible_summary = []
    workload_summary = []
    for p in policies:
        these = [r for r in rows if r["policy"] == asdict(p)]
        feasible = [r for r in these if r["constant_cap_smooth_percent"] >= p.goal * 100 - EPS]
        feasible_summary.append({"policy": asdict(p), **aggregate(feasible)})
        for n in NAMES:
            group = [r for r in these if r["workload"] == n]
            workload_summary.append({"policy": asdict(p), "workload": n, **aggregate(group)})
    out = {"summary": summary, "cap_feasible_summary": feasible_summary,
           "by_workload": workload_summary, "runs": rows,
           "seeds": seeds, "script_sha256": hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
           "simulation_runs": len(rows), "simulated_frame_count": sum(r["frames"] for r in rows),
           "elapsed_seconds": time.monotonic() - start,
           "primary_metric": "actual present > mapped source slot + assigned buffer + tolerance",
           "assumptions": __doc__}
    stem = "bounded-confirmation" if bounded else "confirmation"
    (directory / f"{stem}.json").write_text(json.dumps(out, indent=2) + "\n")
    (directory / f"{stem}-experiment.py").write_text(Path(__file__).read_text())
    if bounded:
        print(f"Bounded confirmation saved: {len(rows)} runs, {out['simulated_frame_count']:,} frame decisions", flush=True)
        return

    os.environ.setdefault("MPLCONFIGDIR", "/tmp/vrr20-matplotlib")
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    fig, axes = plt.subplots(2, 1, figsize=(11, 7), sharex=True, constrained_layout=True)
    work = make_workload("slow_drift", 23001)
    axes[0].plot(work["source"], 1000 * work["delay"], color="black", linestyle=":", label="Readiness delay")
    for guard, label, color in ((0., "No reserve", "#bf616a"),
                               (.001, "1 ms reserve", "#5e81ac")):
        r = simulate(work, replace(base, history=15, guard=guard), detail=True)
        t = r["timeline"]
        axes[0].plot(t["source"][::12], 1000 * t["buffer"][::12], color=color, label=label)
        axes[1].plot(t["ticks"][:, 0], 100 * (1 - t["ticks"][:, 2]), color=color, label=label)
    axes[0].set_ylabel("Applied buffer / input delay (ms)")
    axes[1].set_ylabel("Frames within deadline + tolerance (%)")
    axes[1].set_xlabel("Time (s)")
    axes[1].axhline(99.5, color="black", linestyle="--", label="99.5% goal")
    for ax in axes:
        ax.grid(alpha=.2)
        ax.legend()
    fig.suptitle("Synthetic rising delay: one-second updates need tracking room\n"
                 "Same 99.5% target, 1 ms tolerance and 15-second history in both runs")
    fig.savefig(directory / "tracking-reserve.png", dpi=150)
    plt.close(fig)
    print(f"Confirmation saved: {len(rows)} runs, {out['simulated_frame_count']:,} frame decisions", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=Path("/tmp/vrr20-frame-experiments"))
    parser.add_argument("--quick", action="store_true", help="Smaller development run")
    parser.add_argument("--confirm-only", action="store_true", help="Fresh fixed-120-second confirmation and cap comparison")
    parser.add_argument("--bounded-only", action="store_true", help="Compare tolerance-bounded movement against per-second rise/fall rates")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    if args.confirm_only or args.bounded_only:
        confirm(args.output, args.quick, args.bounded_only)
        return
    (args.output / "experiment.py").write_text(Path(__file__).read_text())
    start = time.monotonic()
    print(self_checks(), flush=True)
    training_seeds = [11, 22] if args.quick else [11, 22, 33, 44]
    works = [make_workload(name, seed) for seed in training_seeds for name in NAMES]
    comparison = [Policy(name=name) for name in (
        "zero", "mean", "mean_hitches", "binary", "raw_step", "raw",
        "required_step", "required", "calibrated", "interval")]
    comparison.append(Policy(name="required", guard=.00025))
    comparison_rows, comparison_summary = evaluate(comparison, works, "compare")
    print_table(comparison_summary)
    (args.output / "comparison.json").write_text(json.dumps(
        {"summary": comparison_summary, "runs": comparison_rows}, indent=2) + "\n")

    histories = [5, 15] if args.quick else [5, 15, 30]
    rises = [.004, .016]
    falls = [.001] if args.quick else [.001, .004]
    tails = [1, .5] if args.quick else [1, .5, .25]
    guards = [0, .00025] if args.quick else [0, .00025, .001]
    candidates = [Policy(history=h, rise=r, fall=f, tail_factor=t, guard=g)
                  for h in histories for r in rises for f in falls for t in tails for g in guards]
    tuning_rows, tuning_summary = evaluate(candidates, works, "tune")
    ranked = sorted(tuning_summary, key=ranking)
    print("\nTop candidates under the predeclared quality-first objective:")
    print_table(ranked[:10])
    (args.output / "tuning.json").write_text(json.dumps(
        {"summary": ranked, "runs": tuning_rows}, indent=2) + "\n")

    # Select before looking at the held-out results. Include the simplest
    # uncalibrated rule and raw-delay comparator at the selected actuator rates.
    best = Policy(**ranked[0]["policy"])
    validation = list({policy_key(p): p for p in [
        best, replace(best, tail_factor=1), replace(best, name="raw"),
        replace(best, name="calibrated", tail_factor=1),
        Policy(),
        replace(best, guard=0), replace(best, cap=.050),
    ]}.values())
    held_seeds = range(5001, 5003) if args.quick else range(5001, 5017)
    held = [make_workload(name, seed) for seed in held_seeds for name in NAMES]
    held_rows, held_summary = evaluate(validation, held, "held-out")
    print("\nHeld-out results (no retuning):")
    print_table(held_summary)
    (args.output / "held-out.json").write_text(json.dumps(
        {"selected_before_validation": asdict(best), "summary": held_summary,
         "runs": held_rows}, indent=2) + "\n")

    # The user's history is a setting, not something the optimizer may silently
    # replace. Report a winner per history and test the 120-second preset on runs
    # long enough to fill and expire that window. No parameters are retuned.
    by_history = {str(h): min((r for r in tuning_summary if r["policy"]["history"] == h),
                             key=ranking) for h in histories}
    long_policies = [replace(best, history=120, name=n, tail_factor=t)
                     for n, t in (("required", best.tail_factor), ("required", 1),
                                  ("raw", best.tail_factor), ("binary", 1))]
    long_works = [make_workload(name, seed, 600)
                  for seed in (range(16001, 16003) if args.quick else range(16001, 16009))
                  for name in NAMES]
    long_rows, long_summary = evaluate(long_policies, long_works, "120-second history")
    (args.output / "long-window.json").write_text(json.dumps(
        {"best_per_history": by_history, "summary": long_summary, "runs": long_rows}, indent=2) + "\n")
    print("\n120-second history (600-second runs, no retuning):")
    print_table(long_summary)

    # Test the same selected law at other user settings, without selecting again.
    sensitivity = [replace(best, goal=g, tolerance=t)
                   for g in (.98, .99, .995, .999) for t in (.0005, .001, .002)]
    sensitivity_works = [make_workload(name, seed) for seed in (9001, 9002)
                         for name in NAMES]
    sensitive_rows, sensitive_summary = evaluate(sensitivity, sensitivity_works, "settings")
    (args.output / "settings.json").write_text(json.dumps(
        {"summary": sensitive_summary, "runs": sensitive_rows}, indent=2) + "\n")
    cap_policies = [replace(best, cap=c) for c in (.010, .020, .050)]
    cap_works = [make_workload(n, s, 600) for s in (19001, 19002) for n in NAMES]
    cap_rows, cap_summary = evaluate(cap_policies, cap_works, "buffer caps")
    (args.output / "caps.json").write_text(json.dumps(
        {"summary": cap_summary, "runs": cap_rows}, indent=2) + "\n")
    plot_example(args.output, best)
    manifest = {
        "script_sha256": hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
        "numpy_version": np.__version__, "elapsed_seconds": time.monotonic() - start,
        "training_seeds": training_seeds, "held_out_seeds": list(held_seeds),
        "sensitivity_seeds": [9001, 9002], "source_fps": [116, 119.5, 30],
        "display_max_hz": 120, "seconds_per_run": 180,
        "self_checks": self_checks(), "selected": asdict(best),
        "simulation_runs": sum(map(len, (comparison_rows, tuning_rows, held_rows, sensitive_rows, long_rows, cap_rows))),
        "simulated_frame_count": sum(r["frames"] for rows in (
            comparison_rows, tuning_rows, held_rows, sensitive_rows, long_rows, cap_rows) for r in rows),
        "limitations": __doc__,
        "primary_metric": "frame lateness = actual present - (mapped source slot + assigned buffer); miss iff lateness > tolerance",
        "note": "All frames in the eligible population count; no input-dependent deadline shift. Interval cadence is diagnostic only.",
        "ranking": "maximize individual runs meeting goal, minimize mean window deficit, then mean extra latency",
        "feedback": "only identity-matched adjacent observed frames presented by update time; unknowns excluded",
    }
    (args.output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"\nSaved {manifest['simulation_runs']} runs / {manifest['simulated_frame_count']:,}"
          f" frame decisions to {args.output}; {manifest['elapsed_seconds']:.1f}s", flush=True)


if __name__ == "__main__":
    main()
