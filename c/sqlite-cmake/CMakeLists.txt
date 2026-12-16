# Stands in for c/sqlite's own CMakeLists.txt when llbuild vendors SQLite, which
# installs a PDB file that CMake rejects for any non-MSVC linker.
cmake_minimum_required(VERSION 3.29)

project(SQLite LANGUAGES C)

set(SQLITE_SOURCE_DIR "" CACHE PATH "Checkout of swift-toolchain-sqlite")

add_library(SQLite3 STATIC
  ${SQLITE_SOURCE_DIR}/Sources/CSQLite/sqlite3.c)
target_include_directories(SQLite3 PUBLIC
  ${SQLITE_SOURCE_DIR}/Sources/CSQLite/include)
target_compile_definitions(SQLite3 PRIVATE
  SQLITE_OMIT_LOAD_EXTENSION)
