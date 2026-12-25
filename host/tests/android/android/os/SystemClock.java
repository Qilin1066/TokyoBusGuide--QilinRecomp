// A stand-in for DeviceBuildTest (tools/player-kit/android/check-java.sh).
package android.os;

public class SystemClock {
    public static long uptimeMillis() { return System.nanoTime() / 1000000; }
}
