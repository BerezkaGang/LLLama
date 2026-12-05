add_executable(lllamaApp main.cpp)
target_link_libraries(lllamaApp lllamaLib "${LAMA_RUNTIME_ARCHIVE}")
add_dependencies(lllamaApp lama_runtime_build)
