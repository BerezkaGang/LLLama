#!/usr/bin/env python3

import argparse
import os
import statistics
import subprocess
import sys
import time
from pathlib import Path

BENCH_DIR = Path(__file__).resolve().parent
REPO_ROOT = BENCH_DIR.parent


def default_lama_src():
    env = os.environ.get("LAMA_SRC_DIR")
    if env:
        return Path(env).resolve()
    return (REPO_ROOT.parent / "Lama").resolve()


def parse_args():
    lama_src = default_lama_src()
    default_include = lama_src / "stdlib/x64"

    parser = argparse.ArgumentParser(
        description="Compare LLLama with the reference Lama VM on the "
                    "benchmarks in this directory.")
    parser.add_argument("--benchmark", metavar="NAME",
                        help="run only this benchmark (directory name)")
    parser.add_argument("--runs", type=int, default=3,
                        help="timed runs per engine (default: 3)")
    parser.add_argument("--warmup", type=int, default=1,
                        help="warm-up runs per engine (default: 1)")
    parser.add_argument("--timeout", type=float, default=600.0,
                        help="timeout of a single run in seconds "
                             "(default: 600)")
    parser.add_argument("--lamac", type=Path,
                        default=lama_src / "_build/default/src/Driver.exe",
                        help="Lama compiler (default: %(default)s)")
    parser.add_argument("--runtime", type=Path, default=lama_src / "runtime",
                        help="Lama runtime directory (default: %(default)s)")
    parser.add_argument("--include", type=Path, action="append", default=None,
                        help="additional lamac/runtime -I directory "
                             "(default: <Lama>/stdlib/x64)")
    parser.add_argument("--app", type=Path,
                        default=REPO_ROOT / "build/app/lllamaApp",
                        help="LLLama executable (default: %(default)s)")
    parser.add_argument("--vm", type=Path,
                        default=lama_src / "virtual_machine/lama.exe",
                        help="reference VM (default: %(default)s)")
    parser.add_argument("--build-dir", type=Path,
                        default=REPO_ROOT / "build/benchmarks",
                        help="where to put compiled bytecode "
                             "(default: %(default)s)")
    args = parser.parse_args()
    if args.include is None:
        args.include = [default_include] if default_include.is_dir() else []
    if args.runs < 1:
        parser.error("--runs must be at least 1")
    if args.warmup < 0:
        parser.error("--warmup must not be negative")
    return args


def require(path, what):
    if not path.exists():
        sys.exit("error: %s not found at %s" % (what, path))


def find_benchmarks(name):
    if name:
        path = BENCH_DIR / name
        if not path.is_dir():
            sys.exit("error: no benchmark named '%s' in %s"
                     % (name, BENCH_DIR))
        dirs = [path]
    else:
        dirs = sorted(p for p in BENCH_DIR.iterdir()
                      if p.is_dir() and not p.name.startswith("."))

    benchmarks = []
    for directory in dirs:
        sources = sorted(directory.glob("*.lama"))
        if not sources:
            continue
        if len(sources) > 1:
            sys.exit("error: %s contains more than one .lama file" % directory)
        benchmarks.append((directory.name, sources[0]))

    if not benchmarks:
        sys.exit("error: no benchmarks found in %s" % BENCH_DIR)
    return benchmarks


def compile_benchmark(args, src, out_dir):
    out_dir.mkdir(parents=True, exist_ok=True)
    cmd = [str(args.lamac), "-runtime", str(args.runtime)]
    for include in args.include:
        cmd += ["-I", str(include)]
    cmd += ["-b", str(src.resolve())]

    result = subprocess.run(cmd, cwd=str(out_dir), capture_output=True,
                            text=True)
    if result.returncode != 0:
        sys.exit("error: failed to compile %s:\n%s%s"
                 % (src, result.stdout, result.stderr))

    bc = out_dir / (src.stem + ".bc")
    if not bc.exists():
        sys.exit("error: %s did not produce %s" % (args.lamac, bc))
    return bc


def run_engine(args, engine, bc, stdin_data, cwd):
    cmd = [str(engine)]
    for include in args.include:
        cmd += ["-I", str(include)]
    cmd.append(str(bc))

    start = time.perf_counter()
    try:
        result = subprocess.run(cmd, cwd=str(cwd), input=stdin_data,
                                capture_output=True, text=True,
                                timeout=args.timeout)
    except subprocess.TimeoutExpired:
        sys.exit("error: %s timed out after %.0f s on %s"
                 % (engine, args.timeout, bc))
    elapsed = time.perf_counter() - start

    if result.returncode != 0:
        sys.exit("error: %s failed on %s (exit %d):\n%s%s"
                 % (engine, bc, result.returncode,
                    result.stdout, result.stderr))
    return result.stdout, elapsed


def run_benchmark(args, name, src):
    out_dir = args.build_dir / name
    bc = compile_benchmark(args, src, out_dir)

    input_file = src.with_suffix(".input")
    stdin_data = input_file.read_text() if input_file.exists() else ""

    engines = [("lllamaApp", args.app), ("lama.exe", args.vm)]
    results = {}
    for label, engine in engines:
        for _ in range(args.warmup):
            run_engine(args, engine, bc, stdin_data, out_dir)
        output = None
        times = []
        for _ in range(args.runs):
            output, elapsed = run_engine(args, engine, bc, stdin_data, out_dir)
            times.append(elapsed)
        results[label] = (output, times)

    outputs = [output for output, _ in results.values()]
    match = all(output == outputs[0] for output in outputs)

    print("== %s" % name)
    if input_file.exists():
        print("   input:   %s" % stdin_data.strip().replace("\n", " "))
    print("   output:  %s" % results["lllamaApp"][0].strip())
    for label, _ in engines:
        times = results[label][1]
        print("   %-9s best %.3f s, median %.3f s (%d runs)"
              % (label + ":", min(times), statistics.median(times),
                 len(times)))

    app_best = min(results["lllamaApp"][1])
    vm_best = min(results["lama.exe"][1])
    ratio = app_best / vm_best
    if ratio >= 1.0:
        print("   lllamaApp is %.2fx slower than lama.exe" % ratio)
    else:
        print("   lllamaApp is %.2fx faster than lama.exe" % (1.0 / ratio))

    if not match:
        print("   MISMATCH between engine outputs!")
        print("     lllamaApp: %r" % results["lllamaApp"][0])
        print("     lama.exe:  %r" % results["lama.exe"][0])
    print()
    return match


def main():
    args = parse_args()
    require(args.lamac, "Lama compiler")
    require(args.runtime, "Lama runtime directory")
    require(args.app, "LLLama executable (build the project first)")
    require(args.vm, "reference Lama VM (build it in <Lama>/virtual_machine)")

    benchmarks = find_benchmarks(args.benchmark)

    print("LLLama benchmarks")
    print("  lllamaApp: %s" % args.app)
    print("  lama.exe:  %s" % args.vm)
    print("  lamac:     %s" % args.lamac)
    print()

    ok = True
    for name, src in benchmarks:
        ok = run_benchmark(args, name, src) and ok
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
