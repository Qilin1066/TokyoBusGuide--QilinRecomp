// A stand-in for DeviceBuildTest (tools/player-kit/android/check-java.sh).
package android.content;

import java.io.File;

// An installed app in the folder `home`: lib/ (its programs), base.apk, device-kit.zip, files/.
public class Context {
    public static final int MODE_PRIVATE = 0;
    private final File home;
    public Context(File home) { this.home = home; }
    public String getPackageName() { return "game.device"; }
    public File getFilesDir() { return new File(home, "files"); }
    public File getDir(String name, int mode) {
        File dir = new File(home, "app_" + name);
        dir.mkdirs();
        return dir;
    }
    public android.content.pm.ApplicationInfo getApplicationInfo() {
        android.content.pm.ApplicationInfo info = new android.content.pm.ApplicationInfo();
        info.nativeLibraryDir = new File(home, "lib").getPath();
        info.sourceDir = new File(home, "base.apk").getPath();
        return info;
    }
    public android.content.res.AssetManager getAssets() {
        android.content.res.AssetManager assets = new android.content.res.AssetManager();
        assets.from = home;
        return assets;
    }
    public <T> T getSystemService(Class<T> c) {
        try {
            return c.getConstructor().newInstance();
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(e);
        }
    }
}
