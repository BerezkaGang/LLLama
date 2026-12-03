#ifndef LLLAMA_LOG_HPP
#define LLLAMA_LOG_HPP

#include <cstdio>

namespace lllama {
enum class LogLevel { Quiet, Debug };

void set_log_level(LogLevel level);
LogLevel log_level();
bool log_enabled(LogLevel level);

bool debug_enabled();

FILE *log_stream();
void set_log_stream(FILE *stream);

void log_debug(const char *fmt, ...);

} // namespace lllama

#endif // LLLAMA_LOG_HPP
