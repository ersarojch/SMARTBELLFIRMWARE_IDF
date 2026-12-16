#!/usr/bin/env python3
"""Render the machine-readable SmartBell test results as Markdown."""

import argparse
import json
from pathlib import Path


def cell(value):
    return str(value).replace("|", r"\|").replace("\n", " ")


def render(results):
    lines = ["# SmartBell automated test results", "", f"Run started at {results['timestamp_utc']}.", ""]
    totals = results["totals"]
    lines.extend([f"**{totals['pass']} passed, {totals['fail']} failed, {totals['skipped']} skipped.**",
                  "", "The native test cases use host simulation and fault injection.", "",
                  "| Suite | Test | Result | Detail |", "| --- | --- | --- | --- |"])
    for case in results["cases"]:
        lines.append("| " + " | ".join(cell(case.get(key, "")) for key in ("suite", "name", "status", "detail")) + " |")
    lines.extend(["", "## Measured host runs", "", "| Run | Elapsed seconds | Metrics |", "| --- | --- | --- |"])
    for run in results["runs"]:
        if run["metrics"]:
            values = ", ".join(f"{key}={value}" for record in run["metrics"] for key, value in record.items())
            lines.append(f"| {cell(run['name'])} | {run['seconds']:.4f} | {cell(values)} |")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", type=Path, help="host JSON from run_all_tests.py")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(render(json.loads(args.results.read_text())), encoding="utf-8")
    print(args.output)


if __name__ == "__main__":
    main()
