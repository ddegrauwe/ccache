// Copyright (C) 2026 Joel Rosdahl and other contributors
//
// See doc/authors.adoc for a complete list of contributors.
//
// This program is free software; you can redistribute it and/or modify it
// under the terms of the GNU General Public License as published by the Free
// Software Foundation; either version 3 of the License, or (at your option)
// any later version.
//
// This program is distributed in the hope that it will be useful, but WITHOUT
// ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
// FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
// more details.
//
// You should have received a copy of the GNU General Public License along with
// this program; if not, write to the Free Software Foundation, Inc., 51
// Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA

#include "fortran.hpp"

#include <ccache/util/bytes.hpp>
#include <ccache/util/file.hpp>
#include <ccache/util/format.hpp>
#include <ccache/util/logging.hpp>
#include <ccache/util/string.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace fs = std::filesystem;

namespace fortran {

namespace {

// Fixed form statements end at column 72 by default.
constexpr size_t k_fixed_form_line_length = 72;

// Intel Fortran module files start with a header that contains this signature
// at offset 12 and a 32-bit timestamp at offset 48.
constexpr std::string_view k_intel_module_signature = "k820309";
constexpr size_t k_intel_module_signature_offset = 12;
constexpr size_t k_intel_module_timestamp_offset = 48;
constexpr size_t k_intel_module_timestamp_size = 4;

bool
is_ident_char(char c)
{
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

bool
is_space(char c)
{
  return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v';
}

std::string_view
trim(std::string_view s)
{
  while (!s.empty() && is_space(s.front())) {
    s.remove_prefix(1);
  }
  while (!s.empty() && is_space(s.back())) {
    s.remove_suffix(1);
  }
  return s;
}

// Append `line` to `out` with any "!" comment removed. `quote` holds the
// currently open string delimiter (or 0) and is updated so that strings can
// continue on the next line.
void
append_without_comment(std::string& out, std::string_view line, char& quote)
{
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (quote != 0) {
      out += c;
      if (c == quote) {
        if (i + 1 < line.size() && line[i + 1] == quote) {
          out += line[++i]; // Escaped quote ("" or '').
        } else {
          quote = 0;
        }
      }
      continue;
    }
    if (c == '!') {
      break;
    }
    if (c == '\'' || c == '"') {
      quote = c;
    }
    out += c;
  }
}

// Parse a preprocessor line marker ("# N "file"" or "#line N "file""). Returns
// the file name if there is one.
std::optional<std::string_view>
parse_line_marker(std::string_view line)
{
  const auto first = line.find('"');
  if (first == std::string_view::npos) {
    return std::nullopt;
  }
  const auto last = line.find('"', first + 1);
  if (last == std::string_view::npos) {
    return std::nullopt;
  }
  return line.substr(first + 1, last - first - 1);
}

class Scanner
{
public:
  explicit Scanner(ScanResult& result)
    : m_result(result)
  {
  }

  // Handle a complete logical line, possibly containing several statements
  // separated by ";".
  void
  handle_logical_line(std::string_view line, const std::string& current_file)
  {
    char quote = 0;
    size_t start = 0;
    for (size_t i = 0; i < line.size(); ++i) {
      const char c = line[i];
      if (quote != 0) {
        if (c == quote) {
          quote = 0;
        }
      } else if (c == '\'' || c == '"') {
        quote = c;
      } else if (c == ';') {
        handle_statement(line.substr(start, i - start), current_file);
        start = i + 1;
      }
    }
    handle_statement(line.substr(start), current_file);
  }

private:
  ScanResult& m_result;

