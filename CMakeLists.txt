cmake_minimum_required(VERSION 3.31)
project(LLLama)

set(CMAKE_CXX_STANDARD 20)

set(LAMA_SRC_DIR "" CACHE PATH "Path to the Lama source tree")

if("${LAMA_SRC_DIR}" STREQUAL "")
    message(FATAL_ERROR "LAMA_SRC_DIR is not specified")
endif()

set(LAMA_RUNTIME_SRC_DIR "${LAMA_SRC_DIR}/runtime")
set(LAMA_RUNTIME_BUILD_DIR "${CMAKE_BINARY_DIR}/lama-runtime")
set(LAMA_RUNTIME_ARCHIVE "${LAMA_RUNTIME_BUILD_DIR}/runtime.a")

set(LAMA_RUNTIME_DEPS
    Makefile runtime.c runtime.h gc.c gc.h runtime_common.h printf.S)

foreach(LAMA_RUNTIME_DEP ${LAMA_RUNTIME_DEPS})
  if(NOT EXISTS "${LAMA_RUNTIME_SRC_DIR}/${LAMA_RUNTIME_DEP}")
    message(FATAL_ERROR
      "Lama runtime file not found: ${LAMA_RUNTIME_SRC_DIR}/${LAMA_RUNTIME_DEP}")
  endif()
endforeach()

set(LAMA_RUNTIME_DEP_PATHS "")
foreach(LAMA_RUNTIME_DEP ${LAMA_RUNTIME_DEPS})
  list(APPEND LAMA_RUNTIME_DEP_PATHS "${LAMA_RUNTIME_SRC_DIR}/${LAMA_RUNTIME_DEP}")
endforeach()

set(LAMA_RUNTIME_PROD_FLAGS
    "-Wno-shift-negative-value -O3 -g -fstack-protector-all --std=c11")
if(APPLE)
  string(APPEND LAMA_RUNTIME_PROD_FLAGS " -arch x86_64")
endif()

add_custom_command(
  OUTPUT "${LAMA_RUNTIME_ARCHIVE}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${LAMA_RUNTIME_BUILD_DIR}"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          ${LAMA_RUNTIME_DEP_PATHS} "${LAMA_RUNTIME_BUILD_DIR}"
  # make does not track PROD_FLAGS, so drop the objects whenever this command
  # runs; otherwise a flag change would reuse the old (e.g. unoptimized) ones.
  COMMAND ${CMAKE_COMMAND} -E rm -f
          "${LAMA_RUNTIME_BUILD_DIR}/gc.o"
          "${LAMA_RUNTIME_BUILD_DIR}/runtime.o"
          "${LAMA_RUNTIME_BUILD_DIR}/printf.o"
  COMMAND make -C "${LAMA_RUNTIME_BUILD_DIR}"
          CC=${CMAKE_C_COMPILER}
          PROD_FLAGS=${LAMA_RUNTIME_PROD_FLAGS}
  DEPENDS ${LAMA_RUNTIME_DEP_PATHS}
  COMMENT "Building Lama runtime (LAMA_ENV=0)"
  VERBATIM)

add_custom_target(lama_runtime_build DEPENDS "${LAMA_RUNTIME_ARCHIVE}")

add_subdirectory(lllama)
add_subdirectory(app)

find_package(Python3 COMPONENTS Interpreter REQUIRED)

set(LAMA_DRIVER_EXE "${LAMA_SRC_DIR}/_build/default/src/Driver.exe"
    CACHE FILEPATH "Lama compiler used to build the tests")
set(LAMA_REGRESSION_DIR "${LAMA_SRC_DIR}/regression"
    CACHE PATH "Directory with Lama regression tests")
set(LAMA_REGRESSION_LONG_DIR "${LAMA_SRC_DIR}/regression_long"
    CACHE PATH "Directory with Lama regression_long tests")
set(LAMA_STDLIB_X64_DIR "${LAMA_SRC_DIR}/stdlib/x64"
    CACHE PATH "Lama stdlib interface directory")
set(TEST_WORKERS 8 CACHE STRING
    "Concurrent test subprocesses (build + run) for the test targets")

if(NOT EXISTS "${LAMA_DRIVER_EXE}")
  message(WARNING
    "Lama compiler not found at ${LAMA_DRIVER_EXE}; "
    "build it first (dune build src/Driver.exe) to run the test targets")
endif()

# run_tests.py is the unified runner; every target builds lllamaApp first
# and runs one suite with the same flags.
set(RUN_TEST_ARGS
  --lamac ${LAMA_DRIVER_EXE}
  --runtime ${LAMA_RUNTIME_SRC_DIR}
  --include ${LAMA_STDLIB_X64_DIR}
  --app $<TARGET_FILE:lllamaApp>
  --workers ${TEST_WORKERS})

add_custom_target(regression
  COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/run_tests.py
          regression
          --tests ${LAMA_REGRESSION_DIR}
          --out ${CMAKE_BINARY_DIR}/regression
          ${RUN_TEST_ARGS}
  DEPENDS lllamaApp
  USES_TERMINAL
  COMMENT "Building and running Lama regression tests"
  VERBATIM)

add_custom_target(regression_long
  COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/run_tests.py
          long
          --tests ${LAMA_REGRESSION_LONG_DIR}/deep-expressions
          --out ${CMAKE_BINARY_DIR}/regression-long-deep
          ${RUN_TEST_ARGS}
  COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/run_tests.py
          long
          --tests ${LAMA_REGRESSION_LONG_DIR}/expressions
          --out ${CMAKE_BINARY_DIR}/regression-long-expr
          ${RUN_TEST_ARGS}
  DEPENDS lllamaApp
  USES_TERMINAL
  COMMENT "Building and running Lama regression_long tests"
  VERBATIM)

add_custom_target(module_tests
  COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/run_tests.py
          modules
          --tests ${PROJECT_SOURCE_DIR}/tests/modules
          --out ${CMAKE_BINARY_DIR}/module-tests
          ${RUN_TEST_ARGS}
  DEPENDS lllamaApp
  USES_TERMINAL
  COMMENT "Building and running LLLama module tests"
  VERBATIM)

set(LAMA_VM_EXE "${LAMA_SRC_DIR}/virtual_machine/lama.exe"
    CACHE FILEPATH "Reference Lama VM used by the benchmarks target")
set(BENCHMARK_RUNS 3 CACHE STRING
    "Timed runs per engine for the benchmarks target")

if(NOT EXISTS "${LAMA_VM_EXE}")
  message(WARNING
    "Reference Lama VM not found at ${LAMA_VM_EXE}; "
    "build it first (make -C ${LAMA_SRC_DIR}/virtual_machine) "
    "to run the benchmarks target")
endif()

add_custom_target(benchmarks
  COMMAND ${Python3_EXECUTABLE}
          ${PROJECT_SOURCE_DIR}/benchmarks/run_benchmarks.py
          --lamac ${LAMA_DRIVER_EXE}
          --runtime ${LAMA_RUNTIME_SRC_DIR}
          --include ${LAMA_STDLIB_X64_DIR}
          --app $<TARGET_FILE:lllamaApp>
          --vm ${LAMA_VM_EXE}
          --runs ${BENCHMARK_RUNS}
          --build-dir ${CMAKE_BINARY_DIR}/benchmarks
  DEPENDS lllamaApp
  USES_TERMINAL
  COMMENT "Benchmarking lllamaApp against lama.exe"
  VERBATIM)

# All suites: `cmake --build <dir> --target test`
add_custom_target(test DEPENDS regression regression_long module_tests)
