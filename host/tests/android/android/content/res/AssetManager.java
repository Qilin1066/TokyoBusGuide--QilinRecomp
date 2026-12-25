// A stand-in for DeviceBuildTest (tools/player-kit/android/check-java.sh).
package android.content.res;

public class AssetManager {
    public java.io.File from;
    public java.io.InputStream open(String name) throws java.io.IOException {
        return new java.io.FileInputStream(new java.io.File(from, name));
    }
}
