#!/usr/bin/env python3
"""Compare benchmark timings against a stored baseline, flag regressions.

Usage:
    check_perf.py <baseline.json> <current.jsonl-or-json>
                  [--threshold 0.20] [--allow-new] [--strict]

Inputs (stdlib only):

* Baseline: JSON object ``{"results": [{"op", "backend", "us_per_op", ...}]}``
  (the schema written to ``benchmarks/baseline.json``; extra fields such as
  the meta/environment block are ignored).
* Current: ``fc_bench_simd --json`` output -- JSON Lines with a
  ``{"type":"meta", ...}`` first line followed by one result object per
  op/backend (see docs/BENCHMARKING.md section 4). ``fc_bench --json``
  output uses the same result-object fields (``op``, ``backend``,
  ``iterations``, ``us_per_op``, ``checksum``, ``fnv``, ``note``), so it is
  accepted too; note its ``backend`` is the *effective* backend (e.g.
  ``avx2``) whereas ``fc_bench_simd`` prints the forced label
  (``scalar``/``auto``). Mixing the two programs therefore mostly yields
  missing/new rows (warnings) rather than comparisons -- compare like
  with like, as the perf workflow does.

As a convenience both files may also be a bare JSON array of result
objects, or a ``{"results": [...]}`` object, regardless of role.

Comparison, per matching ``(op, backend)`` pair (backend compared
case-insensitively):

* regression: ``current > baseline * (1 + threshold)`` -> failure.
* improvement beyond the same threshold: reported, info only.
* baseline key absent from current: warning (failure only with
  ``--strict``).
* current key absent from baseline (new op/backend): info only; pass
  ``--allow-new`` to acknowledge these explicitly (see ``--help``).

Duplicate ``(op, backend)`` rows within one file are combined by median
``us_per_op``. Exit codes: 0 = no regression, 1 = regression (or missing
rows under ``--strict``), 2 = usage/input error.
"""

import argparse
import json
import statistics
import sys


