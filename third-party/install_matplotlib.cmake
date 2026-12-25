cmake_minimum_required(VERSION 3.31)
set(python "${VENV}/bin/python")

# Some distributions package ensurepip separately from venv.
execute_process(COMMAND "${python}" -m ensurepip --version
                RESULT_VARIABLE status OUTPUT_QUIET ERROR_QUIET)
if(status EQUAL 0)
  execute_process(COMMAND "${python}" -m ensurepip COMMAND_ERROR_IS_FATAL ANY)
else()
  set(wheel "pip-25.3-py3-none-any.whl")
  file(DOWNLOAD
    "https://files.pythonhosted.org/packages/44/3c/d717024885424591d5376220b5e836c2d5293ce2011523c9de23ff7bf068/${wheel}"
    "${VENV}/${wheel}"
    EXPECTED_HASH SHA256=9655943313a94722b7774661c21049070f6bbb0a1516bf02f7c8d5d9201514cd
    TLS_VERIFY ON)
  set(ENV{PYTHONPATH} "${VENV}/${wheel}")
endif()

execute_process(
  COMMAND "${python}" -m pip --disable-pip-version-check install "matplotlib>=3.6"
  COMMAND_ERROR_IS_FATAL ANY)
