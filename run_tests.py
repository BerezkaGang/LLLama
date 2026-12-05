#!/usr/bin/env python3
import argparse
import os
import re
import shutil
import subprocess
import sys
from collections import namedtuple
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

DEFAULT_TIMEOUT = float(os.environ.get("TEST_TIMEOUT", "5"))

KNOWN_UNSUPPORTED = {
    "test054": "lamac -b: indirect assignment is not supported",
    "test110": "lamac -b: indirect assignment is not supported",
    "test111": "expected interpreter error (stringcat)",
    "test803": "expected interpreter error (closure as int); excluded by lama VM tests",
}

IMPORT_RE = re.compile(r"^\s*import\s+([A-Za-z_][A-Za-z0-9_]*)\s*;", re.M)
BATCH_RE = re.compile(r"-i\s+([A-Za-z0-9]+)\.lama\b")

TestOutcome = namedtuple("TestOutcome", "status stdout stderr returncode")


def numbers(x):
    return [t for t in x.split() if t.lstrip("-").isdigit()]


def run_test(executable, bc_file, extra_args=(), compare="numbers",
             expect_exit=None, expect_err=None, timeout=None,
             strip_header=True, input_file=None, true_file=None):
    if timeout is None:
        timeout = DEFAULT_TIMEOUT
    input_file = input_file or bc_file.with_suffix(".input")
    inp = input_file.read_text() if input_file.exists() else ""
    try:
        res = subprocess.run([executable, *extra_args, str(bc_file)],
                             input=inp, capture_output=True, encoding='utf-8',
                             timeout=timeout)
    except subprocess.TimeoutExpired:
        return TestOutcome('TO', "", "", None)

    output = res.stdout
    marker = 'Run main\n'
    i = output.find(marker)
    if i >= 0:
        output = output[i + len(marker):]

    exit_ok = ((res.returncode == expect_exit) if expect_exit is not None 
               else (res.returncode == 0))
    if not exit_ok:
        return TestOutcome('RE', output, res.stderr, res.returncode)

    t_file = true_file or bc_file.with_suffix(".t")
    t = t_file.read_text() if t_file.exists() else ""
    if strip_header:
        t = t[t.find('\n'):]
    ok = (output.strip() == t.strip() if compare == "exact"
          else numbers(output) == numbers(t))
    if expect_err is not None and expect_err not in res.stderr:
        ok = False
    return TestOutcome('OK' if ok else 'WA', output, res.stderr,
                       res.returncode)


def compile_sources(args, srcs, out_dir, modes=("-b",), extra_includes=()):
    out_dir.mkdir(parents=True, exist_ok=True)
    include_flags = [a for inc in list(extra_includes) + list(args.include)
                     for a in ("-I", str(Path(inc).resolve()))]
    for src in srcs:
        for mode in modes:
            cmd = ([str(args.lamac), "-runtime", str(args.runtime)]
                   + include_flags + [mode, str(src.resolve())])
            res = subprocess.run(cmd, cwd=str(out_dir), capture_output=True,
                                 text=True)
            if res.returncode != 0:
                sys.stderr.write(f"{src.name} ({mode}): {res.stdout}{res.stderr}")
                return False
    return True


def fresh_out(args):
    if args.out.exists():
        for stale in list(args.out.rglob("*.bc")) + list(args.out.rglob("*.t")):
            stale.unlink()
    args.out.mkdir(parents=True, exist_ok=True)


def find_sources(args):
    sources = sorted(args.tests.rglob("*.lama"))
    if args.limit > 0:
        sources = sources[:args.limit]
    if not sources:
        print(f"error: no .lama files under {args.tests}", file=sys.stderr)
        sys.exit(1)
    return sources


def run_cases(fn, items, workers):
    results = []
    if workers > 1:
        with ThreadPoolExecutor(max_workers=workers) as pool:
            futures = {pool.submit(fn, it): it for it in items}
            for fut in as_completed(futures):
                results.append(fut.result())
                print(results[-1][0], results[-1][1], flush=True)
    else:
        for it in items:
            results.append(fn(it))
            print(results[-1][0], results[-1][1], flush=True)
    return results


def summarize(label, results, extra=()):
    stats = {s: 0 for s in ("OK", "WA", "RE", "TO", "BF")}
    for _, status in results:
        stats[status] += 1
    parts = [f"{label}: {stats['OK']}/{len(results)} OK"]
    for s in ("WA", "RE", "TO", "BF"):
        if stats[s]:
            parts.append(f"{s}: {stats[s]}")
    parts.extend(extra)
    print("\n" + "  ".join(parts))
    for name, status in results:
        if status != "OK":
            print(f"  {name}: {status}")
    return 0 if stats["OK"] == len(results) else 1


