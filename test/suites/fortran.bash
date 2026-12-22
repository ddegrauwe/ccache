# Fortran support: module files (.mod/.smod) produced by a compilation are
# cached and restored, and module files read via USE/SUBMODULE as well as files
# read via Fortran INCLUDE lines are part of the hash.

SUITE_fortran_PROBE() {
    FORTRAN_COMPILER="${FC:-gfortran}"
    if ! command -v "$FORTRAN_COMPILER" >/dev/null 2>&1; then
        echo "Fortran compiler $FORTRAN_COMPILER not found"
    fi
}

SUITE_fortran_SETUP() {
    FORTRAN_COMPILER="${FC:-gfortran}"
    CCACHE_FC="$CCACHE $FORTRAN_COMPILER"
    if [ "$DIRECT" = 1 ]; then
        unset CCACHE_NODIRECT
    fi
    mkdir mods inc

    cat <<'EOF' >mod_a.f90
module a
  implicit none
  integer, parameter :: na = 3 ! The answer.
contains
  subroutine hello()
    print *, 'hello', na
  end subroutine
end module a
EOF

    cat <<'EOF' >main.F90
program main
#ifdef WITH_A
  use a, only: &
     hello
#endif
  use, intrinsic :: iso_fortran_env
  implicit none
  include 'consts.inc'
  call hello()
end program
EOF

    cat <<'EOF' >inc/consts.inc
  integer, parameter :: n = 1
EOF

    cat <<'EOF' >parent.f90
module par
  interface
    module subroutine sub1()
    end subroutine
  end interface
end module par
EOF

    cat <<'EOF' >child.f90
submodule (par) child
contains
  module procedure sub1
  end procedure
end submodule child
EOF

    cat <<'EOF' >mod_sub.f90
module ms
  implicit none
  interface
    module subroutine ms_sub(x)
      integer, intent(out) :: x
    end subroutine
  end interface
end module ms

submodule (ms) ms_impl
  implicit none
  interface
    module subroutine ms_helper(x)
      integer, intent(out) :: x
    end subroutine
  end interface
contains
  module procedure ms_sub
    call ms_helper(x)
  end procedure
end submodule ms_impl

submodule (ms:ms_impl) ms_deep
  implicit none
contains
  module procedure ms_helper
    x = 42
  end procedure
end submodule ms_deep
EOF

    cat <<'EOF' >use_ms.f90
program use_ms
  use ms
  implicit none
  integer :: x
  call ms_sub(x)
  print *, x
end program
EOF

    cat <<'EOF' >fixed.f
      PROGRAM FIXED
      USE A
C     USE NOT_A_MODULE
      CALL HELLO()
      END
EOF

    backdate *.f90 *.F90 *.f inc/consts.inc
}

