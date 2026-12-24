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
set(VENV "${CMAKE_BINARY_DIR}/venv")
set(PROJECT_PYTHON "${VENV}/bin/python")
add_custom_command(
  OUTPUT "${VENV}/pyvenv.cfg"
  COMMAND "${Python3_EXECUTABLE}" -m venv --without-pip "${VENV}"
  DEPENDS "${Python3_EXECUTABLE}"
  COMMENT "Creating the project Python environment"
  VERBATIM)
add_custom_target(venv DEPENDS "${VENV}/pyvenv.cfg")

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
  COMMAND "${PROJECT_PYTHON}" ${PROJECT_SOURCE_DIR}/run_tests.py
          regression
          --tests ${LAMA_REGRESSION_DIR}
          --out ${CMAKE_BINARY_DIR}/regression
          ${RUN_TEST_ARGS}
  DEPENDS lllamaApp venv
  USES_TERMINAL
  COMMENT "Building and running Lama regression tests"
  VERBATIM)

add_custom_target(regression_long
  COMMAND "${PROJECT_PYTHON}" ${PROJECT_SOURCE_DIR}/run_tests.py
          long
          --tests ${LAMA_REGRESSION_LONG_DIR}/deep-expressions
          --out ${CMAKE_BINARY_DIR}/regression-long-deep
          ${RUN_TEST_ARGS}
  COMMAND "${PROJECT_PYTHON}" ${PROJECT_SOURCE_DIR}/run_tests.py
          long
          --tests ${LAMA_REGRESSION_LONG_DIR}/expressions
          --out ${CMAKE_BINARY_DIR}/regression-long-expr
          ${RUN_TEST_ARGS}
  DEPENDS lllamaApp venv
  USES_TERMINAL
  COMMENT "Building and running Lama regression_long tests"
  VERBATIM)

add_custom_target(module_tests
  COMMAND "${PROJECT_PYTHON}" ${PROJECT_SOURCE_DIR}/run_tests.py
          modules
          --tests ${PROJECT_SOURCE_DIR}/tests/modules
          --out ${CMAKE_BINARY_DIR}/module-tests
          ${RUN_TEST_ARGS}
  DEPENDS lllamaApp venv
  USES_TERMINAL
  COMMENT "Building and running LLLama module tests"
  VERBATIM)

set(LAMA_VM_EXE "" CACHE FILEPATH
    "Optional override for the automatically built reference Lama VM")
set(BENCHMARK_RUNS 3 CACHE STRING
    "Timed runs per engine for the benchmark targets")

set(BENCHMARK_VM_EXE "${LAMA_VM_EXE}")
set(BENCHMARK_DEPS lllamaApp venv)
if(NOT BENCHMARK_VM_EXE)
  set(LAMA_VM_SRC_DIR "${LAMA_SRC_DIR}/virtual_machine")
  set(LAMA_VM_BUILD_DIR "${CMAKE_BINARY_DIR}/lama-reference")
  set(BENCHMARK_VM_EXE "${LAMA_VM_BUILD_DIR}/virtual_machine/lama.exe")
  file(GLOB LAMA_VM_SOURCES CONFIGURE_DEPENDS
       "${LAMA_VM_SRC_DIR}/*.c" "${LAMA_VM_SRC_DIR}/*.h")
  add_custom_command(
    OUTPUT "${BENCHMARK_VM_EXE}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${LAMA_VM_BUILD_DIR}/virtual_machine" "${LAMA_VM_BUILD_DIR}/runtime"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            ${LAMA_VM_SOURCES} "${LAMA_VM_SRC_DIR}/Makefile"
            "${LAMA_VM_BUILD_DIR}/virtual_machine"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            ${LAMA_RUNTIME_DEP_PATHS} "${LAMA_RUNTIME_ARCHIVE}"
            "${LAMA_VM_BUILD_DIR}/runtime"
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${LAMA_VM_BUILD_DIR}/virtual_machine/.vm-build"
    COMMAND make -C "${LAMA_VM_BUILD_DIR}/virtual_machine"
            "CC=${CMAKE_C_COMPILER}" RUNTIME_LIB=../runtime/runtime.a
    DEPENDS ${LAMA_VM_SOURCES} "${LAMA_VM_SRC_DIR}/Makefile"
            ${LAMA_RUNTIME_DEP_PATHS} "${LAMA_RUNTIME_ARCHIVE}"
    COMMENT "Building the reference Lama VM"
    VERBATIM)
  add_custom_target(lama_reference_vm DEPENDS "${BENCHMARK_VM_EXE}")
  add_dependencies(lama_reference_vm lama_runtime_build)
  list(APPEND BENCHMARK_DEPS lama_reference_vm)
endif()

set(BENCHMARK_COMMAND
    "${PROJECT_PYTHON}"
    "${PROJECT_SOURCE_DIR}/benchmarks/run_benchmarks.py"
    --lamac "${LAMA_DRIVER_EXE}"
    --runtime "${LAMA_RUNTIME_SRC_DIR}"
    --include "${LAMA_STDLIB_X64_DIR}"
    --vm "${BENCHMARK_VM_EXE}"
    --runs "${BENCHMARK_RUNS}"
    --build-dir "${CMAKE_BINARY_DIR}/benchmarks")

add_custom_target(benchmarks
  COMMAND ${BENCHMARK_COMMAND}
          --app $<TARGET_FILE:lllamaApp>
          --output "${CMAKE_BINARY_DIR}/benchmark-results.json"
  DEPENDS ${BENCHMARK_DEPS}
  USES_TERMINAL
  COMMENT "Benchmarking lllamaApp against lama.exe and writing benchmark-results.json"
  VERBATIM)

set(CHART_SETUP "${PROJECT_SOURCE_DIR}/benchmarks/install_matplotlib.cmake")
add_custom_command(
  OUTPUT "${VENV}/.matplotlib"
  COMMAND "${CMAKE_COMMAND}" "-DVENV=${VENV}" -P "${CHART_SETUP}"
  COMMAND "${CMAKE_COMMAND}" -E touch "${VENV}/.matplotlib"
  DEPENDS venv "${VENV}/pyvenv.cfg" "${CHART_SETUP}"
  COMMENT "Installing Matplotlib for benchmark charts"
  VERBATIM)
add_custom_target(benchmark_charts_deps DEPENDS "${VENV}/.matplotlib")

set(BENCHMARK_COMPARISON_HTML "${PROJECT_SOURCE_DIR}/build/benchmark-comparison.html")
add_custom_target(compare_benchmarks
  COMMAND "${PROJECT_PYTHON}"
          "${PROJECT_SOURCE_DIR}/benchmarks/compare_benchmarks.py"
          "${CMAKE_BINARY_DIR}/benchmark-results.json"
          --output "${BENCHMARK_COMPARISON_HTML}"
  COMMAND "${CMAKE_COMMAND}" -E echo "Wrote ${BENCHMARK_COMPARISON_HTML}"
  DEPENDS benchmarks benchmark_charts_deps
  USES_TERMINAL
  COMMENT "Generating the LLLama and Lama VM runtime comparison chart"
  VERBATIM)

# All suites: `cmake --build <dir> --target test`
add_custom_target(test DEPENDS regression regression_long module_tests)