def parse_batch_t(path):
    sections, cur_name, cur = {}, None, []
    for line in path.read_text().splitlines():
        stripped = line.lstrip()
        if stripped.startswith("$"):
            if cur_name is not None:
                if cur_name in sections:
                    print(f"warning: duplicate section {cur_name} in {path.name}",
                          file=sys.stderr)
                sections[cur_name] = cur
            m = BATCH_RE.search(line)
            cur_name = m.group(1) if m else None
            cur = []
        elif stripped.startswith(">") and cur_name is not None:
            cur.append(line[line.index(">") + 1:])
    if cur_name is not None:
        if cur_name in sections:
            print(f"warning: duplicate section {cur_name} in {path.name}",
                  file=sys.stderr)
        sections[cur_name] = cur
    return sections


def regression_case(args, src):
    out_dir = args.out / src.relative_to(args.tests).parent
    stem = src.stem
    if not compile_sources(args, [src], out_dir):
        return stem, "BF"
    bc = out_dir / (stem + ".bc")
    if not bc.exists():
        return stem, "BF"
    for suffix in (".input", ".t"):
        side = src.with_suffix(suffix)
        if side.exists():
            shutil.copy2(side, out_dir / side.name)
        else:
            print(f"warning: {side.name} is missing for {stem}",
                  file=sys.stderr)
    outcome = run_test(str(args.app), bc)
    return stem, outcome.status


def long_case(args, src, expected):
    out_dir = args.out / src.relative_to(args.tests).parent
    stem = src.stem
    if not args.expand_only and not compile_sources(args, [src], out_dir):
        return stem, "BF", False
    bc = out_dir / (stem + ".bc")
    side = src.with_suffix(".input")
    if not bc.exists() or not side.exists():
        return stem, "BF", False
    shutil.copy2(side, out_dir / side.name)

    t_file = out_dir / (stem + ".t")
    section = expected.get((src.parent, stem))
    ref_derived = section is None
    if section is None:
        if t_file.exists():
            pass
        else:
            cmd = ([str(args.lamac), "-runtime", str(args.runtime)]
                   + [a for p in args.include for a in ("-I", str(p))]
                   + ["-i", str(src.resolve())])
            ref = subprocess.run(cmd, capture_output=True, text=True,
                                 input=side.read_text())
            if ref.returncode != 0:
                print(f"warning: reference failed on {stem}: "
                      f"{ref.stderr.strip()}", file=sys.stderr)
                return stem, "BF", False
            section = ref.stdout.splitlines()
            t_file.write_text(f"; expected for {stem}\n"
                              + "\n".join(section) + "\n")
    else:
        t_file.write_text(f"; expected for {stem}\n"
                          + "\n".join(section) + "\n")
    outcome = run_test(str(args.app), bc)
    return stem, outcome.status, ref_derived


def run_regression(args):
    sources = find_sources(args)
    skipped = [s.stem for s in sources if s.stem in KNOWN_UNSUPPORTED]
    for stem in skipped:
        print(f"skipping {stem}: {KNOWN_UNSUPPORTED[stem]}", flush=True)
    to_run = [s for s in sources if s.stem not in KNOWN_UNSUPPORTED]
    fresh_out(args)
    results = run_cases(lambda s: regression_case(args, s), to_run,
                        args.workers)
    return summarize("regression", results, extra=[f"skipped: {len(skipped)}"])


def run_long(args):
    sources = find_sources(args)
    if not args.expand_only:
        fresh_out(args)
    cache = {}
    for src in sources:
        bname = f"generated{int(src.stem[len('generated'):]) // 10:04d}x.t"
        key = (src.parent, bname)
        if key not in cache:
            path = src.parent / bname
            cache[key] = parse_batch_t(path) if path.exists() else {}
    expected = {}
    for (parent, _), sections in cache.items():
        expected.update({(parent, stem): lines
                        for stem, lines in sections.items()})

    results = run_cases(lambda s: long_case(args, s, expected), sources,
                        args.workers)
    ref_count = sum(1 for _, _, ref in results if ref)
    return summarize("long", [(n, s) for n, s, _ in results],
                     extra=[f"reference-derived: {ref_count}"])


def topo_order(sources):
    by_name = {src.stem: src for src in sources}
    deps = {s: [d for d in IMPORT_RE.findall(p.read_text()) if d in by_name]
            for s, p in by_name.items()}
    order, done, visiting = [], set(), set()

    def visit(name):
        if name in done:
            return True
        if name in visiting:
            return False
        visiting.add(name)
        for dep in deps[name]:
            if not visit(dep):
                return False
        visiting.remove(name)
        done.add(name)
        order.append(by_name[name])
        return True

    return order if all(visit(n) for n in sorted(by_name)) else None


