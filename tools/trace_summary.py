"""Summarize a run_probe results directory. Times are in milliseconds."""
import csv
from pathlib import Path
import statistics
import sys


def rows(directory, name):
    with (directory / (name + ".csv")).open(encoding="utf-8-sig") as stream:
        return list(csv.DictReader(stream))


def distribution(values):
    if not values:
        return ["-"] * 3
    return [f"{v:.3f}" for v in (statistics.mean(values), statistics.median(values),
                               sorted(values)[(len(values) * 95 - 1) // 100])]


def summarize(directory):
    game = rows(directory, "probe")
    capture = rows(directory, "verify")
    before = {int(f["frame"]): int(f["before_present_qpc"]) * 1000 / int(f["qpc_frequency"]) for f in game}
    unique = [s for s in capture if s["kind"] in ("real", "generated", "wrap")]
    latency = [int(s["timestamp_100ns"]) / 10000 - before[int(s["frame"])]
               for s in unique if s["kind"] == "real" and int(s["frame"]) in before]
    elapsed = int(unique[-1]["timestamp_100ns"]) - int(unique[0]["timestamp_100ns"]) if unique else 0
    fps = (len(unique) - 1) * 1e7 / elapsed if elapsed else 0
    trace = rows(directory, "trace") if (directory / "trace.csv").exists() else []
    trace = [r for r in trace if r["qpc"] != "qpc"]
    start = int(game[0]["before_present_qpc"])
    # A queued warmup frame can be presented after the first measured arrival.
    start_ms = start * 1000 / int(game[0]["qpc_frequency"])
    measured = [r for r in trace if float(r["arrival_ms"]) >= start_ms]
    errors = [abs(float(r["error_ms"])) for r in measured if r["type"] in ("generated", "real")]
    expired = sum(r["type"] == "expired" for r in measured)
    yield from (directory.parent.name + "/" + directory.name, f"{fps:.3f}", str(len(latency)), *distribution(latency),
                str(len(errors)), *distribution(errors), str(expired))


if __name__ == "__main__":
    print("run fps real mean median p95 presents abs_mean abs_median abs_p95 expired")
    for arg in sys.argv[1:]:
        path = Path(arg)
        for case in ([path] if (path / "probe.csv").exists() else sorted(path.glob("[0-9]*"))):
            if (case / "probe.csv").exists():
                print(" ".join(summarize(case)))
