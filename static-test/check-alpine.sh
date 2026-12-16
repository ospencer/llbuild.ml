#!/bin/sh
# Runs inside the image from Containerfile.alpine with the repository at /src,
# without network access, so the build has to work offline.
set -eu

mkdir -p ~/src
tar -C /src --exclude=./_build --exclude=./_esy --exclude=./.git -cf - . | tar -C ~/src -xf -
cd ~/src

opam pin add -yn --kind=path libllbuild .
opam install -y libllbuild
opam exec -- dune build --root . static-test/main.exe
file _build/default/static-test/main.exe
sh static-test/check-linkage.sh fully-static _build/default/static-test/main.exe
_build/default/static-test/main.exe
opam exec -- dune test --root . --force
sh static-test/check-linkage.sh fully-static _build/default/test/test_llbuild.exe
