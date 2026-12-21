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

#include <ccache/config.hpp>
#include <ccache/core/result.hpp>
#include <ccache/fortran.hpp>
#include <ccache/language.hpp>

#include <doctest/doctest.h>

#include <cstdint>
#include <iostream> // for doctest stringification of std::string_view
#include <string>
#include <vector>

using Strings = std::vector<std::string>;

TEST_SUITE_BEGIN("fortran");

TEST_CASE("fortran::scan: USE statements")
{
  const auto result = fortran::scan(R"(program p
  use a
  USE B, only: x, y
  use :: c
  use, non_intrinsic :: d
  use, intrinsic :: iso_c_binding
  Use e ! comment
  use f, only: &
     g
  use a ! duplicate
  users = 1
  use = 2
  10 use h
  use i; use j
end program
)",
                                    false);
  CHECK(result.used_modules
        == Strings{"a", "b", "c", "d", "e", "f", "h", "i", "j"});
  CHECK(result.defined_modules.empty());
  CHECK(result.submodules.empty());
  CHECK(result.includes.empty());
}

TEST_CASE("fortran::scan: comments and strings")
{
  const auto result = fortran::scan(R"(! use commented_out
print *, 'use not_a_module'; use real_module
print *, "it's ! not a comment"; use second
)",
                                    false);
  CHECK(result.used_modules == Strings{"real_module", "second"});
}

TEST_CASE("fortran::scan: continuation with leading ampersand")
{
  const auto result = fortran::scan(
    "use &\n"
    "  ! comment line in between\n"
    "  & mod_x, only: y\n",
    false);
  CHECK(result.used_modules == Strings{"mod_x"});
}

TEST_CASE("fortran::scan: MODULE definitions")
{
  const auto result = fortran::scan(R"(module m1
contains
  module procedure foo
end module m1
MODULE M2
  interface
    module function f(x)
    end function
    module subroutine s()
    end subroutine
    module real function g()
    end function
  end interface
end module
module = 3
)",
                                    false);
  CHECK(result.defined_modules == Strings{"m1", "m2"});
}

TEST_CASE("fortran::scan: modules defined in the same file are not used")
{
  const auto result = fortran::scan(R"(module m
end module
program p
  use m
  use other
end program
)",
                                    false);
  CHECK(result.defined_modules == Strings{"m"});
  CHECK(result.used_modules == Strings{"other"});
}

TEST_CASE("fortran::scan: SUBMODULE")
{
  const auto result = fortran::scan(R"(submodule (Par) child
end submodule
submodule(par : child) grand
end submodule grand
)",
                                    false);
  REQUIRE(result.submodules.size() == 2);
  CHECK(result.submodules[0] == fortran::Submodule{"par", "", "child"});
  CHECK(result.submodules[1] == fortran::Submodule{"par", "child", "grand"});
  CHECK(result.defined_modules.empty());
}

TEST_CASE("fortran::scan: INCLUDE lines and line markers")
{
  const auto result = fortran::scan(R"(# 1 "src/main.F90"
include 'Consts.inc'
# 1 "src/sub/header.h" 1
  INCLUDE "other.inc"
# 3 "src/main.F90" 2
# 5
include 'consts.inc'
)",
                                    false);
  REQUIRE(result.includes.size() == 3);
  CHECK(result.includes[0] == fortran::Include{"Consts.inc", "src/main.F90"});
  CHECK(result.includes[1]
        == fortran::Include{"other.inc", "src/sub/header.h"});
  CHECK(result.includes[2] == fortran::Include{"consts.inc", "src/main.F90"});
}

TEST_CASE("fortran::scan: fixed form")
{
  // Columns 73 and beyond (here a sequence number) are ignored.
  const std::string use_c_line =
    "      USE C" + std::string(72 - 11, ' ') + "00010\n";
  const auto result = fortran::scan("      PROGRAM P\n"
                                    "C     USE COMMENTED\n"
                                    "*     USE COMMENTED2\n"
                                    "      USE A\n"
                                    "      USE\n"
                                    "     &   B\n"
                                      + use_c_line
                                      + "\tUSE D\n"
                                        "      INCLUDE 'x.inc'\n"
                                        "      END\n",
                                    true);
  CHECK(result.used_modules == Strings{"a", "b", "c", "d"});
  REQUIRE(result.includes.size() == 1);
  CHECK(result.includes[0].name == "x.inc");
}