  void
  handle_statement(std::string_view original, const std::string& current_file)
  {
    original = trim(original);

    // Skip a statement label.
    size_t label_end = 0;
    while (label_end < original.size()
           && std::isdigit(static_cast<unsigned char>(original[label_end]))) {
      ++label_end;
    }
    if (label_end > 0 && label_end < original.size()
        && is_space(original[label_end])) {
      original = trim(original.substr(label_end));
    }

    // Note: to_lowercase does not change the length, so positions in `stmt`
    // are valid in `original` as well.
    const std::string stmt = util::to_lowercase(original);
    size_t i = 0;

    const auto skip_space = [&] {
      while (i < stmt.size() && is_space(stmt[i])) {
        ++i;
      }
    };
    const auto read_name = [&] {
      const size_t begin = i;
      while (i < stmt.size() && is_ident_char(stmt[i])) {
        ++i;
      }
      return stmt.substr(begin, i - begin);
    };
    const auto is_valid_name = [](const std::string& name) {
      return !name.empty() && std::isalpha(static_cast<unsigned char>(name[0]));
    };

    const std::string keyword = read_name();

    if (keyword == "use") {
      // USE [[, module-nature] ::] name [, rename-list | , ONLY: list]
      skip_space();
      bool intrinsic = false;
      if (i < stmt.size() && stmt[i] == ',') {
        ++i;
        skip_space();
        const auto nature = read_name();
        if (nature == "intrinsic") {
          intrinsic = true;
        } else if (nature != "non_intrinsic") {
          return;
        }
        skip_space();
      }
      if (stmt.compare(i, 2, "::") == 0) {
        i += 2;
        skip_space();
      }
      const auto name = read_name();
      if (!is_valid_name(name)) {
        return;
      }
      skip_space();
      if (i < stmt.size() && stmt[i] != ',') {
        return; // Not a USE statement, e.g. "use = 1" in fixed form.
      }
      if (!intrinsic) {
        add_unique(m_result.used_modules, name);
      }
    } else if (keyword == "module") {
      // MODULE name, but not "MODULE PROCEDURE name", "MODULE FUNCTION f(x)",
      // etc.
      skip_space();
      const auto name = read_name();
      if (!is_valid_name(name)) {
        return;
      }
      skip_space();
      if (i != stmt.size()) {
        return;
      }
      if (name == "procedure" || name == "function" || name == "subroutine") {
        return;
      }
      add_unique(m_result.defined_modules, name);
    } else if (keyword == "submodule") {
      // SUBMODULE (ancestor[:parent]) name
      skip_space();
      if (i >= stmt.size() || stmt[i] != '(') {
        return;
      }
      ++i;
      skip_space();
      Submodule submodule;
      submodule.ancestor = read_name();
      skip_space();
      if (i < stmt.size() && stmt[i] == ':') {
        ++i;
        skip_space();
        submodule.parent = read_name();
        skip_space();
      }
      if (i >= stmt.size() || stmt[i] != ')') {
        return;
      }
      ++i;
      skip_space();
      submodule.name = read_name();
      if (!is_valid_name(submodule.ancestor) || !is_valid_name(submodule.name)
          || (!submodule.parent.empty() && !is_valid_name(submodule.parent))) {
        return;
      }
      if (std::find(
            m_result.submodules.begin(), m_result.submodules.end(), submodule)
          == m_result.submodules.end()) {
        m_result.submodules.push_back(std::move(submodule));
      }
    } else if (keyword == "include") {
      // INCLUDE 'file' or INCLUDE "file"
      skip_space();
      if (i >= stmt.size() || (stmt[i] != '\'' && stmt[i] != '"')) {
        return;
      }
      const char quote = stmt[i];
      const auto end = stmt.find(quote, i + 1);
      if (end == std::string::npos || end == i + 1) {
        return;
      }
      Include include{std::string(original.substr(i + 1, end - i - 1)),
                      current_file};
      if (std::find(m_result.includes.begin(), m_result.includes.end(), include)
          == m_result.includes.end()) {
        m_result.includes.push_back(std::move(include));
      }
    }
  }