def load_results(path, role):
    """Return {(op, backend_lower): [us_per_op, ...]} from a bench file."""
    try:
        with open(path, encoding="utf-8") as fh:
            text = fh.read()
    except OSError as exc:
        raise ValueError(f"cannot read {role} file {path!r}: {exc}") from exc

    rows = []
    stripped = text.strip()
    if not stripped:
        raise ValueError(f"{role} file {path!r} is empty")
    # Whole-file JSON first (baseline.json / a JSON snapshot); fall back to
    # JSON Lines (bench --json output). A JSONL file is not valid whole-file
    # JSON beyond its first line, so this order is unambiguous in practice.
    try:
        doc = json.loads(stripped)
    except json.JSONDecodeError:
        doc = None
    if doc is not None:
        if isinstance(doc, dict) and doc.get("type") == "meta":
            rows = []
        elif isinstance(doc, dict) and isinstance(doc.get("results"), list):
            rows = doc["results"]
        elif isinstance(doc, list):
            rows = doc
        elif isinstance(doc, dict):
            rows = [doc]
        else:
            raise ValueError(f"{role} file {path!r}: unexpected JSON shape")
    else:
        for lineno, line in enumerate(stripped.splitlines(), 1):
            line = line.strip()
            if not line:
                continue
            try:
                obj = json.loads(line)
            except json.JSONDecodeError as exc:
                raise ValueError(
                    f"{role} file {path!r} line {lineno}: invalid JSON: {exc}"
                ) from exc
            if isinstance(obj, dict) and obj.get("type") == "meta":
                continue
            if isinstance(obj, dict) and isinstance(obj.get("results"), list):
                rows.extend(obj["results"])
            else:
                rows.append(obj)

    grouped = {}
    skipped = 0
    for row in rows:
        if not isinstance(row, dict):
            skipped += 1
            continue
        op = row.get("op")
        backend = row.get("backend")
        us = row.get("us_per_op")
        if (
            not isinstance(op, str)
            or not op
            or not isinstance(backend, str)
            or not backend
            or not isinstance(us, (int, float))
            or isinstance(us, bool)
        ):
            skipped += 1
            continue
        key = (op, backend.strip().lower())
        grouped.setdefault(key, []).append(float(us))
    if skipped:
        print(
            f"warning: skipped {skipped} row(s) in {role} file lacking "
            "op/backend/us_per_op",
            file=sys.stderr,
        )
    if not grouped:
        raise ValueError(f"{role} file {path!r}: no usable result rows found")
    return grouped


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Fail if benchmark medians regress beyond a threshold "
        "versus a stored baseline."
    )
    parser.add_argument("baseline", help="baseline JSON ({results: [...]})")
    parser.add_argument(
        "current", help="current bench output (JSONL --json or JSON)"
    )
    parser.add_argument(
        "--threshold",
        type=float,
        default=0.20,
        help="allowed relative regression fraction (default: 0.20)",
    )
    parser.add_argument(
        "--allow-new",
        action="store_true",
        help="acknowledge ops/backends present only in current "
        "(they are info-only either way; this flag documents intent in CI)",
    )
    parser.add_argument(
        "--strict",
        action="store_true",
        help="also fail when a baseline (op, backend) is missing "
        "from current (default: warning only)",
    )
    args = parser.parse_args(argv)

    if args.threshold < 0:
        parser.error("--threshold must be >= 0")

    try:
        baseline = load_results(args.baseline, "baseline")
        current = load_results(args.current, "current")
    except ValueError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    base_med = {k: statistics.median(v) for k, v in baseline.items()}
    cur_med = {k: statistics.median(v) for k, v in current.items()}

    regressions = []
    missing = []
    new_keys = []

    header = f"{'op':<28} {'backend':<10} {'baseline':>12} {'current':>12} {'delta%':>9}  status"
    print(header)
    print("-" * len(header))

    for key in sorted(set(base_med) | set(cur_med)):
        op, backend = key
        if key not in cur_med:
            missing.append(key)
            print(
                f"{op:<28} {backend:<10} {base_med[key]:>12.3f} {'-':>12} "
                f"{'-':>9}  MISSING"
            )
            continue
        if key not in base_med:
            new_keys.append(key)
            print(
                f"{op:<28} {backend:<10} {'-':>12} {cur_med[key]:>12.3f} "
                f"{'-':>9}  NEW"
            )
            continue
        base = base_med[key]
        cur = cur_med[key]
        if base > 0:
            delta_pct = (cur - base) / base * 100.0
            delta_str = f"{delta_pct:+.1f}"
        elif cur == 0:
            delta_pct = 0.0
            delta_str = "+0.0"
        else:
            delta_pct = float("inf")
            delta_str = "+inf"
        if cur > base * (1.0 + args.threshold):
            status = "REGRESSION"
            regressions.append(key)
        elif base > 0 and cur < base * (1.0 - args.threshold):
            status = "improved"
        else:
            status = "ok"
        print(
            f"{op:<28} {backend:<10} {base:>12.3f} {cur:>12.3f} "
            f"{delta_str:>9}  {status}"
        )

    print("-" * len(header))
    if new_keys:
        suffix = " (allowed)" if args.allow_new else ""
        print(
            f"info: {len(new_keys)} new op/backend(s) not in baseline{suffix}"
        )
    if missing:
        level = "error" if args.strict else "warning"
        print(
            f"{level}: {len(missing)} baseline op/backend(s) missing "
            "from current: " + ", ".join(f"{op}/{b}" for op, b in missing)
        )
    if regressions:
        print(
            f"FAIL: {len(regressions)} regression(s) beyond "
            f"{args.threshold:.0%} threshold: "
            + ", ".join(f"{op}/{b}" for op, b in regressions)
        )
        return 1
    if missing and args.strict:
        print("FAIL: baseline rows missing from current (--strict)")
        return 1
    print(
        f"OK: no regression beyond {args.threshold:.0%} "
        f"({len(base_med)} baseline, {len(cur_med)} current entries)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
