#include "lllama/modules.hpp"

#include "lllama/log.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <utility>

namespace {

namespace fs = std::filesystem;

bool file_exists(const fs::path &path) {
  std::error_code ec;
  return fs::exists(path, ec);
}

struct Loader {
  explicit Loader(std::vector<fs::path> paths)
      : search_paths(std::move(paths)), prog(std::make_unique<Program>()) {}

  bool load_unit(const std::string &name, const fs::path &path);
  bool build_symbols();

  std::vector<fs::path> search_paths;
  std::vector<std::string> loading;
  std::unordered_map<std::string, size_t> loaded;
  std::unique_ptr<Program> prog;
  size_t total_code = 0;

  bool is_loading(const std::string &name) const {
    for (const std::string &n : loading) {
      if (n == name)
        return true;
    }
    return false;
  }

  bool find_unit_file(const std::string &name, fs::path *out) const {
    for (const fs::path &dir : search_paths) {
      fs::path candidate = dir / (name + ".bc");
      lllama::log_debug("lllama: looking for '%s'\n",
                        candidate.string().c_str());
      if (file_exists(candidate)) {
        *out = std::move(candidate);
        return true;
      }
    }
    return false;
  }
};

bool Loader::load_unit(const std::string &name, const fs::path &path) {
  auto cached = loaded.find(name);
  if (cached != loaded.end())
    return true;

  if (is_loading(name)) {
    fprintf(stderr, "lllama: circular dependency: ");
    for (const std::string &n : loading)
      fprintf(stderr, "%s -> ", n.c_str());
    fprintf(stderr, "%s\n", name.c_str());
    return false;
  }

  bytecode *bc = bytecode_load(path.string().c_str());
  if (!bc) {
    fprintf(stderr, "lllama: failed to load unit '%s' from '%s'\n",
            name.c_str(), path.string().c_str());
    return false;
  }

  loading.push_back(name);

  bytecode_iterator imports;
  const char *import_name = nullptr;
  bytecode_imports_init(&imports, bc);
  while (bytecode_imports_next(&imports, &import_name)) {
    if (strcmp(import_name, "Std") == 0 ||
        loaded.find(import_name) != loaded.end()) {
      continue;
    }

    fs::path dep_path;
    if (!find_unit_file(import_name, &dep_path)) {
      fprintf(stderr, "lllama: failed to load dependency '%s' of '%s'\n",
              import_name, name.c_str());
      loading.pop_back();
      bytecode_free(bc);
      return false;
    }

    if (!load_unit(import_name, dep_path)) {
      loading.pop_back();
      bytecode_free(bc);
      return false;
    }
  }

  loading.pop_back();

  ModuleUnit unit;
  unit.bc = bc;
  unit.name = name;
  unit.code_base = total_code;
  unit.global_base = prog->total_globals;
  total_code += bc->code_size;
  prog->total_globals += bc->globals_count;
  lllama::log_debug("lllama: loaded unit '%s' from '%s'\n", name.c_str(),
                    path.string().c_str());
  prog->units.push_back(std::move(unit));
  loaded.emplace(name, prog->units.size() - 1);
  return true;
}

bool Loader::build_symbols() {
  for (size_t i = 0; i < prog->units.size(); ++i) {
    const ModuleUnit &unit = prog->units[i];

    bytecode_iterator pubs;
    public_symbol pub;
    bytecode_pubs_init(&pubs, unit.bc);
    while (bytecode_pubs_next(&pubs, &pub)) {
      if (pub.flag == PUB_FLAG_FUNCTION) {
        if (pub.code_offset < 0 ||
            (size_t)pub.code_offset >= unit.bc->code_size) {
          fprintf(stderr,
                  "lllama: public function '%s' in '%s' has a bad "
                  "code offset %d\n",
                  pub.name, unit.name.c_str(), pub.code_offset);
          return false;
        }
        auto res = prog->functions.emplace(
            pub.name, FunctionSymbol{i, (size_t)pub.code_offset});
        if (!res.second) {
          fprintf(stderr, "lllama: duplicate public function '%s' (in '%s')\n",
                  pub.name, unit.name.c_str());
          return false;
        }
      } else {
        if (pub.code_offset < 0 ||
            (size_t)pub.code_offset >= unit.bc->globals_count) {
          fprintf(stderr,
                  "lllama: public global '%s' in '%s' has a bad "
                  "index %d\n",
                  pub.name, unit.name.c_str(), pub.code_offset);
          return false;
        }
        auto res = prog->globals.emplace(pub.name, unit.global_base +
                                                       (size_t)pub.code_offset);
        if (!res.second) {
          fprintf(stderr, "lllama: duplicate public global '%s' (in '%s')\n",
                  pub.name, unit.name.c_str());
          return false;
        }
      }
    }
  }
  return true;
}

} // namespace

size_t Program::unit_index_for_code(size_t id, size_t *local_offset) const {
  for (size_t i = units.size(); i-- > 0;) {
    if (id >= units[i].code_base) {
      size_t local = id - units[i].code_base;
      if (local >= units[i].bc->code_size)
        return SIZE_MAX;
      *local_offset = local;
      return i;
    }
  }
  return SIZE_MAX;
}

Program *load_program(const char *entry,
                      const std::vector<std::string> &search_paths) {
  fs::path entry_path(entry);
  std::string main_name;
  fs::path main_path;
  std::vector<fs::path> paths;

  bool entry_is_path = entry_path.extension() == ".bc";
  if (entry_is_path) {
    main_name = entry_path.filename().replace_extension().string();
    main_path = entry_path;
    fs::path entry_dir = entry_path.parent_path();
    paths.push_back(entry_dir.empty() ? fs::path(".") : entry_dir);
  } else {
    main_name = entry;
  }
  for (const std::string &path : search_paths)
    paths.push_back(path);

  Loader l(std::move(paths));

  if (!entry_is_path) {
    if (!l.find_unit_file(main_name, &main_path)) {
      fprintf(stderr, "lllama: failed to load unit '%s'\n", main_name.c_str());
      return nullptr;
    }
  } else if (!file_exists(main_path)) {
    fprintf(stderr, "lllama: bytecode file not found: '%s'\n",
            main_path.string().c_str());
    return nullptr;
  }

  if (!l.load_unit(main_name, main_path) || !l.build_symbols()) {
    for (ModuleUnit &unit : l.prog->units) {
      bytecode_free(unit.bc);
    }
    return nullptr;
  }

  return l.prog.release();
}

void free_program(Program *p) {
  for (ModuleUnit &unit : p->units) {
    bytecode_free(unit.bc);
  }
  delete p;
}
