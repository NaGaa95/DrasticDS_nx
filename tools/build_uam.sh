#!/usr/bin/env bash
# Builds uam, the shader compiler, for this PC: build_uam.sh <patched sources> <build folder>
set -euo pipefail

SOURCE="$1"
BUILD="$2"

# MSYS2's native programs need Windows paths.
native() {
  if command -v cygpath >/dev/null; then cygpath -m "$1"; else printf '%s\n' "$1"; fi
}
# Not from PATH: the gcc of MSYS2's own environment can't build uam.
compiler() {
  local folder name
  for folder in /clangarm64/bin /ucrt64/bin /mingw64/bin /usr/local/bin /usr/bin; do
    for name in "$@"; do
      if [[ -x "$folder/$name" ]]; then
        native "$folder/$name"
        return
      fi
    done
  done
  echo "No C++ compiler was found to build uam." >&2
  return 1
}

if [[ ! -f "$BUILD/build.ninja" ]]; then
  # Its meson.build compares Mako's version with distutils, which Python 3.12 dropped.
  mkdir -p "$BUILD/python/distutils"
  : > "$BUILD/python/distutils/__init__.py"
  cat > "$BUILD/python/distutils/version.py" <<'PYTHON'
class StrictVersion:
    def __init__(self, version):
        self.version = tuple(int(part) for part in version.split(".")[:3] if part.isdigit())

    def __gt__(self, other):
        return self.version > other.version
PYTHON
  CC=$(compiler clang cc gcc)
  CXX=$(compiler clang++ c++ g++)
  PYTHONPATH=$(native "$BUILD/python")
  export CC CXX PYTHONPATH
  meson setup --buildtype=release "$(native "$BUILD")" "$(native "$SOURCE")"
fi
ninja -C "$BUILD"
