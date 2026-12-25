set(LAMA_VM_EXE "" CACHE FILEPATH
    "Optional override for the automatically built reference Lama VM")
set(BENCHMARK_RUNS 3 CACHE STRING
    "Timed runs per engine for the benchmark targets")

if(NOT LAMA_VM_EXE)
  set(vm_src "${LAMA_SRC_DIR}/virtual_machine")
  set(vm_build "${CMAKE_BINARY_DIR}/lama-reference")
  set(LAMA_VM_EXE "${vm_build}/lama.exe")
  file(GLOB vm_sources CONFIGURE_DEPENDS "${vm_src}/*.c" "${vm_src}/*.h")

  # The VM Makefile doesn't track headers. Rebuild its objects when CMake
  # detects a change, keeping the runtime archive under CMake's control.
  add_custom_command(
    OUTPUT "${LAMA_VM_EXE}"
    COMMAND make -C "${vm_src}" -B -o "${LAMA_RUNTIME_ARCHIVE}"
            "CC=${CMAKE_C_COMPILER}" "BUILD_DIR=${vm_build}/obj"
            "TARGET=${LAMA_VM_EXE}" "RUNTIME_LIB=${LAMA_RUNTIME_ARCHIVE}"
    DEPENDS lama_runtime_build "${LAMA_RUNTIME_ARCHIVE}" ${vm_sources} "${vm_src}/Makefile"
    COMMENT "Building the reference Lama VM"
    VERBATIM)
endif()
add_custom_target(lama_reference_vm DEPENDS "${LAMA_VM_EXE}")

set(results "${CMAKE_BINARY_DIR}/benchmark-results.json")
add_custom_target(benchmarks
  COMMAND "${PROJECT_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/run_benchmarks.py"
          --lamac "${LAMA_DRIVER_EXE}"
          --runtime "${LAMA_RUNTIME_SRC_DIR}"
          --include "${LAMA_STDLIB_X64_DIR}"
          --app $<TARGET_FILE:lllamaApp>
          --vm "${LAMA_VM_EXE}"
          --runs "${BENCHMARK_RUNS}"
          --build-dir "${CMAKE_CURRENT_BINARY_DIR}"
          --output "${results}"
  DEPENDS lllamaApp venv lama_reference_vm
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
  USES_TERMINAL
  COMMENT "Benchmarking lllamaApp against the Lama VM"
  VERBATIM)

set(CHART_SETUP "${PROJECT_SOURCE_DIR}/third-party/install_matplotlib.cmake")
add_custom_command(
  OUTPUT "${VENV}/.matplotlib"
  COMMAND "${CMAKE_COMMAND}" "-DVENV=${VENV}" -P "${CHART_SETUP}"
  COMMAND "${CMAKE_COMMAND}" -E touch "${VENV}/.matplotlib"
  DEPENDS venv "${VENV}/pyvenv.cfg" "${CHART_SETUP}"
  COMMENT "Installing Matplotlib for benchmark charts"
  VERBATIM)
add_custom_target(benchmark_charts_deps DEPENDS "${VENV}/.matplotlib")

set(report "${PROJECT_SOURCE_DIR}/build/benchmark-comparison.html")
add_custom_target(compare_benchmarks
  COMMAND "${PROJECT_PYTHON}"
          "${CMAKE_CURRENT_SOURCE_DIR}/compare_benchmarks.py"
          "${results}"
          --output "${report}"
  COMMAND "${CMAKE_COMMAND}" -E echo "Wrote ${report}"
  DEPENDS benchmarks benchmark_charts_deps
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
  USES_TERMINAL
  COMMENT "Generating the LLLama and Lama VM runtime comparison chart"
  VERBATIM)
