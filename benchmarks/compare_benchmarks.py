#!/usr/bin/env python3

import argparse
import base64
import html
import io
import json
import math
import os
import statistics
import sys
import tempfile
from pathlib import Path
from string import Template


TEMPLATE = Path(__file__).with_name("comparison.html")
DEFAULT_OUTPUT = TEMPLATE.resolve().parents[1] / "build" / "benchmark-comparison.html"


def median_ms(engine):
    samples = engine.get("samples_seconds", [])
    if any(not isinstance(value, (int, float)) or not math.isfinite(value) or value <= 0
           for value in samples):
        raise ValueError("Timing samples must be positive finite numbers")
    return statistics.median(samples) * 1000 if samples else None


def benchmark_times(benchmark):
    engines = benchmark.get("engines", {})
    lllama = median_ms(engines.get("lllama", {}))
    vm = median_ms(engines.get("lama_vm", {}))
    status = benchmark.get("status")
    return {
        "name": benchmark["name"],
        "status": status,
        "lllama": lllama,
        "vm": vm,
        "speedup": vm / lllama if status == "ok" and vm is not None and lllama is not None else None,
    }


def time_label(value):
    return "—" if value is None else f"{value:,.3f}".rstrip("0").rstrip(".")


def speedup_label(value):
    return "—" if value is None else f"{value:,.2f}×"


def plot_images(rows):
    from matplotlib import rc_context, style
    from matplotlib.backends.backend_agg import FigureCanvasAgg
    from matplotlib.figure import Figure
    from matplotlib.ticker import StrMethodFormatter

    figure = Figure(figsize=(max(8, 1.10 * len(rows)), 5.4), dpi=300, layout="constrained")
    canvas = FigureCanvasAgg(figure)
    ax = figure.subplots()
    positions = range(len(rows))
    speedups = [row["speedup"] for row in rows]
    baseline = [1.0 if row["vm"] is not None else None for row in rows]
    palette = style.library["seaborn-v0_8-colorblind"]["axes.prop_cycle"].by_key()["color"]
    bar_width = 0.44
    for values, label, color, edge_offset in ((speedups, "lllamaApp", palette[0], -bar_width),
                                              (baseline, "Lama VM baseline", palette[2], 0)):
        bars = ax.bar([i + edge_offset for i in positions],
                      [value if value is not None else math.nan for value in values],
                      width=bar_width, align="edge", color=color, label=label)
        ax.bar_label(bars, labels=[speedup_label(value) if value is not None else ""
                                  for value in values], padding=4, fontsize=9,
                     color="#34435a")

    ax.set_xticks(positions, [row["name"] for row in rows], rotation=30,
                  ha="right", rotation_mode="anchor")
    ax.set_ylabel("Speedup vs. Lama VM", labelpad=10)
    ax.yaxis.set_major_formatter(StrMethodFormatter("{x:g}×"))
    ax.axhline(1.0, color="#34435a", linestyle="--", linewidth=1.2,
               label="1.00× reference", zorder=3)
    ax.set_ylim(bottom=0, top=ax.get_ylim()[1] * 1.12)
    ax.set_axisbelow(True)
    ax.grid(axis="y", color="#e2e8f1")
    ax.tick_params(axis="both", length=0, pad=6, labelcolor="#34435a")
    for spine in ax.spines.values():
        spine.set_visible(False)
    ax.legend(loc="lower center", bbox_to_anchor=(0.5, 1.02), ncol=3, frameon=False)

    png = io.BytesIO()
    canvas.print_png(png)
    svg = io.BytesIO()
    with rc_context({"svg.fonttype": "none"}):
        figure.savefig(svg, format="svg")
    return {".png": png.getvalue(), ".svg": svg.getvalue()}


def timing_row(benchmark):
    name = html.escape(benchmark["name"])
    note = {"error": " (run failed)", "mismatch": " (outputs differed)"}.get(benchmark["status"], "")
    return (f'<tr><th scope="row">{name}{note}</th>'
            f'<td>{time_label(benchmark["lllama"])}</td>'
            f'<td>{time_label(benchmark["vm"])}</td>'
            f'<td>{speedup_label(benchmark["speedup"])}</td></tr>')


def render_report(report):
    rows = [benchmark_times(benchmark) for benchmark in report["benchmarks"]]
    images = {}
    chart = ""
    timings = ""
    if rows:
        timings = "\n".join(timing_row(row) for row in rows)
    if any(row["vm"] is not None for row in rows):
        images = plot_images(rows)
        encoded = base64.b64encode(images[".png"]).decode("ascii")
        chart = (f'<img src="data:image/png;base64,{encoded}" '
                 f'style="min-width: {max(500, 70 * len(rows))}px" '
                 'alt="Speedup per benchmark with the Lama VM normalized to 1.00 times '
                 'and a horizontal reference line at 1.00 times.">')
    if not rows:
        notice = '<p class="notice">The report has no benchmark results.</p>'
    elif report.get("status") != "ok":
        notice = '<p class="notice">Some runs failed or produced different outputs. See the JSON report for diagnostics.</p>'
    else:
        notice = ""
    document = Template(TEMPLATE.read_text(encoding="utf-8")).substitute(
        notice=notice, chart=chart, timings=timings)
    return document, images


def main():
    parser = argparse.ArgumentParser(description="Plot lllamaApp speedups against the reference Lama VM.")
    parser.add_argument("report", type=Path, help="benchmark runner JSON report")
    parser.add_argument("-o", "--output", type=Path, default=DEFAULT_OUTPUT,
                        help="HTML report path with PNG and SVG exports alongside it "
                             "(default: build/benchmark-comparison.html in LLLama)")
    args = parser.parse_args()
    if args.output.suffix.lower() in {".png", ".svg"}:
        parser.error("--output must name the HTML report")

    try:
        report = json.loads(args.report.read_text(encoding="utf-8"))
        if report.get("schema_version") != 1 or not isinstance(report.get("benchmarks"), list):
            raise ValueError(f"{args.report} is not a version 1 benchmark report")
        args.output.parent.mkdir(parents=True, exist_ok=True)
        os.environ.setdefault("MPLCONFIGDIR", str(args.output.resolve().parent / "matplotlib-cache"))
        document, images = render_report(report)
        with tempfile.TemporaryDirectory(prefix=".benchmark-comparison-", dir=args.output.parent) as directory:
            temporary = Path(directory) / args.output.name
            temporary.write_text(document, encoding="utf-8")
            for suffix, image in images.items():
                temporary.with_suffix(suffix).write_bytes(image)
            for suffix in images:
                temporary.with_suffix(suffix).replace(args.output.with_suffix(suffix))
            temporary.replace(args.output)
    except ImportError as error:
        parser.exit(1, f"Cannot load Matplotlib with {sys.executable}: {error}\n"
                       "Install matplotlib in the Python environment used for the report.\n")
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as error:
        parser.exit(1, f"Cannot generate comparison report: {error}\n")


if __name__ == "__main__":
    main()
