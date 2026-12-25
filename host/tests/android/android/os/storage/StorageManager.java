// A stand-in for DeviceBuildTest (tools/player-kit/android/check-java.sh).
package android.os.storage;

public class StorageManager {
    public java.util.UUID getUuidForPath(java.io.File f) throws java.io.IOException { return null; }
    public long getAllocatableBytes(java.util.UUID u) throws java.io.IOException { return 1L << 40; }
    public void allocateBytes(java.util.UUID u, long n) throws java.io.IOException {}
}
