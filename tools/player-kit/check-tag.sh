#!/bin/sh
# A release tag's version (vX.Y.Z) must be the one CMakeLists.txt's project() gives, or the download's kit/VERSION
# (from the tag) and what `qilin --version` and the launcher's updater compare (from CMake) would disagree (Toy
# Commander's check):
#   tools/player-kit/check-tag.sh <version>
set -eu
[ $# = 1 ] || { echo "usage: check-tag.sh <version>" >&2; exit 2; }
version=$1
here=$(cd "$(dirname "$0")" && pwd)
cmake_lists="$here/../../CMakeLists.txt"
cmake_version=$(tr -d '\r' < "$cmake_lists" |
    sed -nE 's/^project\(TokyoBusGuideQilinRecomp VERSION ([0-9]+\.[0-9]+\.[0-9]+)[ )].*/\1/p')
[ -n "$cmake_version" ] || { echo "check-tag: no project(TokyoBusGuideQilinRecomp VERSION X.Y.Z ...) in CMakeLists.txt" >&2; exit 1; }
[ "$version" = "$cmake_version" ] || { echo "check-tag: the tag says $version, CMakeLists.txt says $cmake_version" >&2; exit 1; }
echo "check-tag: $version is CMakeLists.txt's"
