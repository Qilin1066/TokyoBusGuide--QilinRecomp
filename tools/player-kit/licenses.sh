# The licences every download carries (sourced by package.sh, package-linux.sh and package-macos.sh, which add their
# compiler's or MoltenVK's), as Toy Commander's and Ridge Racer 7's: project_licenses <LICENSES folder>, with $root (the source),
# $build (the build folder) and $PACKAGE set; crlf=1 gives the texts Windows line ends.
#   <PACKAGE>/LICENSE.txt     this project (all rights reserved)
#   SDL3/, Dear ImGui/, Vulkan-Headers/, volk/
#                             what the launcher and the game's runtime are built with
#   FreeType/                 built into the runtime (the FreeType Licence, the one of its two licences this project
#                             takes)
#   SMAA/, FidelityFX-FSR/    compiled into the runtime: SMAA's tables and shaders, FSR 1's shaders and constants
#                             (MIT; fetched into $build/third_party by host/host.cmake when CMake configures)
# Each comes from the source CMake fetched (FETCHCONTENT_SOURCE_DIR_<NAME> if the build was given one).
project_licenses() {
    lic=$1
    to_text() { if [ "${crlf:-0}" = 1 ]; then sed 's/$/\r/' "$1"; else cat "$1"; fi; }
    source_of() {  # <FetchContent name, upper case> <its folder in _deps>
        dir=$(sed -n "s/^FETCHCONTENT_SOURCE_DIR_$1:PATH=//p" "$build/CMakeCache.txt")
        [ -n "$dir" ] || dir="$build/_deps/$2"
        printf '%s\n' "$dir"
    }
    mkdir -p "$lic/$PACKAGE" "$lic/SDL3" "$lic/Dear ImGui" "$lic/Vulkan-Headers" "$lic/volk" "$lic/FreeType" "$lic/SMAA" "$lic/FidelityFX-FSR"
    to_text "$build/third_party/smaa/LICENSE.txt" > "$lic/SMAA/LICENSE.txt"
    to_text "$build/third_party/fsr1/LICENSE.txt" > "$lic/FidelityFX-FSR/license.txt"
    to_text "$root/LICENSE" > "$lic/$PACKAGE/LICENSE.txt"
    to_text "$(source_of SDL3 sdl3-src)/LICENSE.txt" > "$lic/SDL3/LICENSE.txt"
    to_text "$(source_of IMGUI imgui-src)/LICENSE.txt" > "$lic/Dear ImGui/LICENSE.txt"
    to_text "$(source_of VULKANHEADERS vulkanheaders-src)/LICENSE.md" > "$lic/Vulkan-Headers/LICENSE.md"
    mkdir -p "$lic/Vulkan-Headers/LICENSES"  # (the texts: LICENSE.md only names them)
    for f in Apache-2.0.txt MIT.txt; do
        to_text "$(source_of VULKANHEADERS vulkanheaders-src)/LICENSES/$f" > "$lic/Vulkan-Headers/LICENSES/$f"
    done
    to_text "$(source_of VOLK volk-src)/LICENSE.md" > "$lic/volk/LICENSE.md"
    freetype=$(source_of FREETYPE freetype-src)
    to_text "$freetype/LICENSE.TXT" > "$lic/FreeType/LICENSE.TXT"
    to_text "$freetype/docs/FTL.TXT" > "$lic/FreeType/FTL.TXT"
    cat > "$lic/FreeType/README.txt.tmp" <<'EOF'
Portions of this software are copyright (C) 2024 The FreeType Project
(https://freetype.org). All rights reserved.

FreeType 2.13.3 is built into kit/lib/libtokyobus_libs.a, unchanged and
with none of its optional parts. It is used
under the FreeType Licence (FTL.TXT; LICENSE.TXT says it may also be had
under the GPL, version 2).
EOF
    to_text "$lic/FreeType/README.txt.tmp" > "$lic/FreeType/README.txt"
    rm "$lic/FreeType/README.txt.tmp"
    for f in "$lic/$PACKAGE/LICENSE.txt" "$lic/SDL3/LICENSE.txt" "$lic/Dear ImGui/LICENSE.txt" "$lic/Vulkan-Headers/LICENSE.md" \
             "$lic/Vulkan-Headers/LICENSES/Apache-2.0.txt" "$lic/Vulkan-Headers/LICENSES/MIT.txt" \
             "$lic/volk/LICENSE.md" "$lic/FreeType/FTL.TXT" "$lic/SMAA/LICENSE.txt" "$lic/FidelityFX-FSR/license.txt"; do
        [ -s "$f" ] || { echo "no licence text: $f" >&2; exit 1; }
    done
}
