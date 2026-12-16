#!/bin/sh
# Prints the link flags that make main.exe fully static where the C library allows it.
#
# usage: link-flags.sh <ocaml-target>
set -eu

case $1 in
  # Alpine's gcc turns -static into static-pie, which the OCaml runtime crashes under
  *-musl*) echo "(-ccopt -static -ccopt -no-pie)" ;;
  *) echo "()" ;;
esac
