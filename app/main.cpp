#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "lllama/bc_ir.hpp"
#include "lllama/log.hpp"
#include "lllama/modules.hpp"

static void usage(const char *prog) {
  fprintf(stderr,
          "Usage: %s [-v]... [-I path]... <unit name | bytecode.bc>\n"
          "\n"
          "  -v, --verbose  enable debug logging on stderr\n"
          "\n"
          "The entry is either a .bc file (its directory is searched for\n"
          "imported units) or a unit name resolved through -I paths.\n",
          prog);
}

// "-v", "-vv", ... or "--verbose".
static bool parse_verbose(const char *arg) {
  if (strcmp(arg, "--verbose") == 0)
    return true;
  if (arg[0] != '-' || arg[1] == '\0')
    return false;
  for (const char *p = arg + 1; *p; ++p) {
    if (*p != 'v')
      return false;
  }
  return true;
}

int main(int argc, char **argv) {
  std::vector<std::string> search_paths;
  const char *entry = nullptr;
  bool verbose = false;

  for (int i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "-I") == 0 || strcmp(argv[i], "--include") == 0) {
      if (i + 1 >= argc) {
        usage(argv[0]);
        return 2;
      }
      search_paths.emplace_back(argv[++i]);
    } else if (strncmp(argv[i], "-I", 2) == 0 && argv[i][2] != '\0') {
      search_paths.emplace_back(argv[i] + 2);
    } else if (parse_verbose(argv[i])) {
      verbose = true;
    } else if (!entry) {
      entry = argv[i];
    } else {
      fprintf(stderr, "%s: unexpected argument '%s'\n", argv[0], argv[i]);
      return 2;
    }
  }

  if (!entry) {
    usage(argv[0]);
    return 2;
  }

  lllama::set_log_level(verbose ? lllama::LogLevel::Debug
                                : lllama::LogLevel::Quiet);

  Program *prog = load_program(entry, search_paths);
  if (!prog)
    return 1;

  run_program(*prog);

  free_program(prog);
  return 0;
}
