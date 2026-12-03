#include "lllama/log.hpp"

#include <cstdarg>

namespace lllama {
namespace {

LogLevel current_level = LogLevel::Quiet;
FILE *current_stream = stderr;

} // namespace

void set_log_level(LogLevel level) { current_level = level; }

LogLevel log_level() { return current_level; }

bool log_enabled(LogLevel level) {
  return level != LogLevel::Quiet && level <= current_level;
}

bool debug_enabled() { return log_enabled(LogLevel::Debug); }

FILE *log_stream() { return current_stream; }

void set_log_stream(FILE *stream) { current_stream = stream ? stream : stderr; }

void log_debug(const char *fmt, ...) {
  if (!debug_enabled()) {
    return;
  }
  va_list args;
  va_start(args, fmt);
  std::vfprintf(current_stream, fmt, args);
  va_end(args);
}

} // namespace lllama