  static void
  add_unique(std::vector<std::string>& v, const std::string& s)
  {
    if (std::find(v.begin(), v.end(), s) == v.end()) {
      v.push_back(s);
    }
  }
};

void
scan_free_form(std::string_view source, Scanner& scanner)
{
  std::string current_file;
  std::string logical_line;
  bool continuing = false;
  char quote = 0;

  for (const auto raw_line : util::split_into_views(
         source, "\n", util::Tokenizer::Mode::include_empty)) {
    if (!raw_line.empty() && raw_line[0] == '#') {
      if (auto file = parse_line_marker(raw_line)) {
        current_file = std::string(*file);
      }
      continue;
    }

    std::string_view line = raw_line;
    if (continuing) {
      line = trim(line);
      if (!line.empty() && line[0] == '&') {
        line.remove_prefix(1);
      }
    } else {
      quote = 0;
    }

    std::string text;
    append_without_comment(text, line, quote);
    std::string_view trimmed = trim(text);

    if (!trimmed.empty() && trimmed.back() == '&') {
      trimmed.remove_suffix(1);
      logical_line += trimmed;
      continuing = true;
      continue;
    }
    if (continuing && trimmed.empty()) {
      // Comment or blank line between continuation lines.
      continue;
    }

    logical_line += trimmed;
    continuing = false;
    scanner.handle_logical_line(logical_line, current_file);
    logical_line.clear();
  }

  if (!logical_line.empty()) {
    scanner.handle_logical_line(logical_line, current_file);
  }
}

void
scan_fixed_form(std::string_view source, Scanner& scanner)
{
  std::string current_file;
  std::string logical_line;
  std::string logical_line_file;
  char quote = 0;

  const auto flush = [&] {
    if (!logical_line.empty()) {
      scanner.handle_logical_line(logical_line, logical_line_file);
      logical_line.clear();
    }
  };

  for (auto line : util::split_into_views(
         source, "\n", util::Tokenizer::Mode::include_empty)) {
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    if (line.empty()) {
      continue;
    }
    const char first = line[0];
    if (first == '#') {
      if (auto file = parse_line_marker(line)) {
        current_file = std::string(*file);
      }
      continue;
    }
    if (first == 'c' || first == 'C' || first == '*' || first == '!') {
      continue; // Comment line.
    }

    bool continuation;
    std::string_view body;
    if (first == '\t') {
      // Tab format: statement text starts after the tab. A nonzero digit
      // directly after the tab marks a continuation line (DEC extension).
      continuation = line.size() > 1 && line[1] >= '1' && line[1] <= '9';
      body = line.substr(continuation ? 2 : 1);
    } else {
      if (line.size() > k_fixed_form_line_length) {
        line = line.substr(0, k_fixed_form_line_length);
      }
      if (line.size() <= 6) {
        if (trim(line.substr(0, std::min<size_t>(line.size(), 5))).empty()
            || line.size() < 6) {
          continue; // Blank line or label only.
        }
      }
      continuation = line.size() > 5 && line[5] != ' ' && line[5] != '0';
      body = line.size() > 6 ? line.substr(6) : std::string_view();
    }

    if (trim(body).empty() && !continuation) {
      continue;
    }

    if (!continuation) {
      flush();
      quote = 0;
      logical_line_file = current_file;
    }
    append_without_comment(logical_line, body, quote);
  }

  flush();
}

} // namespace

ScanResult
scan(std::string_view source, bool fixed_form)
{
  ScanResult result;
  Scanner scanner(result);
  if (fixed_form) {
    scan_fixed_form(source, scanner);
  } else {
    scan_free_form(source, scanner);
  }

  // Modules defined in the same source don't need to be found elsewhere.
  std::erase_if(result.used_modules, [&](const std::string& name) {
    return std::find(
             result.defined_modules.begin(), result.defined_modules.end(), name)
           != result.defined_modules.end();
  });

  return result;
}

bool
is_fortran_language(std::string_view language)
{
  return language == "f77" || language == "f77-cpp-input" || language == "f95"
         || language == "f95-cpp-input";
}

bool
is_fixed_form_language(std::string_view language)
{
  return language == "f77" || language == "f77-cpp-input";
}

bool
is_cpp_fortran_language(std::string_view language)
{
  return language == "f77-cpp-input" || language == "f95-cpp-input";
}

bool
is_intrinsic_module(std::string_view name)
{
  static const std::string_view intrinsic_modules[] = {
    // Fortran standard:
    "ieee_arithmetic",
    "ieee_exceptions",
    "ieee_features",
    "iso_c_binding",
    "iso_fortran_env",
    // OpenMP/OpenACC:
    "omp_lib",
    "omp_lib_kinds",
    "openacc",
    "openacc_kinds",
    // Intel Fortran:
    "ifcore",
    "iflport",
    "ifport",
    "ifposix",
  };
  return std::find(
           std::begin(intrinsic_modules), std::end(intrinsic_modules), name)
         != std::end(intrinsic_modules);
}

bool
is_module_file(const fs::path& path)
{
  const auto ext = path.extension();
  return ext == ".mod" || ext == ".smod";
}

std::vector<std::pair<std::string, bool>>
output_module_files(const ScanResult& scan_result)
{
  std::vector<std::pair<std::string, bool>> result;
  for (const auto& module : scan_result.defined_modules) {
    result.emplace_back(module + ".mod", true);
    // GFortran writes a .smod file for modules with separate module
    // procedures.
    result.emplace_back(module + ".smod", false);
  }
  for (const auto& submodule : scan_result.submodules) {
    result.emplace_back(submodule.ancestor + "@" + submodule.name + ".smod",
                        false);
  }
  return result;
}

std::vector<std::string>
submodule_input_files(const Submodule& submodule, const ScanResult& scan_result)
{
  // GFortran reads ancestor.smod or ancestor@parent.smod, Intel reads
  // ancestor.mod or ancestor@parent.smod. Hash everything that may be relevant.
  std::vector<std::string> result;
  result.push_back(submodule.ancestor + ".mod");
  result.push_back(submodule.ancestor + ".smod");
  if (!submodule.parent.empty()) {
    result.push_back(submodule.ancestor + "@" + submodule.parent + ".smod");
  }

  // Files written by this compilation itself are not inputs: they don't exist
  // yet in a fresh build, and in an existing build they are stale outputs.
  const auto outputs = output_module_files(scan_result);
  std::erase_if(result, [&](const std::string& name) {
    return std::any_of(outputs.begin(), outputs.end(), [&](const auto& output) {
      return output.first == name;
    });
  });
  return result;
}

void
normalize_module_data(std::span<uint8_t> data)
{
  if (data.size()
        >= k_intel_module_timestamp_offset + k_intel_module_timestamp_size
      && std::memcmp(data.data() + k_intel_module_signature_offset,
                     k_intel_module_signature.data(),
                     k_intel_module_signature.size())
           == 0) {
    std::fill_n(data.begin() + k_intel_module_timestamp_offset,
                k_intel_module_timestamp_size,
                0);
  }
}

std::optional<Hash::Digest>
hash_module_file(const fs::path& path)
{
  auto data = util::read_file<util::Bytes>(path);
  if (!data) {
    LOG("Failed to read {}: {}", path, data.error());
    return std::nullopt;
  }
  normalize_module_data({data->data(), data->size()});
  Hash hash;
  hash.hash({data->data(), data->size()});
  return hash.digest();
}

bool
module_data_equivalent(std::span<const uint8_t> a, std::span<const uint8_t> b)
{
  if (a.size() != b.size()) {
    return false;
  }
  util::Bytes na(a.data(), a.size());
  util::Bytes nb(b.data(), b.size());
  normalize_module_data({na.data(), na.size()});
  normalize_module_data({nb.data(), nb.size()});
  return na == nb;
}

} // namespace fortran
