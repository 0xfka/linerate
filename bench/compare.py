#!/usr/bin/env python3
"""Turns a bench/run.sh report directory into a markdown table + results.json.

usage: compare.py <report_dir>   (markdown on stdout)
"""

import json
import re
import statistics
import sys
from pathlib import Path

STATS_RE = re.compile(r"linerate_stats packets=(\d+) bytes=(\d+) ns=(\d+)")

# (key, label, higher_is_better, format)
RUN_METRICS = [
    ("mpps", "Mpps", True, "{:.3f}"),
    ("gbps", "Read+parse GB/s", True, "{:.3f}"),
    ("ns_per_pkt", "ns/packet", False, "{:.3f}"),
    ("cycles_per_pkt", "cycles/packet", False, "{:.2f}"),
    ("ipc", "IPC", True, "{:.3f}"),
    ("branch_miss_per_kpkt", "branch-misses / 1k pkt", False, "{:.2f}"),
    ("cache_miss_per_kpkt", "cache-misses / 1k pkt", False, "{:.2f}"),
    ("llc_miss_per_kpkt", "LLC-load-misses / 1k pkt", False, "{:.2f}"),
    ("dtlb_miss_per_kpkt", "dTLB-load-misses / 1k pkt", False, "{:.3f}"),
    ("maxrss_mib", "peak RSS MiB (excl. hugetlb)", False, "{:.1f}"),
]
BUILD_METRICS = [
    ("build_s", "build time s", False, "{:.2f}"),
    ("warnings", "compiler warnings", False, "{:.0f}"),
    ("binary_bytes", "binary bytes", False, "{:.0f}"),
    ("text_bytes", ".text bytes", False, "{:.0f}"),
]


def read(p: Path) -> str:
    return p.read_text() if p.exists() else ""


def parse_perf(text: str) -> dict:
    """perf stat -x, output; hybrid CPUs (cpu_core/cpu_atom) are summed."""
    out: dict = {}
    for line in text.splitlines():
        if not line or line.startswith("#"):
            continue
        f = line.split(",")
        if len(f) < 3:
            continue
        try:
            value = float(f[0])
        except ValueError:  # <not counted>, <not supported>
            continue
        name = re.sub(r"^cpu_\w+/|/$|:\w+$", "", f[2])
        out[name] = out.get(name, 0.0) + value
    return out


def per_run(run: Path) -> dict | None:
    m = STATS_RE.search(read(run.with_suffix(".stderr")))
    if not m or read(run.with_suffix(".rc")).strip() != "0":
        return None
    packets, nbytes, ns = map(int, m.groups())
    if packets == 0 or ns == 0:
        return None
    r: dict = {
        "packets": packets,
        "bytes": nbytes,
        "ns": ns,
        "mpps": packets / ns * 1e3,
        "gbps": nbytes / ns,
        "ns_per_pkt": ns / packets,
    }
    perf = parse_perf(read(run.with_suffix(".perf.csv")))
    k = packets / 1000
    if perf.get("cycles"):
        r["cycles_per_pkt"] = perf["cycles"] / packets
        if "instructions" in perf:
            r["ipc"] = perf["instructions"] / perf["cycles"]
    for ev, key in [
        ("branch-misses", "branch_miss_per_kpkt"),
        ("cache-misses", "cache_miss_per_kpkt"),
        ("LLC-load-misses", "llc_miss_per_kpkt"),
        ("dTLB-load-misses", "dtlb_miss_per_kpkt"),
    ]:
        if ev in perf:
            r[key] = perf[ev] / k
    rss = re.search(r"maxrss_kb=(\d+)", read(run.with_suffix(".time")))
    if rss:
        r["maxrss_mib"] = int(rss.group(1)) / 1024
    r["perf"] = perf
    return r


def collect(report: Path, name: str) -> dict:
    runs = sorted((report / "raw" / name).glob("run-*.rc"), key=lambda p: int(p.stem[4:]))
    parsed = [per_run(p.with_suffix("")) for p in runs]
    ok = [r for r in parsed if r]
    agg = {}
    for key, *_ in RUN_METRICS:
        vals = [r[key] for r in ok if key in r]
        if vals:
            agg[key] = {"median": statistics.median(vals), "min": min(vals), "max": max(vals)}
    build = json.loads(read(report / f"build-{name}.json") or "{}")
    return {"build": build, "runs": parsed, "total_runs": len(runs), "ok_runs": len(ok), "agg": agg}


def delta(b, c, higher_better: bool, overlap: bool = False) -> str:
    """Verdict only when the change is >=1% and, for repeated runs, the
    baseline and candidate [min, max] ranges do not overlap."""
    if b is None or c is None:
        return ""
    if b == 0:
        return "" if c == 0 else "new"
    d = (c - b) / abs(b) * 100
    if abs(d) < 0.05:
        return "0.0%"
    if abs(d) < 1.0 or overlap:
        return f"{d:+.1f}%"
    good = (d > 0) == higher_better
    return f"{d:+.1f}% {'🟢' if good else '🔴'}"


def main() -> None:
    report = Path(sys.argv[1])
    rev = dict(l.split("=", 1) for l in read(report / "revisions.txt").split() if "=" in l)
    base, cand = collect(report, "base"), collect(report, "cand")

    lines = [
        "## linerate benchmark",
        "",
        f"candidate `{rev.get('cand_sha', '?')[:12]}` vs baseline "
        f"`{rev.get('base_ref', '?')}` (`{rev.get('base_sha', '?')[:12]}`)  ",
        f"successful runs: baseline {base['ok_runs']}/{base['total_runs']}, "
        f"candidate {cand['ok_runs']}/{cand['total_runs']}. "
        "Values are medians, `[min–max]` across runs; hot loop only. "
        "🟢/🔴 only when the change is ≥1% and the ranges don't overlap.",
        "",
        "| metric | baseline | candidate | Δ |",
        "|---|---:|---:|---:|",
    ]

    def cell(agg, key, fmt):
        a = agg.get(key)
        if not a:
            return "n/a", None
        return f"{fmt.format(a['median'])} [{fmt.format(a['min'])}–{fmt.format(a['max'])}]", a["median"]

    for key, label, hib, fmt in RUN_METRICS:
        bs, bv = cell(base["agg"], key, fmt)
        cs, cv = cell(cand["agg"], key, fmt)
        if bv is None and cv is None:
            continue
        ba, ca = base["agg"].get(key), cand["agg"].get(key)
        overlap = bool(ba and ca and ba["min"] <= ca["max"] and ca["min"] <= ba["max"])
        lines.append(f"| {label} | {bs} | {cs} | {delta(bv, cv, hib, overlap)} |")

    for key, label, hib, fmt in BUILD_METRICS:
        bv, cv = base["build"].get(key), cand["build"].get(key)
        bs = fmt.format(bv) if bv is not None else "n/a"
        cs = fmt.format(cv) if cv is not None else "n/a"
        lines.append(f"| {label} | {bs} | {cs} | {delta(bv, cv, hib)} |")

    for name, d in (("baseline", base), ("candidate", cand)):
        st = d["build"].get("status", "missing")
        if st != "ok":
            lines.append(f"\n**{name} build: {st}**")
        elif d["ok_runs"] == 0 and d["total_runs"]:
            lines.append(f"\n**{name}: no run produced `linerate_stats` with exit code 0**")

    print("\n".join(lines))
    (report / "results.json").write_text(
        json.dumps({"revisions": rev, "baseline": base, "candidate": cand}, indent=1)
    )


if __name__ == "__main__":
    main()
