// A stand-in for DeviceBuildTest (tools/player-kit/android/check-java.sh).
package android.app;

public class ActivityManager {
    public static class MemoryInfo {
        public long totalMem = 12L << 30, availMem = 8L << 30, threshold;
        public boolean lowMemory;
    }
    public static class RunningAppProcessInfo {
        public String processName;
        public int pid;
    }
    public void getMemoryInfo(MemoryInfo m) {}
    public java.util.List<RunningAppProcessInfo> getRunningAppProcesses() { return java.util.List.of(); }
}
