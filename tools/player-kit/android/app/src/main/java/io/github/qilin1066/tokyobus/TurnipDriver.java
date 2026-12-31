package io.github.qilin1066.tokyobus;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.Uri;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.DirectoryStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Locale;
import java.util.concurrent.TimeUnit;
import org.json.JSONException;
import org.json.JSONObject;

final class TurnipDriver {
    private static final String PROBE = "libqilin_turnip_probe.so";
    private static final String LOADER = "libqilin_turnip.so";
    private static final String UNSUPPORTED = "This Turnip driver could not start Vulkan 1.3 on this device.";

    private TurnipDriver() {}

    private static SharedPreferences preferences(Context app) {
        return app.getSharedPreferences("graphics-driver", Context.MODE_PRIVATE);
    }

    private static File nativeDir(Context app) { return new File(app.getApplicationInfo().nativeLibraryDir); }
    private static Path driverRoot(Context app) { return app.getDir("turnip", Context.MODE_PRIVATE).toPath(); }
    static File probeLog(Context app) { return new File(app.getFilesDir(), "turnip-probe.log"); }

    static boolean available(Context app) {
        File nativeDir = nativeDir(app);
        return new File(nativeDir, PROBE).isFile() && new File(nativeDir, LOADER).isFile()
            && new File(nativeDir, "libmain_hook.so").isFile() && new File(nativeDir, "libhook_impl.so").isFile();
    }

    static File selected(Context app) {
        return available(app) ? saved(app, "folder", "library") : null;
    }

    private static File saved(Context app, String folderKey, String libraryKey) {
        SharedPreferences prefs = preferences(app);
        String folder = prefs.getString(folderKey, "");
        String library = prefs.getString(libraryKey, "");
        if (!folder.matches("driver-[0-9]+") || !TurnipArchive.libraryName(library)) return null;
        File driver = driverRoot(app).resolve(folder).resolve(library).toFile();
        return driver.isFile() ? driver : null;
    }

    private static File knownGood(File driver) {
        return driver != null && TurnipStartup.works(driver.toPath().getParent()) ? driver : null;
    }

    private static void save(SharedPreferences.Editor edit, File driver, String folderKey, String libraryKey) {
        if (driver == null) edit.remove(folderKey).remove(libraryKey);
        else edit.putString(folderKey, driver.getParentFile().getName()).putString(libraryKey, driver.getName());
    }

    private static void select(Context app, File driver, File fallback) throws IOException {
        SharedPreferences prefs = preferences(app);
        SharedPreferences.Editor restore = prefs.edit();
        for (String key : new String[] {"folder", "library", "previous-folder", "previous-library"})
            restore.putString(key, prefs.getString(key, null));
        SharedPreferences.Editor edit = prefs.edit();
        save(edit, driver, "folder", "library");
        save(edit, fallback, "previous-folder", "previous-library");
        if (!edit.commit()) {
            restore.commit();  // restore the in-process selection too, even if storage is still unavailable
            throw new IOException("Could not save the GPU driver setting.");
        }
    }

    private static void removeUnused(Path directory) throws IOException {
        if (directory == null) return;
        try (DirectoryStream<Path> files = Files.newDirectoryStream(directory)) {
            for (Path file : files) Files.deleteIfExists(file);
        }
        Files.deleteIfExists(directory);
    }

