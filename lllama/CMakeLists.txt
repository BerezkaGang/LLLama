find_package(LLVM REQUIRED CONFIG)


message(STATUS "Found LLVM ${LLVM_PACKAGE_VERSION}")
message(STATUS "Using LLVMConfig.cmake in: ${LLVM_DIR}")

add_library(lllamaLib STATIC 
    bc_ir.cpp 
    bytecode.c 
    opcodes.c 
    memory.c 
    decode.cpp 
    log.cpp 
    stack.c 
    modules.cpp 
    fixnum_pass.cpp
    function_emitter.cpp)
target_include_directories(lllamaLib
    PUBLIC ${PROJECT_SOURCE_DIR}/include
    PRIVATE ${PROJECT_SOURCE_DIR}/include/lllama
)

include_directories(${LLVM_INCLUDE_DIRS})
separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND ${LLVM_DEFINITIONS})
add_definitions(${LLVM_DEFINITIONS_LIST})

llvm_map_components_to_libnames(
    llvm_libs support core orcjit native x86codegen
)

target_link_libraries(lllamaLib ${llvm_libs})

