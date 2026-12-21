# Common compiler and publication steps for the FSR and SMAA generators.

shader_start() {
    if [ -e "$out" ] && [ ! -f "$out" ]; then
        printf '%s: expected a regular file at %s\n' "$0" "$out" >&2
        return 1
    fi
    tmp=$(mktemp -d "${out}.tmp.XXXXXXXX")
    trap 'rm -f "$tmp/shader.spv" "$tmp/bytes" "$tmp/out.inc"; rmdir "$tmp"' 0
    trap 'exit 1' HUP INT TERM
}

shader_compile() {
    rm -f "$tmp/shader.spv"
    if ! log=$("${GLSLANG_VALIDATOR:-glslangValidator}" "$@" -o "$tmp/shader.spv" 2>&1); then
        printf '%s\n' "$log" >&2
        return 1
    fi
    if [ ! -s "$tmp/shader.spv" ]; then
        printf '%s: compiler produced no SPIR-V output\n' "$0" >&2
        return 1
    fi
    "${SPIRV_VAL:-spirv-val}" --target-env vulkan1.3 "$tmp/shader.spv"
}

shader_words() {
    LC_ALL=C od -An -v -tx1 "$tmp/shader.spv" > "$tmp/bytes" || return 1
    awk '
        {
            for (i = 1; i <= NF; ++i) {
                bytes[n % 4] = $i
                ++n
                if (n % 4 == 0) {
                    if (n % 16 == 4) printf "   "
                    printf " 0x%s%s%s%s,", bytes[3], bytes[2], bytes[1], bytes[0]
                    if (n % 16 == 0) printf "\n"
                }
            }
        }
        END {
            if (n == 0 || n % 4 != 0) exit 1
            if (n % 16 != 0) printf "\n"
        }
    ' "$tmp/bytes"
}

shader_publish() {
    if [ -e "$out" ] && [ ! -f "$out" ]; then return 1; fi
    if [ -f "$out" ] && cmp -s "$tmp/out.inc" "$out"; then return 0; fi
    mv -f "$tmp/out.inc" "$out"
}
