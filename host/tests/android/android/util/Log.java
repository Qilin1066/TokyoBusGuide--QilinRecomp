// A stand-in for DeviceBuildTest (tools/player-kit/android/check-java.sh).
package android.util;

public class Log {
    public static int w(String tag, String text, Throwable e) {
        System.out.println(text + ": " + e);
        return 0;
    }
}