def compile_test(args, test_dir, out_dir):
    sources = sorted(test_dir.glob("*.lama"))
    if not sources:
        print(f"{test_dir.name}: no .lama sources", file=sys.stderr)
        return False
    order = topo_order(sources)
    if order is None:
        print(f"{test_dir.name}: circular imports", file=sys.stderr)
        return False
    if out_dir.exists():
        shutil.rmtree(out_dir)
    if not compile_sources(args, order, out_dir, modes=("-c", "-b"),
                           extra_includes=[out_dir]):
        return False
    if not (out_dir / "main.bc").exists():
        print(f"{test_dir.name}: lamac produced no main.bc", file=sys.stderr)
        return False
    return True


def read_optional(path, default=""):
    return path.read_text() if path.exists() else default


def module_case(args, test_dir):
    out_dir = (args.out / test_dir.name).resolve()
    if not compile_test(args, test_dir, out_dir):
        return test_dir.name, "BF"

    delete_file = test_dir / "main.delete"
    if delete_file.exists():
        for name in delete_file.read_text().split():
            bc = out_dir / f"{name}.bc"
            if bc.exists():
                bc.unlink()

    expect_exit = int(read_optional(test_dir / "main.exit", "0").strip() or 0)
    expect_err = read_optional(test_dir / "main.err").strip() or None
    outcome = run_test(str(args.app), out_dir / "main.bc",
                       extra_args=[a for inc in args.include
                                  for a in ("-I", str(inc))],
                       compare="exact", expect_exit=expect_exit,
                       expect_err=expect_err, timeout=args.timeout,
                       strip_header=False,
                       input_file=test_dir / "main.input",
                       true_file=test_dir / "main.t")
    if outcome.status not in ("OK", "TO"):
        expected_out = read_optional(test_dir / "main.t").strip()
        if outcome.stdout.strip() != expected_out:
            print("  stdout:\n--- expected ---\n" + expected_out + "\n"
                  + "--- actual ---\n" + outcome.stdout.strip())
        if outcome.returncode != expect_exit:
            print(f"  exit code: expected {expect_exit}, "
                  f"got {outcome.returncode}")
        if expect_err and expect_err not in outcome.stderr:
            print(f"  stderr does not contain {expect_err!r}:\n"
                  f"{outcome.stderr.strip()}")
    return test_dir.name, outcome.status


def run_modules(args):
    tests = sorted(p for p in args.tests.iterdir()
                   if p.is_dir() and (p / "main.lama").exists())
    if not tests:
        print(f"error: no module tests under {args.tests}", file=sys.stderr)
        return 1
    args.out.mkdir(parents=True, exist_ok=True)
    results = run_cases(lambda t: module_case(args, t), tests, args.workers)
    return summarize("modules", results)


def parse_args():
    p = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("mode", choices=["regression", "long", "modules"])
    p.add_argument("--tests", required=True, type=Path,
                   help="directory with the test sources")
    p.add_argument("--lamac", required=True, type=Path,
                   help="Lama compiler (Driver.exe or lamac)")
    p.add_argument("--runtime", required=True, type=Path,
                   help="Lama runtime directory (lamac -runtime)")
    p.add_argument("--include", action="append", default=[], type=Path,
                   help="extra lamac/app -I directory (may be repeated)")
    p.add_argument("--out", required=True, type=Path,
                   help="directory for generated .bc/.t files")
    p.add_argument("--app", required=True, type=Path,
                   help="LLLama executable used to run the tests")
    p.add_argument("--workers", type=int, default=1,
                   help="concurrent test subprocesses (build + run)")
    p.add_argument("--limit", type=int, default=0,
                   help="run only the first N tests (0 = all)")
    p.add_argument("--expand-only", action="store_true",
                   help="(long) skip compilation; rewrite the per-test "
                        ".t files and rerun (the .bc files must already "
                        "exist in --out)")
    p.add_argument("--timeout", type=float, default=10.0,
                   help="(modules) per-test timeout in seconds")
    return p.parse_args()


def main():
    args = parse_args()
    for path, what in ((args.lamac, "lamac"), (args.app, "LLLama executable")):
        if not path.exists():
            print(f"error: {what} not found: {path}", file=sys.stderr)
            return 1
    return {"regression": run_regression, "long": run_long,
            "modules": run_modules}[args.mode](args)


if __name__ == "__main__":
    sys.exit(main())