TEST_CASE("fortran::output_module_files")
{
  fortran::ScanResult scan_result;
  scan_result.defined_modules = {"m"};
  scan_result.submodules = {
    {"par", "", "child"}
  };
  const auto files = fortran::output_module_files(scan_result);
  REQUIRE(files.size() == 3);
  CHECK(files[0] == std::pair<std::string, bool>{"m.mod", true});
  CHECK(files[1] == std::pair<std::string, bool>{"m.smod", false});
  CHECK(files[2] == std::pair<std::string, bool>{"par@child.smod", false});
}

TEST_CASE("fortran::submodule_input_files")
{
  const fortran::Submodule child{"par", "", "child"};
  const fortran::Submodule grand{"par", "child", "grand"};

  SUBCASE("Ancestor and parent in other sources")
  {
    const fortran::ScanResult scan_result;
    CHECK(fortran::submodule_input_files(child, scan_result)
          == Strings{"par.mod", "par.smod"});
    CHECK(fortran::submodule_input_files(grand, scan_result)
          == Strings{"par.mod", "par.smod", "par@child.smod"});
  }

  SUBCASE("Ancestor module in the same source")
  {
    fortran::ScanResult scan_result;
    scan_result.defined_modules = {"par"};
    scan_result.submodules = {child};
    CHECK(fortran::submodule_input_files(child, scan_result).empty());
  }

  SUBCASE("Parent submodule in the same source")
  {
    fortran::ScanResult scan_result;
    scan_result.submodules = {child, grand};
    CHECK(fortran::submodule_input_files(child, scan_result)
          == Strings{"par.mod", "par.smod"});
    CHECK(fortran::submodule_input_files(grand, scan_result)
          == Strings{"par.mod", "par.smod"});
  }

  SUBCASE("Module, submodule and nested submodule in the same source")
  {
    fortran::ScanResult scan_result;
    scan_result.defined_modules = {"par"};
    scan_result.submodules = {child, grand};
    CHECK(fortran::submodule_input_files(child, scan_result).empty());
    CHECK(fortran::submodule_input_files(grand, scan_result).empty());
  }

  SUBCASE("Unrelated module in the same source")
  {
    fortran::ScanResult scan_result;
    scan_result.defined_modules = {"other"};
    scan_result.submodules = {child};
    CHECK(fortran::submodule_input_files(child, scan_result)
          == Strings{"par.mod", "par.smod"});
  }
}

TEST_CASE("fortran::normalize_module_data")
{
  SUBCASE("Intel module timestamp is cleared")
  {
    std::vector<uint8_t> a(64, 0);
    const std::string signature = "k820309";
    std::copy(signature.begin(), signature.end(), a.begin() + 12);
    auto b = a;
    a[48] = 0x87;
    b[48] = 0x88;
    CHECK(fortran::module_data_equivalent(a, b));

    b[60] = 1; // Real difference.
    CHECK(!fortran::module_data_equivalent(a, b));
  }

  SUBCASE("Other formats are compared exactly")
  {
    std::vector<uint8_t> a(64, 0);
    auto b = a;
    b[48] = 1;
    CHECK(!fortran::module_data_equivalent(a, b));
  }
}

TEST_CASE("fortran::language")
{
  CHECK(language_for_file("x.f90", CompilerType::gcc) == "f95");
  CHECK(language_for_file("x.F90", CompilerType::gcc) == "f95-cpp-input");
  CHECK(language_for_file("x.f", CompilerType::gcc) == "f77");
  CHECK(language_for_file("x.F", CompilerType::gcc) == "f77-cpp-input");
  CHECK(fortran::is_fortran_language("f95"));
  CHECK(!fortran::is_fortran_language("c"));
  CHECK(fortran::is_fixed_form_language("f77-cpp-input"));
  CHECK(!fortran::is_fixed_form_language("f95"));
  CHECK(fortran::is_cpp_fortran_language("f95-cpp-input"));
  CHECK(!fortran::is_cpp_fortran_language("f95"));
  CHECK(fortran::is_intrinsic_module("iso_c_binding"));
  CHECK(!fortran::is_intrinsic_module("mpi"));
}

TEST_CASE("core::result::parse_fortran_module_list")
{
  CHECK(core::result::parse_fortran_module_list("a.mod\npar@child.smod\n")
        == Strings{"a.mod", "par@child.smod"});
  CHECK_THROWS(core::result::parse_fortran_module_list("../evil.mod\n"));
  CHECK_THROWS(core::result::parse_fortran_module_list("..\n"));
}

TEST_SUITE_END();
