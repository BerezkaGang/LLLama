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
| `LAMA_VM_EXE` | Path to the reference Lama VM `lama.exe`. Optional: the `benchmarks` target exists only when it is set. |
| `BENCHMARK_RUNS` | Timed runs per engine for the `benchmarks` target. Defaults to `3`. |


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
cmake -S . -B build -DLAMA_SRC_DIR=<PATH_TO_LAMA_SRC> -DLAMA_VM_EXE=<PATH_TO_LAMA_VM_EXE>
cmake --build build --target benchmarks
```