    static void install(Context app, Uri uri) throws IOException, InterruptedException {
        Path root = driverRoot(app);
        Path staged = Files.createTempDirectory(root, "driver-");
        boolean kept = false;
        try {
            try (InputStream input = app.getContentResolver().openInputStream(uri)) {
                if (input == null) throw new IOException("Could not read the Turnip ZIP.");
                TurnipArchive.unpack(input, staged);
            }
            String library;
            Path metadata = staged.resolve("meta.json");
            try {
                String json = new String(Files.readAllBytes(metadata), StandardCharsets.UTF_8);
                if (TurnipArchive.nested(json)) throw new JSONException("");
                library = new JSONObject(json).getString("libraryName");
            } catch (JSONException | StackOverflowError e) {  // (its reader also takes words in ' for text: the net under it)
                throw new IOException("The Turnip ZIP has invalid driver metadata.", e);
            }
            if (!TurnipArchive.libraryName(library) || !Files.isRegularFile(staged.resolve(library)))
                throw new IOException("The driver library named in meta.json is missing.");
            Files.delete(metadata);
            Durable.listToStorage(staged);
            Durable.listToStorage(root);

            // Probe in a separate process. A broken driver cannot take the launcher down with it.
            File log = probeLog(app);
            ProcessBuilder command = new ProcessBuilder(new File(nativeDir(app), PROBE).getAbsolutePath(),
                nativeDir(app).getAbsolutePath(), staged.toString() + "/", library)
                .redirectErrorStream(true).redirectOutput(log);
            Process probe;
            try {
                probe = command.start();
            } catch (IOException e) {
                // Android may refuse to execute the packaged probe before it can write to stderr.
                // Keep the OS error in the exportable log, with app-private paths removed.
                java.util.regex.Matcher error =
                        java.util.regex.Pattern.compile("error=[0-9]+").matcher(String.valueOf(e.getMessage()));
                String reason = error.find() ? " Android reported " + error.group() + "." : "";
                try {
                    Files.write(log.toPath(), ("Turnip probe could not start." + reason + "\n").getBytes(StandardCharsets.UTF_8));
                } catch (IOException writeFailure) {
                    e.addSuppressed(writeFailure);
                }
                throw new IOException(UNSUPPORTED, e);
            }
            boolean finished;
            int status;
            try {
                finished = probe.waitFor(20, TimeUnit.SECONDS);
                status = finished ? probe.exitValue() : -1;
            } finally {
                if (probe.isAlive()) {
                    probe.destroyForcibly();
                    probe.waitFor(3, TimeUnit.SECONDS);
                }
            }
            String result = finished ? String.format(Locale.ROOT, "Exit status %d", status) : "Timed out after 20 seconds";
            Files.write(log.toPath(), ("\n" + result + "\n").getBytes(StandardCharsets.UTF_8),
                java.nio.file.StandardOpenOption.APPEND);
            if (!finished || status != 0) throw new IOException(UNSUPPORTED);
            File fallback = knownGood(selected(app));
            if (fallback == null) fallback = knownGood(saved(app, "previous-folder", "previous-library"));
            select(app, staged.resolve(library).toFile(), fallback);
            kept = true;
        } finally {
            if (!kept) removeUnused(staged);
        }
    }

    static void useSystem(Context app) throws IOException {
        select(app, null, null);
    }

    // A game may still be using the previous driver until it closes. Remove such packs only
    // after the launcher has waited for the old game process to end.
    static void clearUnused(Context app) {
        File selected = selected(app);
        File fallback = knownGood(saved(app, "previous-folder", "previous-library"));
        try (DirectoryStream<Path> folders = Files.newDirectoryStream(driverRoot(app), "driver-*")) {
            for (Path folder : folders) {
                if (selected != null && folder.equals(selected.toPath().getParent())) continue;
                if (fallback != null && folder.equals(fallback.toPath().getParent())) continue;
                if (Files.isDirectory(folder)) removeUnused(folder);
            }
        } catch (IOException e) {
            android.util.Log.w("QilinLauncher", "Could not remove an old Turnip driver.", e);
        }
    }

    static File loader(Context app) { return new File(nativeDir(app), LOADER); }

    static Path startupMark(File driver) { return driver.toPath().resolveSibling(TurnipStartup.PENDING); }
    static Path readyMark(File driver) { return driver.toPath().resolveSibling(TurnipStartup.READY); }

    // Called once the last game process has gone. A surviving marker means that the selected
    // driver never reached a first presented frame, even if its native code ended the process.
    static String recoverStartup(Context app) throws IOException {
        File driver = selected(app);
        if (driver == null || TurnipStartup.tryIt(driver.toPath().getParent())) return null;
        File fallback = knownGood(saved(app, "previous-folder", "previous-library"));
        select(app, fallback, null);
        return fallback == null
            ? "The last Turnip startup did not reach its first picture. Try the system driver or choose another Turnip ZIP."
            : "The last Turnip startup did not reach its first picture. Your previous working driver was restored. Start the game again.";
    }
}
