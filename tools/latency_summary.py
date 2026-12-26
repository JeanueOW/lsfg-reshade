"""Measure real-frame latency for tools/latency.ps1 using only the Python standard library.

PresentMon and WGC are separate experiments. Never pool them. Report a mean
of round means, so faster runs don't count more. Milliseconds throughout.
"""
import argparse
from bisect import bisect_left
from collections import defaultdict
import configparser
import csv
import json
import math
from pathlib import Path
import re
import statistics as stats
import sys


TRIM = 10  # avoid the transition from a static warmup frame and the final drain


def load(path):
    with path.open(encoding="utf-8-sig", newline="") as stream:
        return list(csv.DictReader(stream))


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def rate(stamps):
    require(len(stamps) > 1 and stamps[-1] > stamps[0], "too few timestamps")
    return (len(stamps) - 1) * 1000 / (stamps[-1] - stamps[0])


def p95(values):
    return sorted(values)[(len(values) * 95 - 1) // 100] if values else None


def pair_chain(outputs, presents):
    """A plugin Present may block for milliseconds before DXGI logs it.

    For each candidate swap chain there must be exactly one ETW call inside
    each successive call window. Require consecutive, unique matches, including
    dropped events. Nearest timestamps can silently select a hidden swap chain.
    """
    chains = defaultdict(list)
    for event in presents:
        chains[event["SwapChainAddress"]].append(event)
    matches = []
    for chain in chains.values():
        chain.sort(key=lambda e: int(e["QPCTime"]))
        stamps = [int(e["QPCTime"]) for e in chain]
        start = bisect_left(stamps, outputs[0][2])
        candidates = chain[start:start + len(outputs)]
        if len(candidates) != len(outputs):
            continue
        if all(lo <= int(row["QPCTime"]) < hi for (_, _, lo, hi), row in zip(outputs, candidates)):
            if start + len(outputs) == len(chain) or stamps[start + len(outputs)] >= outputs[-1][3]:
                matches.append(candidates)
    require(len(matches) == 1, f"expected one exact swap-chain match, got {len(matches)}")
    return matches[0]


def timing_stages(game, records):
    # For fixed integer factors the pacer's last target is the real frame.
    # Offset is assigned before expiry decisions. Keep those targets too.
    start = {int(g["present_id"]): int(g["start_qpc"]) * 1000 / int(g["qpc_frequency"]) for g in game}
    targets = [r for r in records if r["type"] in ("real", "expired") and
               int(r["frame"]) in start and float(r["t"]) == 1]
    # A truncated trace could otherwise turn missing real frames into a
    # coverage drop and make the measured survivors look faster.
    endpoints = [int(r["frame"]) for r in targets]
    endpoints.extend(int(r["frame"]) for r in records if r["type"] == "dropped" and int(r["frame"]) in start)
    require(sorted(endpoints) == list(start), "missing or duplicate real-frame decision")
    if not targets:
        return None, None
    ready = stats.mean(float(r["arrival_ms"]) - start[int(r["frame"])] for r in targets)
    offset = stats.mean(float(r["planned_ms"]) - float(r["arrival_ms"]) for r in targets)
    return ready, offset


def etw(directory, game, to_ms, pid):
    rows = load(directory / "present.csv")
    require(rows and all(r["Application"].lower() == "fgprobe.exe" and r["ProcessID"] == pid for r in rows),
            "PresentMon process mismatch")
    trace = directory / "trace.csv"
    ids = {int(g["present_id"]): int(g["frame"]) for g in game}
    require(list(ids) == list(range(min(ids), min(ids) + len(game))), "non-contiguous Present IDs")
    expired, expired_real = 0, 0
    stages = None, None
    if trace.exists():
        records = load(trace)
        outcomes = [int(r["frame"]) for r in records if r["type"] in ("arrival", "dropped") and int(r["frame"]) in ids]
        require(sorted(outcomes) == list(ids), "incomplete or duplicate engine inputs")
        stale = [r for r in records if r["type"] == "expired" and int(r["frame"]) in ids]
        expired = len(stale)
        expired_real = sum(float(r["t"]) == 1 for r in stale)
        stages = timing_stages(game, records)
        calls = [r for r in records if r["type"] in ("generated", "real", "direct")]
        outputs = [(ids[int(a["frame"])], a["type"], int(a["qpc"]), int(b["qpc"]))
                   for a, b in zip(calls, calls[1:]) if int(a["frame"]) in ids]
        require(outputs and all(x[1] != "direct" for x in outputs), "generation inactive during measurement")
        require(max(int(r["frame"]) for r in records) >= max(ids) + 1, "missing end of engine trace")
    else:
        require(directory.name.startswith("bare-"), "missing engine trace")
        outputs = [(int(g["frame"]), "real", int(g["before_present_qpc"]), int(g["after_present_qpc"]) + 1)
                   for g in game]
    matched = pair_chain(outputs, rows)
    modes, seen, first, stamps = set(), {}, {}, []
    real_gaps = []
    last_real = False
    for (frame, kind, _, _), row in zip(outputs, matched):
        modes.add(row["PresentMode"])
        if row["Dropped"] == "1":
            continue
        delay = float(row["msUntilDisplayed"])
        require(row["Dropped"] == "0" and math.isfinite(delay) and delay >= 0, "invalid display event")
        stamp = to_ms(int(row["QPCTime"])) + delay
        if last_real:
            real_gaps.append(stamp - stamps[-1])
        stamps.append(stamp)
        first.setdefault(frame, stamp)
        last_real = kind == "real"
        if last_real:
            require(frame not in seen, "duplicate real frame")
            seen[frame] = stamp
    extra = dict(first=first, expired=expired, expired_real=expired_real, dropped=len(matched) - len(stamps),
                 ready=stages[0], offset=stages[1], real_intervals=len(real_gaps),
                 short_real_intervals=sum(g < 1 for g in real_gaps),
                 median_real_gap=stats.median(real_gaps) if real_gaps else None)
    return seen, stamps, " / ".join(sorted(modes)), 0, extra


def wgc(directory, game, origin_ms, samples):
    """Read the moving stripe even when a whole run has no real endpoints."""
    lo, hi = int(game[0]["frame"]), int(game[-1]["frame"])
    seen, stamps, previous = {}, [], None
    bad, unreadable = 0, 0
    rows = load(directory / "capture.csv")
    require(len(rows) == samples, "incomplete capture log")
    for row in rows:
        frame, phase = int(row["frame"]), float(row["time"])
        if not math.isfinite(phase):
            if previous is not None and lo <= previous < hi:
                unreadable += 1
                bad += row["seam"] != "1"
            continue
        real = row["valid"] == "1" and abs(phase - frame) < .02
        # At the seam an interpolated stripe may momentarily be out of order.
        # Count distinct samples, keeping only the first timestamp for each real ID.
        stamp = int(row["stamp_100ns"]) / 10000 - origin_ms
        if real and lo <= frame <= hi and frame not in seen:
            seen[frame] = stamp
        if previous != phase and lo - 1 + .02 < phase <= hi + .02:
            stamps.append(stamp)
        previous = phase
    require(not bad, f"{bad} unreadable stripe positions away from wraparound")
    return seen, stamps, "WGC", unreadable, {}


def check_config(directory, flow_scale):
    if not directory.name.startswith(("takeover", "overlay")):
        return
    ini = configparser.ConfigParser()
    ini.read(directory / "ReShade.ini", encoding="utf-8-sig")
    cfg = ini["LSFG"]
    keys = dict(Algorithm="4", Enabled="1", FlowScale=str(flow_scale), BaseFpsLimit="0", MaxFrameLatency="3", SyncMode="off")
    kind, factor = re.match(r"(takeover|overlay)([234])-", directory.name).groups()
    keys.update(Presentation=kind, Multiplier=factor)
    queues = re.search(r"-q(\d)g(\d)\.", directory.name)
    if queues:
        keys.update(QueueTarget=queues[1], MaxGpuQueuedFrames=queues[2])
    for key, value in keys.items():
        require(cfg.get(key) == value, f"unexpected setting {key}")


def analyse(directory, manifest):
    check_config(directory, manifest.get("flow_scale", 75))
    recorder = (directory / "recorder.txt").read_text(encoding="utf-8-sig")
    require(recorder.strip().endswith(" focused=1 probe_exit=0"), "focus lost or probe failed")
    game = load(directory / "probe.csv")
    require(len(game) > 2 * TRIM + 1, "probe log too short")
    hz = int(game[0]["qpc_frequency"])
    origin = int(game[0]["start_qpc"])

    def to_ms(ticks):
        return (ticks - origin) * 1000 / hz

    size = game[0]["width"] + "x" + game[0]["height"]
    last_end = origin
    for i, row in enumerate(game, 1):
        require(int(row["frame"]) == i and int(row["qpc_frequency"]) == hz and
                last_end <= int(row["start_qpc"]) <= int(row["before_present_qpc"]) <= int(row["after_present_qpc"]) and
                row["width"] + "x" + row["height"] == size, "invalid probe row")
        last_end = int(row["after_present_qpc"])
    require(abs(to_ms(int(game[-1]["start_qpc"])) - manifest["seconds"] * 1000) < 200, "truncated probe log")
    game = game[TRIM:-TRIM]
    begin = {int(g["frame"]): to_ms(int(g["start_qpc"])) for g in game}
    before = {int(g["frame"]): to_ms(int(g["before_present_qpc"])) for g in game}
    if manifest["observer"] == "PresentMon":
        pid = re.search(r"pid=(\d+)", recorder)
        require(pid, "missing process ID")
        events = etw(directory, game, to_ms, pid[1])
    else:
        count = re.match(r"samples=(\d+) clipped=0 ", recorder)
        require(manifest["observer"] == "WGC" and count, "missing or clipped WGC recording")
        events = wgc(directory, game, origin * 1000 / hz, int(count[1]))
    seen, stamps, mode, unreadable, extra = events
    first = extra.pop("first", {})
    latency = [t - begin[i] for i, t in seen.items()]
    present = [t - before[i] for i, t in seen.items()]
    earliest = [t - begin[i] for i, t in first.items()]
    require(all(t >= before[i] for i, t in first.items()) and all(t >= 0 for t in present), "negative latency")
    if directory.name.startswith("bare-"):
        require(len(seen) > .95 * len(game), "bare control lost too many real frames")
    gaps = [b - a for a, b in zip(stamps, stamps[1:])]
    require(gaps and min(gaps) >= -1e-6, "display timestamps went backwards")
    return dict(resolution=size, mode=mode, source=len(game), observed=len(seen), samples=len(stamps),
                latency=stats.mean(latency) if latency else None, median=stats.median(latency) if latency else None,
                p95=p95(latency), present=stats.mean(present) if present else None,
                first=stats.mean(earliest) if earliest else None, first_p95=p95(earliest), referenced=len(first) if earliest else None,
                ready=extra.get("ready"), offset=extra.get("offset"), expired=extra.get("expired"),
                expired_real=extra.get("expired_real"), dropped=extra.get("dropped"),
                real_intervals=extra.get("real_intervals"), short_real_intervals=extra.get("short_real_intervals"),
                median_real_gap=extra.get("median_real_gap"),
                base=rate(list(begin.values())), output=rate(stamps),
                coverage=100 * len(seen) / len(game), gap_p95=p95(gaps),
                under_1ms=100 * sum(g < 1 for g in gaps) / len(gaps),
                ties=sum(abs(g) < 1e-6 for g in gaps), unreadable=unreadable)


def write_table(path, rows):
    with path.open("w", encoding="utf-8", newline="") as stream:
        writer = csv.DictWriter(stream, list(rows[0]), lineterminator="\n")
        writer.writeheader()
        for row in rows:
            writer.writerow({key: f"{x:.6f}" if isinstance(x, float) else x for key, x in row.items()})


def comparisons(cases):
    """Positive differences mean the paired 0/0 run had a lower value."""
    for name, left in sorted(cases.items()):
        if not name.endswith("-q0g0"):
            continue
        prefix = name[:-5]
        right = cases.get(prefix + "-q1g1", {})
        for n in sorted(left.keys() & right.keys()):
            result = {"case": prefix, "round": n}
            for key in ("latency", "median", "p95", "present", "first", "first_p95",
                        "ready", "offset", "base", "output", "coverage", "gap_p95", "under_1ms"):
                a, b = left[n][key], right[n][key]
                result[key] = b - a if a is not None and b is not None else None
            yield result


def standalone_pairs(cases):
    """Measure changes from standalone LS in matched WGC runs. Negative latency means less delay."""
    for name, standalone in sorted(cases.items()):
        match = re.fullmatch(r"ls([234])-(light|full|cap40|cap90)(?:-(?:wgc|dxgi)[0-2]m[1-9])?", name)
        if not match:
            continue
        addon = f"takeover{match[1]}-{match[2]}-q0g0"
        paired = cases.get(addon, {})
        for n in sorted(standalone.keys() & paired.keys()):
            baseline, sample = standalone[n], paired[n]
            require(baseline["mode"] == sample["mode"] == "WGC", "standalone comparison requires WGC")
            row = dict(case=name, addon=addon, round=n)
            for key in ("latency", "median", "p95", "present", "base", "output", "gap_p95"):
                value, reference = sample[key], baseline[key]
                row[key] = value - reference if value is not None and reference is not None else None
            row.update(ls_coverage=baseline["coverage"], addon_coverage=sample["coverage"])
            yield row


def check_matrix(cases, expected):
    """Prevent a changed case list or interrupted round from biasing a comparison."""
    require(set(cases) == set(expected), "missing or unexpected cases")
    rounds = {n for group in cases.values() for n in group}
    require(rounds == set(range(1, len(rounds) + 1)), "non-contiguous round numbers")
    for name, observed in cases.items():
        require(observed.keys() == rounds, f"incomplete rounds for {name}")


def main(root, partial=False):
    manifest = json.loads((root / "run.json").read_text(encoding="utf-8-sig"))
    cases = defaultdict(dict)
    rows = []
    for directory in sorted(root.iterdir()):
        if not directory.is_dir():
            continue
        if directory.name.endswith(".failed"):
            print(f"WARNING: failed recording excluded: {directory.name}", file=sys.stderr)
            continue
        name, _, number = directory.name.rpartition(".")
        if not number.isdigit() or (partial and not (directory / "recorder.txt").exists()):
            continue
        try:
            result = analyse(directory, manifest)
        except (OSError, ValueError, KeyError) as error:
            raise ValueError(f"{directory.name}: {error}") from error
        cases[name][int(number)] = result
        rows.append({"case": name, "round": int(number), **result})
    require(rows, "no completed runs")
    require(len({r["resolution"] for r in rows}) == 1, "resolution changed across runs")
    if not partial and "cases" in manifest:
        check_matrix(cases, manifest["cases"])
    pairs = list(comparisons(cases))
    standalone = list(standalone_pairs(cases))
    if not partial:
        write_table(root / "rounds.csv", rows)
        if pairs:
            write_table(root / "pairs.csv", pairs)
        if standalone:
            write_table(root / "ls-pairs.csv", standalone)
    flow = manifest.get("flow_scale", 75)
    print(f"{manifest['observer']}  {manifest.get('api', 'd3d11')}  {rows[0]['resolution']}  "
          f"flow {str(flow) + '%' if flow else 'auto'}  {manifest['seconds']} s per run")
    print(f"{'case':<26}{'n':>3}{'mean':>8}{'sd':>7}{'median':>8}{'p95':>8}{'present':>9}{'first':>8}"
          f"{'base':>8}{'output':>8}{'seen %':>8}{'gap95':>8}{'<1ms %':>8}")
    for name, rounds in sorted(cases.items()):
        lat = [r["latency"] for r in rounds.values()]
        sd = f"{stats.stdev(lat):7.2f}" if len(lat) > 1 and None not in lat else "     --"
        def average(key):
            values = [r[key] for r in rounds.values()]
            return f"{stats.mean(values):8.2f}" if None not in values else "      --"
        metrics = ("median", "p95", "present", "first", "base", "output", "coverage", "gap_p95", "under_1ms")
        rest = "".join(average(k) for k in metrics)
        print(f"{name:<26}{len(lat):>3}{average('latency')}{sd} {rest}")
    for name in sorted({p["case"] for p in pairs}):
        for key in ("latency", "first"):
            d = [p[key] for p in pairs if p["case"] == name]
            if None not in d:
                print(f"{name} {key}   1/1 minus 0/0   n={len(d)}   mean {stats.mean(d):+.2f} ms"
                      f"   range [{min(d):+.2f}, {max(d):+.2f}]")
            elif any(x is not None for x in d):
                print(f"{name} {key}   omitted, {d.count(None)} of {len(d)} pairs lack samples")
    for name in sorted({p["case"] for p in standalone}):
        group = [p for p in standalone if p["case"] == name]
        values = [p["latency"] for p in group]
        if None in values:
            print(f"{name} omitted, {values.count(None)} of {len(values)} pairs lack samples")
            continue
        minimum = min(min(p["ls_coverage"], p["addon_coverage"]) for p in group)
        print(f"{name} Takeover 0/0 latency reduction vs LS   n={len(values)}   mean {stats.mean(values):+.2f} ms"
              f"   range [{min(values):+.2f}, {max(values):+.2f}]   lowest coverage {minimum:.2f}%")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", type=Path, nargs="+")
    parser.add_argument("--partial", action="store_true", help="print completed cases without writing tables")
    args = parser.parse_args()
    for root in args.results:
        main(root, args.partial)
