#!/bin/sh
# Builds libllbuild and its dependencies as static archives with the C
# compiler OCaml was configured with, then merges them into one archive and
# copies the patched public headers next to it.
#
# usage: build-llbuild.sh <c-compiler> <system> <architecture> <output-archive>
#
# Expects llbuild/, sqlite/, sqlite-cmake/ and patches/ in the current
# directory, as dune lays them out.
set -eu

c_compiler_command=$1
system=$2
architecture=$3
output_archive=$4

work_directory=llbuild-work
source_directory=$work_directory/source
build_directory=$work_directory/build

c_compiler=${c_compiler_command%% *}
compiler_flags=
case $c_compiler_command in
  *" "*) compiler_flags=${c_compiler_command#* } ;;
esac

cxx_compiler_for() {
  directory=$(dirname "$1")
  name=$(basename "$1")
  case $name in
    *clang*) name=$(printf '%s' "$name" | sed 's/clang/clang++/') ;;
    *gcc*) name=$(printf '%s' "$name" | sed 's/gcc/g++/') ;;
    cc | *-cc) name=${name%cc}c++ ;;
    *)
      echo "build-llbuild.sh: no known C++ compiler for $1" >&2
      exit 1
      ;;
  esac
  case $1 in
    */*) printf '%s/%s\n' "$directory" "$name" ;;
    *) printf '%s\n' "$name" ;;
  esac
}

# on Windows cmake is either Cygwin's, which reads Cygwin paths, or a native program, which cannot
cmake_path() {
  if cmake -E md5sum "$PWD/$(basename "$0")" >/dev/null 2>&1; then
    printf '%s\n' "$1"
  else
    cygpath -m "$1"
  fi
}

job_count() {
  if [ -n "${CMAKE_BUILD_PARALLEL_LEVEL:-}" ]; then
    printf '%s\n' "$CMAKE_BUILD_PARALLEL_LEVEL"
  elif [ -n "${NUMBER_OF_PROCESSORS:-}" ]; then
    printf '%s\n' "$NUMBER_OF_PROCESSORS"
  else
    getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2
  fi
}

copy_and_patch_sources() {
  rm -rf "$work_directory"
  mkdir -p "$work_directory"
  cp -R llbuild "$source_directory"
  # a Windows checkout with core.autocrlf would otherwise reject every patch
  for patched_file in $(sed -n 's|^+++ b/||p' patches/*.patch); do
    tr -d '\r' < "$source_directory/$patched_file" > "$source_directory/$patched_file.lf"
    mv "$source_directory/$patched_file.lf" "$source_directory/$patched_file"
  done
  patch_program=patch
  # strawberry perl's patch 2.5.9 precedes cygwin's on windows runners and cannot apply these
  if [ -x /usr/bin/patch ]; then
    patch_program=/usr/bin/patch
  fi
  for patch_file in patches/*.patch; do
    "$patch_program" -p1 -d "$source_directory" < "$patch_file"
  done
}

configure() {
  set -- \
    -S "$source_directory" \
    -B "$build_directory" \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_TESTING=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    "-DCMAKE_C_COMPILER=$c_compiler" \
    "-DCMAKE_CXX_COMPILER=$(cxx_compiler_for "$c_compiler")" \
    "-DCMAKE_C_FLAGS=-w $compiler_flags" \
    "-DCMAKE_CXX_FLAGS=-w $compiler_flags -DLLBUILD_NO_TERMINFO -D_Nonnull= -D_Nullable=" \
    -DCMAKE_DISABLE_FIND_PACKAGE_SQLite3=ON \
    -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
    "-DFETCHCONTENT_SOURCE_DIR_SQLITE=$(cmake_path "$PWD/sqlite-cmake")" \
    "-DSQLITE_SOURCE_DIR=$(cmake_path "$PWD/sqlite")"
  case $system in
    macosx)
      case $architecture in
        amd64) set -- "$@" -DCMAKE_OSX_ARCHITECTURES=x86_64 ;;
        arm64) set -- "$@" -DCMAKE_OSX_ARCHITECTURES=arm64 ;;
      esac
      ;;
    mingw64) set -- "$@" -DCMAKE_SYSTEM_NAME=Windows ;;
  esac
  if command -v ninja >/dev/null 2>&1; then
    set -- "$@" -G Ninja
  else
    set -- "$@" -G "Unix Makefiles"
  fi
  cmake "$@"
}

build() {
  # ninja resolves the llbuild target name to the llbuild-tool executable
  if [ -f "$build_directory/build.ninja" ]; then
    target=lib/libllbuild.a
  else
    target=llbuild
  fi
  cmake --build "$build_directory" --target "$target" --parallel "$(job_count)"
}

merge_archives() {
  library_directory=$build_directory/lib
  archives=
  for library in llbuild llbuildCore llbuildBuildSystem llbuildBasic llbuildNinja llvmSupport llvmDemangle SQLite3; do
    archives="$archives $library_directory/lib$library.a"
  done
  rm -f "$output_archive"
  if [ "$system" = macosx ]; then
    libtool -static -o "$output_archive" $archives
  else
    archiver=$(sed -n 's/^CMAKE_AR:FILEPATH=//p' "$build_directory/CMakeCache.txt" | tr -d '\r')
    {
      printf 'CREATE %s\n' "$output_archive"
      for archive in $archives; do
        printf 'ADDLIB %s\n' "$archive"
      done
      printf 'SAVE\nEND\n'
    } | "$archiver" -M
  fi
}

copy_public_headers() {
  for header in llbuild llbuild-defines core buildsystem db buildkey buildvalue ninja; do
    cp "$source_directory/products/libllbuild/include/llbuild/$header.h" .
  done
}

copy_and_patch_sources
configure
build
merge_archives
copy_public_headers
