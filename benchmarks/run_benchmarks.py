#!/usr/bin/env python3

import argparse
import json
import math
import os
import statistics
import subprocess
import sys
import tempfile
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
                        help="timeout per subprocess in seconds "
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
    parser.add_argument("--output", type=Path, metavar="FILE",
                        help="write JSON to FILE (default: standard output)")
    args = parser.parse_args()
    if args.include is None:
        args.include = [default_include] if default_include.is_dir() else []
    if args.runs < 1:
        parser.error("--runs must be at least 1")
    if args.warmup < 0:
        parser.error("--warmup must not be negative")
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be a positive finite number")
    for key in ("lamac", "runtime", "app", "vm", "build_dir"):
        setattr(args, key, getattr(args, key).resolve())
    args.include = [path.resolve() for path in args.include]
    return args


class BenchmarkError(Exception):
    def __init__(self, kind, message, **details):
        super().__init__(message)
        self.details = {"kind": kind, "message": message, **details}


def as_text(data):
    return (data or b"").decode("utf-8", errors="replace")


def find_benchmarks(name):
    benchmarks = []
    for directory in sorted(BENCH_DIR.iterdir()):
        if not directory.is_dir() or directory.name.startswith("."):
            continue
        if name is not None and directory.name != name:
            continue
        sources = list(directory.glob("*.lama"))
        if len(sources) > 1:
            raise BenchmarkError("configuration", f"Multiple sources in {directory}")
        if sources:
            benchmarks.append((directory.name, sources[0]))
    if not benchmarks:
        message = f"Unknown benchmark {name!r}" if name else f"No benchmarks in {BENCH_DIR}"
        raise BenchmarkError("configuration", message)
    return benchmarks


def run_command(command, cwd, timeout, input_data=None):
    start = time.perf_counter()
    try:
        result = subprocess.run(command, cwd=cwd, input=input_data,
                                capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired as error:
        raise BenchmarkError("timeout", f"Timed out after {timeout:g} seconds",
                             stdout=as_text(error.stdout), stderr=as_text(error.stderr)) from error
    except OSError as error:
        raise BenchmarkError("launch", str(error)) from error
    elapsed = time.perf_counter() - start
    if result.returncode != 0:
        raise BenchmarkError("exit", f"Process exited with status {result.returncode}",
                             returncode=result.returncode, stdout=as_text(result.stdout),
                             stderr=as_text(result.stderr))
    return result, elapsed


def compile_benchmark(args, source, directory, include_flags):
    command = [args.lamac, "-runtime", args.runtime, *include_flags, "-b", source]
    result, _ = run_command(command, directory, args.timeout)
    bytecode = directory / (source.stem + ".bc")
    if not bytecode.is_file():
        raise BenchmarkError("missing_bytecode", f"Compiler did not produce {bytecode.name}",
                             stdout=as_text(result.stdout), stderr=as_text(result.stderr))
    return bytecode


def run_engine(args, command, directory, input_data):
    samples = []
    stdout_values = {}
    result = {"samples_seconds": samples}
    try:
        for phase, count in (("warmup", args.warmup), ("timed", args.runs)):
            for run in range(1, count + 1):
                process, elapsed = run_command(command, directory, args.timeout, input_data)
                stdout_values[process.stdout] = as_text(process.stdout)
                if phase == "timed":
                    samples.append(elapsed)
    except BenchmarkError as error:
        result["error"] = {**error.details, "phase": phase, "run": run}

    result["stdout_values"] = list(stdout_values.values())
    result["best_seconds"] = min(samples) if samples else None
    result["median_seconds"] = statistics.median(samples) if samples else None
    return result, stdout_values.keys()


def run_benchmark(args, name, source, include_flags):
    result = {
        "name": name,
        "source": str(source.relative_to(REPO_ROOT)),
        "input": None,
        "status": "error",
        "output_match": None,
        "engines": {},
        "median_speedup_vs_vm": None,
    }
    phase = "prepare"
    try:
        input_file = source.with_suffix(".input")
        input_data = input_file.read_bytes() if input_file.exists() else b""
        result["input"] = as_text(input_data)
        out_dir = args.build_dir / name
        out_dir.mkdir(parents=True, exist_ok=True)
        # Compile and run in a fresh directory, even when reusing the build directory.
        with tempfile.TemporaryDirectory(prefix=".run-", dir=out_dir) as work_dir:
            directory = Path(work_dir)
            phase = "compile"
            bytecode = compile_benchmark(args, source, directory, include_flags)
            phase = "run"
            outputs = set()
            for label, executable in (("lllama", args.app), ("lama_vm", args.vm)):
                command = [executable, *include_flags, bytecode]
                engine, stdout_values = run_engine(args, command, directory, input_data)
                result["engines"][label] = engine
                outputs.update(stdout_values)
            phase = "publish"
            bytecode.replace(out_dir / bytecode.name)
    except BenchmarkError as error:
        result["error"] = {**error.details, "phase": phase}
        return result
    except OSError as error:
        result["error"] = {"kind": "io", "message": str(error), "phase": phase}
        return result

    engines = result["engines"]
    if any("error" in engine for engine in engines.values()):
        return result
    result["output_match"] = len(outputs) == 1
    result["status"] = "ok" if result["output_match"] else "mismatch"
    if result["output_match"]:
        result["median_speedup_vs_vm"] = (engines["lama_vm"]["median_seconds"]
                                          / engines["lllama"]["median_seconds"])
    return result


def write_report(report, output):
    document = json.dumps(report, indent=2, allow_nan=False) + "\n"
    if output is None:
        sys.stdout.write(document)
        return
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".benchmark-report-", dir=output.parent) as directory:
        temp = Path(directory) / output.name
        temp.write_text(document, encoding="utf-8")
        temp.replace(output)


def main():
    args = parse_args()
    report = {
        "schema_version": 1,
        "status": "error",
        "config": {
            "runs": args.runs,
            "warmup": args.warmup,
            "timeout_seconds": args.timeout,
            "lamac": str(args.lamac),
            "runtime": str(args.runtime),
            "include": [str(path) for path in args.include],
            "engines": {"lllama": str(args.app), "lama_vm": str(args.vm)},
        },
        "benchmarks": [],
    }
    try:
        for path in (args.lamac, args.runtime, args.app, args.vm):
            if not path.exists():
                raise BenchmarkError("configuration", f"Path not found: {path}")
        include_flags = [flag for path in args.include for flag in ("-I", path)]
        report["benchmarks"] = [run_benchmark(args, name, source, include_flags)
                                for name, source in find_benchmarks(args.benchmark)]
        if all(result["status"] == "ok" for result in report["benchmarks"]):
            report["status"] = "ok"
    except BenchmarkError as error:
        report["error"] = error.details
    except OSError as error:
        report["error"] = {"kind": "io", "message": str(error)}

    try:
        write_report(report, args.output)
    except OSError as error:
        print(f"Cannot write benchmark report: {error}", file=sys.stderr)
        return 1
    return 0 if report["status"] == "ok" else 1


if __name__ == "__main__":
    sys.exit(main())
