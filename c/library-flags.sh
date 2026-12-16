#!/bin/sh
# Prints the C library flags a program linking libllbuild_combined.a needs.
#
# usage: library-flags.sh <system> <static-cxx-runtime>
set -eu

system=$1
static_cxx_runtime=$2

case $system in
  macosx)
    echo "(-lc++)"
    ;;
  mingw64)
    echo "(-l:libstdc++.a -l:libpthread.a -lshlwapi -lpsapi -lshell32 -ladvapi32 -lole32 -luuid)"
    ;;
  *)
    if [ "$static_cxx_runtime" = true ]; then
      echo "(-l:libstdc++.a -static-libgcc -lpthread -ldl)"
    else
      echo "(-lstdc++ -lpthread -ldl)"
    fi
    ;;
esac
