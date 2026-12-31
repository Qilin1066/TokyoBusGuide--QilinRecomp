#!/bin/sh
# Compiles the APK's Java against the Android platform and runs its plain-Java
# tests (test/) on this computer's JDK, no device needed:
#   tools/player-kit/android/check-java.sh
# Needs javac and java (JDK 17) on PATH, or JAVA_HOME set, and ANDROID_HOME
# with platforms;android-35. The SDL activity and gradle's BuildConfig and R, which
# the APK gets from its build, are stood in for here. Then the app's own build with
# stand-ins for Android and the lifter, compiler and linker (build-test/, host/tests/android).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
jar="${ANDROID_HOME:?set ANDROID_HOME to the Android SDK}/platforms/android-35/android.jar"
[ -f "$jar" ] || { echo "check-java: no $jar (sdkmanager 'platforms;android-35')" >&2; exit 2; }
bin=${JAVA_HOME:+$JAVA_HOME/bin/}
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
mkdir -p "$scratch/stubs/org/libsdl/app" "$scratch/stubs/io/github/qilin1066/tokyobus" "$scratch/out"
cat > "$scratch/stubs/org/libsdl/app/SDLActivity.java" <<'JAVA'
package org.libsdl.app;
public class SDLActivity extends android.app.Activity {
    public void loadLibraries() {}
    protected String getMainSharedObject() { return ""; }
    protected String[] getArguments() { return new String[0]; }
    public static boolean mBrokenLibraries, mIsResumedCalled;
    public static native void nativeFocusChanged(boolean hasFocus);
    protected static Thread mSDLThread;
    protected static android.view.SurfaceView mSurface;
    protected boolean onUnhandledMessage(int command, Object value) { return false; }
    public static native void nativeSetScreenResolution(int width, int height, int deviceWidth, int deviceHeight, float density, float rate);
    public static native void onNativeResize();
    public static native void nativeSetenv(String name, String value);
    public static native void nativeSendQuit();
}
JAVA
printf 'package io.github.qilin1066.tokyobus;\npublic final class BuildConfig { public static final boolean DEBUG = false; }\n' \
    > "$scratch/stubs/io/github/qilin1066/tokyobus/BuildConfig.java"
raw="$(for file in "$here"/app/src/main/res/raw/*.txt; do
    [ ! -e "$file" ] || printf ' public static final int %s = 1;' "$(basename "$file" .txt)"
done)"
printf 'package io.github.qilin1066.tokyobus;\npublic final class R { public static final class string { public static final int app_name = 1; }\n public static final class raw {%s } }\n' "$raw" \
    > "$scratch/stubs/io/github/qilin1066/tokyobus/R.java"
# Every source (so the launcher's own compile errors show here too), with warnings as errors.
# (Compiled against Android 15's platform, Path.of passes and then isn't there on Android 13: File.toPath is.)
if grep -rn 'Path\.of(' "$here/app/src/main/java"; then echo "check-java: Path.of is Android 14's, and the app runs on 13" >&2; exit 1; fi
cd "$here"  # (names relative to it: the repository's own path may have a space)
# shellcheck disable=SC2046
"${bin}javac" -Xlint:all -Werror --release 17 -encoding UTF-8 -cp "$jar" -d "$scratch/out" \
    $(cd "$here" && find "$scratch/stubs" app/src/main/java test -name '*.java')
classes="$scratch/out:$jar"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) classes="$(cygpath -m "$scratch/out");$(cygpath -m "$jar")" ;; esac  # Git Bash: a Windows java
"${bin}java" -cp "$classes" io.github.qilin1066.tokyobus.WorkTest
"${bin}java" -cp "$classes" io.github.qilin1066.tokyobus.LostSourceTest
"${bin}java" -cp "$classes" io.github.qilin1066.tokyobus.TurnipArchiveTest
"${bin}java" -cp "$classes" io.github.qilin1066.tokyobus.TurnipStartupTest
"${bin}java" -cp "$classes" io.github.qilin1066.tokyobus.GameFocusTest
"${bin}java" -cp "$classes" io.github.qilin1066.tokyobus.VulkanSupportTest
"${bin}java" -cp "$classes" io.github.qilin1066.tokyobus.SaveBackupTest "$(cd "$scratch" && { pwd -W 2>/dev/null || pwd; })/saves"
mkdir -p "$scratch/objects"
"${bin}java" -cp "$classes" io.github.qilin1066.tokyobus.ObjectCacheTest "$(cd "$scratch/objects" && { pwd -W 2>/dev/null || pwd; })"
mkdir -p "$scratch/build-out" "$scratch/phones"
"${bin}javac" -Xlint:all,-path,-auxiliaryclass -Werror -implicit:class --release 17 -encoding UTF-8 -d "$scratch/build-out" -sourcepath "app/src/main/java" \
    $(find ../../../host/tests/android build-test -name '*.java')
native() { if command -v cygpath > /dev/null; then cygpath -m "$1"; else printf '%s\n' "$1"; fi; }
program=$here/../../../host/tests/android/tool.sh
# (Windows starts no script by itself: QILIN_TEST_PROGRAM names a program that runs tool.sh there.)
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) program=${QILIN_TEST_PROGRAM:-} ;; esac
if [ -n "$program" ]; then
    "${bin}java" -Dqilin.pause=10 -cp "$(native "$scratch/build-out")" io.github.qilin1066.tokyobus.DeviceBuildTest \
        "$(native "$scratch/phones")" "$(native "$program")"
else
    echo "DeviceBuildTest: only compiled here (QILIN_TEST_PROGRAM isn't set)"
fi
