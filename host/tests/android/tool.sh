#!/bin/sh
# The stand-in for the Android app's lifter, compiler and linker (DeviceBuildTest): it notes each start in
# $HOME/calls and writes what the step would. $HOME/fail holds "<step> <times> <exit code>": that step's first starts
# leave half a file and end with the code (lift's under a name the whole ones don't take).
step=$1; out=; last=
[ "$step" != identify ] || exit 0  # (the disc is the right one; started with the caller's own $HOME)
for word; do
    case $last in -o|--out) out=$word ;; esac
    last=$word
done
echo "$step" >> "$HOME/calls"
if [ -f "$HOME/fail" ]; then
    read -r failing times code < "$HOME/fail"
    if [ "$failing" = "$step" ] && [ "$(grep -cx "$step" "$HOME/calls")" -le "$times" ]; then
        case $step in
        lift) echo half > "$out/half.cpp" ;;
        armlift|vu) echo half > "$out/$step.cpp" ;;
        esac
        exit "$code"
    fi
fi
case $step in
lift) for i in 0 1 2; do echo "// $i" > "$out/part$i.cpp"; done ;;
armlift|vu) echo "// $step" > "$out/$step.cpp" ;;
clang) echo object > "$out" ;;
ld.lld) echo "a library that is long enough to be cut short" > "$out" ;;
esac