fortran_tests() {
    # -------------------------------------------------------------------------
    TEST "Module file is cached and restored"

    $CCACHE_FC -c -Jmods mod_a.f90 -o mod_a.o
    expect_stat cache_miss 1
    expect_exists mods/a.mod
    cp mods/a.mod a.mod.orig

    rm mod_a.o mods/a.mod
    $CCACHE_FC -c -Jmods mod_a.f90 -o mod_a.o
    expect_stat cache_miss 1
    expect_stat preprocessed_cache_hit $((1 - DIRECT))
    expect_stat direct_cache_hit $DIRECT
    expect_exists mod_a.o
    expect_equal_content mods/a.mod a.mod.orig

    # -------------------------------------------------------------------------
    TEST "Up-to-date module file is not rewritten on a hit"

    $CCACHE_FC -c -Jmods mod_a.f90 -o mod_a.o
    backdate mods/a.mod
    touch reference

    $CCACHE_FC -c -Jmods mod_a.f90 -o mod_a.o
    expect_stat cache_miss 1
    if [ ! mods/a.mod -ot reference ]; then
        test_failed "mods/a.mod was rewritten"
    fi

    # -------------------------------------------------------------------------
    TEST "Change of used module invalidates the result"

    $CCACHE_FC -c -Jmods mod_a.f90 -o mod_a.o
    $CCACHE_FC -c -DWITH_A -Jmods -Iinc main.F90 -o main.o
    expect_stat cache_miss 2

    $CCACHE_FC -c -DWITH_A -Jmods -Iinc main.F90 -o main.o
    expect_stat cache_miss 2

    sed_in_place 's/na = 3/na = 4/' mod_a.f90
    backdate mod_a.f90
    $CCACHE_FC -c -Jmods mod_a.f90 -o mod_a.o
    expect_stat cache_miss 3

    $CCACHE_FC -c -DWITH_A -Jmods -Iinc main.F90 -o main.o
    expect_stat cache_miss 4

    # -------------------------------------------------------------------------
    TEST "Comment change in module source keeps users cached"

    $CCACHE_FC -c -Jmods mod_a.f90 -o mod_a.o
    $CCACHE_FC -c -DWITH_A -Jmods -Iinc main.F90 -o main.o
    expect_stat cache_miss 2

    sed_in_place 's/The answer/Still the answer/' mod_a.f90
    backdate mod_a.f90
    $CCACHE_FC -c -Jmods mod_a.f90 -o mod_a.o
    expect_stat cache_miss 3

    $CCACHE_FC -c -DWITH_A -Jmods -Iinc main.F90 -o main.o
    expect_stat cache_miss 3

    # -------------------------------------------------------------------------
    TEST "Change of Fortran INCLUDE file invalidates the result"

    $CCACHE_FC -c -Iinc main.F90 -o main.o
    expect_stat cache_miss 1

    $CCACHE_FC -c -Iinc main.F90 -o main.o
    expect_stat cache_miss 1

    echo '  integer, parameter :: m = 2' >>inc/consts.inc
    backdate inc/consts.inc
    $CCACHE_FC -c -Iinc main.F90 -o main.o
    expect_stat cache_miss 2

    # -------------------------------------------------------------------------
    TEST "USE inside inactive #ifdef is ignored"

    # No a.mod exists, but the USE statement is not active.
    $CCACHE_FC -c -Jmods -Iinc main.F90 -o main.o
    expect_stat cache_miss 1
    expect_stat could_not_find_fortran_dependency 0

    # -------------------------------------------------------------------------
    TEST "Missing module is uncacheable"

    $CCACHE_FC -c -DWITH_A -Jmods -Iinc main.F90 -o main.o 2>/dev/null
    expect_stat could_not_find_fortran_dependency 1
    expect_stat cache_miss 0

    # -------------------------------------------------------------------------
    TEST "Submodule file is cached and restored"

    $CCACHE_FC -c -Jmods parent.f90 -o parent.o
    $CCACHE_FC -c -Jmods child.f90 -o child.o
    expect_stat cache_miss 2
    expect_exists "mods/par@child.smod"
    cp "mods/par@child.smod" child.smod.orig

    rm "mods/par@child.smod" child.o
    $CCACHE_FC -c -Jmods child.f90 -o child.o
    expect_stat cache_miss 2
    expect_equal_content "mods/par@child.smod" child.smod.orig

    # -------------------------------------------------------------------------
    TEST "Module and submodule in the same source file"

    $CCACHE_FC -c -Jmods mod_sub.f90 -o mod_sub.o
    expect_stat could_not_find_fortran_dependency 0
    expect_stat cache_miss 1
    expect_exists mods/ms.mod
    expect_exists "mods/ms@ms_impl.smod"
    expect_exists "mods/ms@ms_deep.smod"
    mkdir mods.orig
    cp mods/* mods.orig/

    # Module files written by the source itself are not inputs, so the result
    # is also found when they are still present from the previous compilation.
    $CCACHE_FC -c -Jmods mod_sub.f90 -o mod_sub.o
    expect_stat cache_miss 1
    expect_stat preprocessed_cache_hit $((1 - DIRECT))
    expect_stat direct_cache_hit $DIRECT

    rm mod_sub.o mods/*
    $CCACHE_FC -c -Jmods mod_sub.f90 -o mod_sub.o
    expect_stat cache_miss 1
    expect_exists mod_sub.o
    for f in mods.orig/*; do
        expect_equal_content "mods/${f#mods.orig/}" "$f"
    done

    $CCACHE_FC -c -Jmods use_ms.f90 -o use_ms.o
    $CCACHE_FC -c -Jmods use_ms.f90 -o use_ms.o
    expect_stat could_not_find_fortran_dependency 0
    expect_stat cache_miss 2

    # -------------------------------------------------------------------------
    TEST "INCLUDE file next to the source is hashed relative to base_dir"

    # The directory of the source file comes from the (absolute) preprocessor
    # line markers, but must not make the result depend on the location of the
    # tree.
    mkdir -p dir1/src dir1/build
    cat <<'EOF' >dir1/src/inc_user.F90
program inc_user
  implicit none
  include 'local.inc'
  print *, nloc
end program
EOF
    echo '  integer, parameter :: nloc = 7' >dir1/src/local.inc
    backdate dir1/src/inc_user.F90 dir1/src/local.inc
    cp -pr dir1 dir2

    # Like CMake's Ninja generator: preprocess with absolute paths outside of
    # ccache, then compile the preprocessed file via ccache.
    fortran_compile_pp() {
        local top="$(dirname "$PWD")"
        $FORTRAN_COMPILER -cpp -E -I"$top/src" "$top/src/inc_user.F90" -o inc_user.F90-pp.f90
        backdate inc_user.F90-pp.f90
        CCACHE_BASEDIR="$top" $CCACHE_FC -I"$top/src" -fpreprocessed -c inc_user.F90-pp.f90 -o inc_user.o
    }

    cd dir1/build
    fortran_compile_pp
    expect_stat could_not_find_fortran_dependency 0
    expect_stat cache_miss 1
    cd ../../dir2/build
    fortran_compile_pp
    expect_stat cache_miss 1
    # The absolute line markers in the preprocessed file prevent a direct mode
    # hit, but the preprocessor mode (which rewrites them) must hit.
    expect_stat preprocessed_cache_hit 1

    echo '  integer, parameter :: nloc = 8' >../src/local.inc
    backdate ../src/local.inc
    fortran_compile_pp
    expect_stat cache_miss 2
    cd ../..

    # -------------------------------------------------------------------------
    TEST "Fixed form source"

    $CCACHE_FC -c -Jmods mod_a.f90 -o mod_a.o
    $CCACHE_FC -c -Jmods fixed.f -o fixed.o
    expect_stat cache_miss 2
    expect_stat could_not_find_fortran_dependency 0

    $CCACHE_FC -c -Jmods fixed.f -o fixed.o
    expect_stat cache_miss 2
}

SUITE_fortran() {
    DIRECT=0
    fortran_tests

    DIRECT=1
    fortran_tests
}
