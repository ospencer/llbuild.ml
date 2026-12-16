#!/bin/sh
# Fails unless an executable only depends on the libraries a static build allows.
#
# usage: check-linkage.sh <mode> <executable>
#
# modes:
#   fully-static        ELF with no interpreter and no shared libraries (musl)
#   static-cxx-runtime  ELF that does not load libstdc++ or libgcc_s (glibc)
#   system-libraries    Mach-O linking only macOS libraries, or PE importing
#                       only DLLs that ship with Windows
set -eu

mode=$1
executable=$2

fail() {
  echo "check-linkage.sh: $executable: $1" >&2
  exit 1
}

needed_libraries() {
  readelf -d "$executable" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'
}

check_fully_static() {
  if readelf -l "$executable" | grep -q INTERP; then
    fail "has a dynamic loader"
  fi
  if [ -n "$(needed_libraries)" ]; then
    fail "loads shared libraries: $(needed_libraries | tr '\n' ' ')"
  fi
}

check_static_cxx_runtime() {
  ldd "$executable"
  if needed_libraries | grep -E '^(libstdc\+\+|libgcc_s)'; then
    fail "loads the C++ runtime dynamically"
  fi
}

check_macos_libraries() {
  otool -L "$executable"
  if otool -L "$executable" | tail -n +2 | grep -v -E '^[[:space:]]*/(usr/lib|System/Library)/'; then
    fail "links libraries that are not part of macOS"
  fi
}

check_windows_dlls() {
  system_directory=$(cygpath -u "${SYSTEMROOT:-C:\\Windows}")/System32
  objdump=objdump
  if ! command -v objdump >/dev/null 2>&1; then
    objdump=x86_64-w64-mingw32-objdump
  fi
  dlls=$("$objdump" -p "$executable" | sed -n 's/^[[:space:]]*DLL Name: //p' | tr -d '\r')
  printf '%s\n' "$dlls"
  for dll in $dlls; do
    case $dll in
      api-ms-win-* | ext-ms-win-*) continue ;;
    esac
    if [ ! -f "$system_directory/$dll" ]; then
      fail "imports $dll, which is not part of Windows"
    fi
  done
}

case $mode in
  fully-static) check_fully_static ;;
  static-cxx-runtime) check_static_cxx_runtime ;;
  system-libraries)
    case $(uname -s) in
      Darwin) check_macos_libraries ;;
      CYGWIN* | MINGW* | MSYS*) check_windows_dlls ;;
      *) fail "system-libraries is only for macOS and Windows" ;;
    esac
    ;;
  *) fail "unknown mode $mode" ;;
esac

echo "$executable: $mode linkage ok"
