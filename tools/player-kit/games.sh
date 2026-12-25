# The games' details for the packaging scripts (sourced), as Toy Commander's games.sh. Everything game-specific in a
# download comes from here: the README templates' @NAME@ places (fill) and kit/game.txt with kit/games/<game>.txt
# (write_game_txt), which is all the launcher knows about the games (tools/player-kit/launcher/ADOPTING.md).
#
# One download carries both games ("Several games in one download"): the recompiler, the compiler and the runtime's
# libraries once, and each game built only when the player has its disc. The launcher's game names, tokyobus1 and
# tokyobus2, are the games' data folders (per-user qilin/tokyobus1 and qilin/tokyobus2), which the games use
# themselves (host/src/paths.cpp, set_app_name): the launcher's remembered disc and build cache sit beside the saves.
game=tokyobus
REPO="Qilin1066/TokyoBusGuide--QilinRecomp"
TITLE="Tokyo Bus Guide"; PACKAGE="TokyoBusGuide--QilinRecomp"
FULL_TITLE="Tokyo Bus Guide and Tokyo Bus Guide 2"
STUDIO="Fortyfive / D3 Publisher (SuperLite 2000), PlayStation 2, 2001 and 2003"
RELEASE="the Japanese discs: SuperLite 2000 Vol. 5, Tokyo Bus Guide (SLPM-65032, version 1.04), and SuperLite 2000 Vol. 41, Tokyo Bus Guide 2 (SLPM-65982, version 1.02)"
BOOT="SLPM_650.32 or SLPM_659.82"
# The oldest macOS the download is for, which README-macos.txt.in names and Finder checks (Info.plist): that of the
# command line tools the game is compiled with (Xcode 16's). check-macos.sh sees that no part needs a newer one.
MACOS_MINIMUM=14.5
# The games, in the launcher's order: name, title, executable (no .exe), identify's build name, product, version, boot file.
GAMES="tokyobus1 tokyobus2"
game_details() {
    case "$1" in
    tokyobus1) G_TITLE="Tokyo Bus Guide"; G_EXE="tokyobus_tbg1"; G_BUILD="Tokyo Bus Guide (Japan)"; G_PRODUCT="SLPM-65032"
               G_VERSION="1.04"; G_BOOT="SLPM_650.32" ;;
    tokyobus2) G_TITLE="Tokyo Bus Guide 2"; G_EXE="tokyobus_tbg2"; G_BUILD="Tokyo Bus Guide 2 (Japan)"; G_PRODUCT="SLPM-65982"
               G_VERSION="1.02"; G_BOOT="SLPM_659.82" ;;
    *) echo "unknown game '$1' (tokyobus1 or tokyobus2)" >&2; exit 2 ;;
    esac
}
# What one compile needs at its peak (game.txt's compile_memory_mb), about twice the most measured: clang -O2 with the
# kit's flags (zig's, x86-64 Windows) peaked at 236-238 MB on the largest lifted EE files (tbg1's ee_006.cpp, tbg2's
# ee_021.cpp) and 287 MB on the largest VU program (tbg1's vu1_bbc580c3cfefb36d.cpp). The 1200 taken before (Toy
# Commander's default) held a computer with little memory free to a third of the compiles it could run at once.
COMPILE_MEMORY_MB=600
# Fills a template's @NAME@ places with the download's details.
# A value as sed's replacement text: a '\', an '&' (sed's whole match) or a '|' (the delimiter) is put in as it is.
sed_text() { printf '%s\n' "$1" | sed -e 's/[\\&|]/\\&/g'; }
fill() {
    sed -e "s|@GAME@|$(sed_text "$game")|g" -e "s|@FULL_TITLE@|$(sed_text "$FULL_TITLE")|g" -e "s|@TITLE@|$(sed_text "$TITLE")|g" \
        -e "s|@PACKAGE@|$(sed_text "$PACKAGE")|g" -e "s|@BOOT@|$(sed_text "$BOOT")|g" -e "s|@RELEASE@|$(sed_text "$RELEASE")|g" \
        -e "s|@STUDIO@|$(sed_text "$STUDIO")|g" -e "s|@REPO@|$(sed_text "$REPO")|g" \
        -e "s|@MACOS_MINIMUM@|$MACOS_MINIMUM|g" \
        -e "s|@COMPILE_MEMORY_MB@|$COMPILE_MEMORY_MB|g" "$1"
}
# Writes kit/game.txt (the download's, with what the games share) and kit/games/<game>.txt (each game's own), one
# name=value a line:
#   write_game_txt <kit folder> <exe suffix: .exe or empty> <compiler> [<compiler_args>]
# with Windows line ends where GAME_TXT_CRLF=1. Every key is written, the launcher's defaults too, so the files say
# the whole story: the games' names, the disc each builds from (a .iso; identify tells them apart by SYSTEM.CNF's
# BOOT2 file, SLPM_650.32 or SLPM_659.82, and checks the boot ELF's SHA-256: recomp/src/identify.cpp, part B), how it
# is recompiled (qilin lift: the EE's code; qilin vu: the VU microprograms), what a compile needs, how the game starts
# (tokyobus_tbgN <disc.iso>), and where releases are published (tags vX.Y.Z).
write_game_txt() {
    kit=$1
    crlf() { if [ "${GAME_TXT_CRLF:-0}" = 1 ]; then sed 's/$/\r/'; else cat; fi; }
    {
        printf 'game=%s\ntitle=%s\n' "$game" "$TITLE"
        printf 'games=%s\n' "$(echo "$GAMES" | sed 's/ /; /g')"
        printf 'release=%s\n' "$RELEASE"
        printf 'package=%s\nrepo=%s\nrelease_tag_prefix=v\nrelease_asset_prefix=%s-\n' "$PACKAGE" "$REPO" "$PACKAGE"
        printf 'input=file\ninput_extensions=iso,bin,cue\ninput_noun=disc\n'
        printf "input_hint=Choose the .iso, raw .bin or single-track .cue of your Tokyo Bus Guide or Tokyo Bus Guide 2 disc.\n"
        printf 'identify={qilin} identify {input} --json --build {game:build}\n'
        printf 'step.1={qilin} lift {input} --out {gen}\n'
        printf 'step.2={qilin} vu {input} --out {gen}\n'
        printf 'compile_memory_mb=%s\nbuild_space_mb=2048\ncache_mb=2048\nrun_args={input}\n' "$COMPILE_MEMORY_MB"
        printf 'data_folder=user\n'
        printf 'crash_report=1\ncrash_captures=captures\n'
        printf 'old_files=\nold_input_file=\n'
        printf 'compiler=%s\n' "$3"
        if [ -n "${4:-}" ]; then printf 'compiler_args=%s\n' "$4"; fi
    } | crlf > "$kit/game.txt"
    mkdir -p "$kit/games"
    for g in $GAMES; do
        game_details "$g"
        {
            printf 'title=%s\nexe=%s%s\nboot=%s\n' "$G_TITLE" "$G_EXE" "$2" "$G_BOOT"
            printf 'build=%s\nproduct=%s\ndisc_version=%s\n' "$G_BUILD" "$G_PRODUCT" "$G_VERSION"
            printf 'ios_settings=QILIN_GAME=%s "QILIN_DISPLAY_NAME=%s" PRODUCT_NAME=%s\n' "$g" "$G_TITLE" "$g"
        } | crlf > "$kit/games/$g.txt"
    done
}
