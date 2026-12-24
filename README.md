# LLLama

A JIT for Lama bytecode on top of LLVM ORC.

## Building

```
cmake -S . -B build -DLAMA_SRC_DIR=<PATH_TO_LAMA_SRC>
cmake --build build
```

## Configuration variables

All variables are passed to CMake with `-D<NAME>=<VALUE>`.

| Variable | Description |
| --- | --- |
| `LAMA_SRC_DIR` | Path to the Lama source tree. Required. |
| `TEST_WORKERS` | Number of concurrent test subprocesses. Defaults to `8`. |
| `LAMA_VM_EXE` | Optional path to an existing reference VM. CMake builds the VM from `LAMA_SRC_DIR` by default. |
| `BENCHMARK_RUNS` | Timed runs per engine for both benchmark targets. Defaults to `3`. |


## Running

```
build/app/lllamaApp [-v]... [-I <dir>]... <unit name | bytecode.bc>
```

## Tests

```
cmake --build build --target module_tests   # module loading/linking tests
cmake --build build --target regression     # upstream Lama regression suite
```

## Benchmarks

```
cmake -S . -B build -DLAMA_SRC_DIR=<PATH_TO_LAMA_SRC>
cmake --build build --target benchmarks
```

The CMake target writes `build/benchmark-results.json`. The standalone runner emits one JSON document on stdout by default. Use `--output` to save it directly. The report includes every timed sample in seconds, best and median times, distinct program outputs, and any failures. Warm-up runs are excluded from timings. The runner exits nonzero if any benchmark fails or produces inconsistent output.

To run the benchmarks and compare `lllamaApp` against the reference Lama VM in an HTML chart:

```bash
cmake --build build --target compare_benchmarks
```

The Matplotlib chart shows speedup as the Lama VM median runtime divided by the `lllamaApp` median runtime. Every Lama VM bar is normalized to 1.00×, and a dashed line marks that baseline. The report also includes both median runtimes in milliseconds. The chart is saved alongside the HTML as a 300 DPI PNG and a vector SVG, both named `benchmark-comparison`.

Install `matplotlib` in the Python environment used by CMake. For a virtual environment, configure CMake with `-DPython3_EXECUTABLE=/path/to/venv/bin/python`. The JSON stays in the selected CMake build directory. The HTML is always written to `build/benchmark-comparison.html` in the LLLama checkout, even when running from an external CMake build directory.

To visualize an existing benchmark report without rerunning the suite:

```bash
python3 benchmarks/compare_benchmarks.py build/benchmark-results.json
```

The suite includes eight Lama workloads inspired by [Embench IoT](https://github.com/embench/embench-iot). Each uses its own deterministic inputs and reports a checksum for the LLLama and reference VM comparison. The timings are for these Lama workloads.

| Benchmark | Workload | Default checksum |
| --- | --- | ---: |
| `matmult-int` | Signed integer matrix multiplication with nested array accesses. [Upstream workload](https://github.com/embench/embench-iot/tree/master/src/matmult-int) | `242838238` |
| `edn-fir` | Fixed-point FIR filtering with sliding dot products and signed Q15 scaling. [Upstream workload](https://github.com/embench/embench-iot/tree/master/src/edn) | `-48501805` |
| `tarfind` | Linear filename lookup with shared prefixes, early exits, and a missing entry. [Upstream workload](https://github.com/embench/embench-iot/tree/master/src/tarfind) | `316400` |
| `statemate` | Repeated window-lift state transitions, including limit stops and obstacle reversal. [Upstream workload](https://github.com/embench/embench-iot/tree/master/src/statemate) | `22470000` |
| `huffbench` | Builds a Huffman tree, packs codes into bytes, and decodes the resulting bitstream. [Upstream workload](https://github.com/embench/embench-iot/tree/master/src/huffbench) | `3293788500` |
| `slre` | Matches pre-tokenized patterns using character ranges, greedy repetition, and backtracking. [Upstream workload](https://github.com/embench/embench-iot/tree/master/src/slre) | `282000` |
| `st` | Computes scaled integer means, variances, and covariance. [Upstream workload](https://github.com/embench/embench-iot/tree/master/src/st) | `41365525230000` |
| `ud` | Solves a constructed integer linear system by elimination and back substitution. [Upstream workload](https://github.com/embench/embench-iot/tree/master/src/ud) | `75600` |
