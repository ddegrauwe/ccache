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

#pragma once

#include <ccache/hash.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Support for Fortran: scanning source code for module dependencies (USE,
// SUBMODULE), module definitions (MODULE, SUBMODULE) and Fortran INCLUDE lines,
// none of which are resolved by the C preprocessor, and handling of compiled
// module files (.mod/.smod).
namespace fortran {

struct Include
{
  // File name as written in the INCLUDE line.
  std::string name;

  // The source file containing the INCLUDE line according to the latest
  // preprocessor line marker, or empty if unknown (i.e., the input file).
  std::string from_file;

  bool operator==(const Include&) const = default;
};

struct Submodule
{
  std::string ancestor; // Lowercase.
  std::string parent;   // Lowercase, empty if the parent is the ancestor.
  std::string name;     // Lowercase.

  bool operator==(const Submodule&) const = default;
};

struct ScanResult
{
  // Modules referenced by USE statements, lowercase, excluding modules
  // explicitly marked as INTRINSIC. Modules defined in the same source are
  // excluded as well.
  std::vector<std::string> used_modules;

  // Modules defined by MODULE statements, lowercase.
  std::vector<std::string> defined_modules;

  // Submodules defined by SUBMODULE statements.
  std::vector<Submodule> submodules;

  // Fortran INCLUDE lines.
  std::vector<Include> includes;
};

// Scan Fortran source code (raw or preprocessed with line markers). The scan is
// case-insensitive and handles comments, continuation lines and multiple
// statements per line. `fixed_form` selects fixed source form.
ScanResult scan(std::string_view source, bool fixed_form);

// Whether `language` (as given to -x) is a Fortran language.
bool is_fortran_language(std::string_view language);

// Whether a Fortran source in `language` is in fixed form by default.
bool is_fixed_form_language(std::string_view language);

// Whether `language` is a Fortran language that by default is passed through
// the preprocessor (e.g. .F90 files).
bool is_cpp_fortran_language(std::string_view language);

// Whether `name` (lowercase) is a module provided by the compiler.
bool is_intrinsic_module(std::string_view name);

// Whether `path` looks like a compiled module file (.mod or .smod).
bool is_module_file(const std::filesystem::path& path);

// Module file names that a compilation of a source with `scan_result` may
// produce. The first element of each pair is the file name and the second
// whether the compiler always writes it (true) or only in some cases (false).
std::vector<std::pair<std::string, bool>>
output_module_files(const ScanResult& scan_result);

// Module file names that may be read when compiling `submodule`, excluding
// those produced by the same compilation (i.e. when the ancestor module or the
// parent submodule is defined in the same source, described by `scan_result`).
// An empty result means that all ancestor files come from the source itself.
std::vector<std::string> submodule_input_files(const Submodule& submodule,
                                               const ScanResult& scan_result);

// Zero out parts of the module file content that vary between otherwise
// identical compilations (Intel Fortran stores a timestamp in the header).
void normalize_module_data(std::span<uint8_t> data);

// Compute a digest of a module file with normalized content.
std::optional<Hash::Digest> hash_module_file(const std::filesystem::path& path);

// Whether two module file contents are equivalent, i.e. equal after
// normalization.
bool module_data_equivalent(std::span<const uint8_t> a,
                            std::span<const uint8_t> b);

} // namespace fortran
