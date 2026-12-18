package io.github.qilin1066.tokyobus;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.provider.OpenableColumns;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.function.Consumer;

public final class LauncherActivity extends Activity {
    private static final int IMPORT = 1, EXPORT_LOG = 2;
    private static final long MB = 1024 * 1024;
    // A copy, build or game start runs on a thread of its own and can outlive the screen that started
    // it (Back, or the screen recreated): what it is doing and how it ended is the process's, not one
    // screen's, and its results go to the launcher screen showing then (none: kept until one opens).
    // Touched on the main thread only.
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static LauncherActivity shown;
    private static boolean busy;
    private static String progress = "";
    private static String[] pendingMessage;

    private Button choose, log;
    // Each game's Build or Play button (DeviceRecipe.GAMES), shown once its disc is imported.
    private final java.util.List<Button> games = new java.util.ArrayList<>();
    private TextView status;
    // A game's imported disc (an ISO file).
    static File discFile(Context c, String game) {
        return DeviceBuild.importedImage(c, game, importDestination(c, game));
    }
    private static File discs(Context c) {
        File dir = c.getExternalFilesDir(null);
        return dir != null ? dir : c.getFilesDir();
    }
    private static File importDestination(Context c, String game) { return new File(discs(c), game + "/disc.iso"); }
    // A chosen disc's copy, until it is told which game it is (DeviceBuild.importDisc).
    private static File incoming(Context c) { return new File(discs(c), "disc.incoming.iso"); }
    // The game's own log (main.cpp: tokyobus.log in the game's data folder, files/qilin/<game>).
    private static File gameLog(Context c, String game) { return new File(c.getFilesDir(), "qilin/" + game + "/tokyobus.log"); }
    private boolean hasVulkan13() {
        for (FeatureInfo f : getPackageManager().getSystemAvailableFeatures())
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(f.name) && f.version >= 0x00403000) return true;
        return false;
    }
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        shown = this;
        // The Tokyo Bus Guide app before this one held both games: its disc becomes Tokyo Bus Guide's.
        if (!busy)
            DeviceBuild.adoptSingleGameInstall(this, new File(discs(this), "disc.iso"), importDestination(this, DeviceRecipe.GAMES.get(0)));
        LinearLayout view = new LinearLayout(this);
        view.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(20 * getResources().getDisplayMetrics().density);
        view.setPadding(pad, pad, pad, pad);
        TextView title = new TextView(this);
        title.setText(getString(R.string.app_name)); title.setTextSize(28);
        title.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(title);
        TextView notice = new TextView(this);
        notice.setText("Experimental Android build\nAndroid 13+ · ARM64 · Vulkan 1.3");
        notice.setTextSize(14); notice.setPadding(0, 8, 0, pad); view.addView(notice);
        status = new TextView(this); status.setTextSize(18);
        status.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(status);
        TextView instruction = new TextView(this);
        instruction.setText("Choose your own Japanese disc, copied to an ISO file: Tokyo Bus Guide SLPM-65032 "
            + "version 1.04, or Tokyo Bus Guide 2 SLPM-65982 version 1.02. The app tells which game it is; then "
            + "build that game on this device (it goes on in the background; a notification shows it). With both discs, add each: "
            + "every game keeps its own build and saves. Connect a game controller to play.");
        instruction.setPadding(0, 8, 0, 12); view.addView(instruction);
        choose = new Button(this); choose.setAllCaps(false); view.addView(choose);
        choose.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*").addCategory(Intent.CATEGORY_OPENABLE);
            startActivityForResult(i, IMPORT);
        });
        for (String game : DeviceRecipe.GAMES) {
            Button play = new Button(this); play.setAllCaps(false); view.addView(play); games.add(play);
            play.setOnClickListener(v -> {
                if (busy) return;
                if (DeviceBuild.ready(this, game)) startGame(game);
                else buildGame(game);
            });
        }
        log = new Button(this); log.setText("Save troubleshooting log"); log.setAllCaps(false); view.addView(log);
        log.setOnClickListener(v -> {
            File file = logFile();
            if (!file.isFile()) { message("No log yet", "Build or start the game first."); return; }
            startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, logTitle(file)), EXPORT_LOG);
        });
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        update();
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        if (BuildConfig.DEBUG && state == null && !busy && getIntent().getBooleanExtra("qilin.selftest", false)) selfTest();
    }
    @Override protected void onResume() {
        super.onResume();
        shown = this;
        update();
        showPendingMessage();
    }
    @Override protected void onDestroy() {
        if (shown == this) shown = null;
        super.onDestroy();
    }
    // Runs on the main thread with the launcher screen showing then, if any.
    private static void onScreen(Consumer<LauncherActivity> action) {
        MAIN.post(() -> {
            LauncherActivity screen = shown;
            if (screen != null && !screen.isFinishing() && !screen.isDestroyed()) action.accept(screen);
        });
    }
    private static void setProgress(String text) {
        MAIN.post(() -> {
            progress = text;
            if (busy) WorkService.progress(text);
            LauncherActivity screen = shown;
            if (busy && screen != null && !screen.isDestroyed()) screen.status.setText(text);
        });
    }
    // The end of a task: the screen updated, and its message (title, text; or none) shown there, or
    // kept for the next launcher screen if none is showing.
    private static void endTask(String title, String text) {
        MAIN.post(() -> {
            busy = false;
            progress = "";
            WorkService.stop();
            if (title != null) pendingMessage = new String[] { title, text };
            LauncherActivity screen = shown;
            if (screen != null && !screen.isDestroyed()) {
                screen.update();
                if (!screen.isFinishing()) screen.showPendingMessage();
            }
        });
    }
    private void begin(String text) {
        busy = true;
        progress = text;
        // The work goes on with the player in another app (or the screen off): WorkService keeps the
        // process from being ended as an idle background app's would be.
        WorkService.start(this, text);
        update();
    }
    private void showPendingMessage() {
        if (pendingMessage == null || isFinishing() || isDestroyed()) return;
        String[] shownMessage = pendingMessage;
        pendingMessage = null;
        message(shownMessage[0], shownMessage[1]);
    }
    // What went wrong, for the player: never an empty dialog, and a full device said as such.
    static String describe(Throwable e) {
        for (Throwable cause = e; cause != null; cause = cause.getCause()) {
            String text = cause.getMessage();
            if (text != null && (text.contains("ENOSPC") || text.contains("No space left")))
                return "This device's storage is full. Free some space and try again.";
        }
        String text = e.getMessage();
        return text != null && !text.isEmpty() ? text : e.toString();
    }
    private void selfTest() {
        Context app = getApplicationContext();
        begin("Self-test…");
        new Thread(() -> {
            String result;
            try {
                DeviceBuild.selfTest(app, LauncherActivity::setProgress);
                result = "SELFTEST OK\n";
            } catch (Exception e) {
                result = "SELFTEST FAILED: " + e + "\n";
            }
            try {
                java.nio.file.Files.write(DeviceBuild.log(app).toPath(), result.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                    java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
            } catch (IOException ignored) {}
            String outcome = result.trim();
            endTask(null, null);
            onScreen(screen -> screen.status.setText(outcome));
        }, "self-test").start();
    }
    // The newest of the build log and the games' own logs: the one the last "See the build log", or
    // the game last played, meant.
    private File logFile() {
        File newest = DeviceBuild.log(this);
        for (String game : DeviceRecipe.GAMES) {
            File log = gameLog(this, game);
            if (log.isFile() && (!newest.isFile() || log.lastModified() > newest.lastModified())) newest = log;
        }
        return newest;
    }
    // The saved log's suggested name: a game's log says which game (both are tokyobus.log).
    private String logTitle(File file) {
        for (String game : DeviceRecipe.GAMES)
            if (file.equals(gameLog(this, game))) return game + ".log";
        return file.getName();
    }
    private void update() {
        choose.setEnabled(!busy); log.setEnabled(!busy);
        // A build or a copy takes minutes: the screen stays on meanwhile, so that the device doesn't
        // lock and leave the app in the background, where Android may end it and the work with it.
        if (busy) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        boolean supported = hasVulkan13();
        int imported = 0, ready = 0;
        for (int i = 0; i < games.size(); ++i) {
            String game = DeviceRecipe.GAMES.get(i);
            boolean has = discFile(this, game).isFile();
            boolean built = has && DeviceBuild.ready(this, game);
            if (has) ++imported;
            if (built) ++ready;
            Button play = games.get(i);
            play.setVisibility(has ? android.view.View.VISIBLE : android.view.View.GONE);
            play.setText((DeviceBuild.installed(this) && !built ? "Build " : "Play ") + DeviceRecipe.title(game));
            play.setEnabled(supported && has && !busy);
        }
        choose.setText(imported > 0 ? "Add or change a game image" : "Choose game image");
        if (busy) { status.setText(progress); return; }
        status.setText(!supported ? "This device needs a Vulkan 1.3 driver to play."
            : imported == 0 ? "Choose your game to get started" : ready == imported ? "Ready to play" : "Ready to build your game");
    }
    private void buildGame(String game) {
        Context app = getApplicationContext();
        begin("Building " + DeviceRecipe.title(game) + "…");
        new Thread(() -> {
            try {
                DeviceBuild.build(app, game, LauncherActivity::setProgress);
                endTask(null, null);
            } catch (Exception e) {
                // A compiler or linker that ran out of room fails with only its exit code here (its
                // message is in the build log): a nearly full device is said beside it.
                String text = describe(e);
                long free = app.getFilesDir().getUsableSpace() / MB;
                if (free < 512 && !text.startsWith("This device's storage is full"))
                    text += "\n\nOnly " + free + " MB of storage is free on this device: the build may have run out of room.";
                endTask("Could not build the game", text);
            }
        }, "device-build").start();
    }
    // The game in a new :game process: the last game's, should it still be ending, ends first
    // (DeviceBuild.endGameProcess), so that no process ever holds two games' libraries.
    private void startGame(String game) {
        Context app = getApplicationContext();
        begin("Starting " + DeviceRecipe.title(game) + "…");
        new Thread(() -> {
            boolean ended;
            try {
                ended = DeviceBuild.endGameProcess(app);
            } catch (InterruptedException e) {
                ended = false;
            }
            boolean start = ended;
            endTask(start ? null : "Could not start the game", "The last game is still closing. Try again in a moment.");
            // Only from a launcher screen still showing: a player who left meanwhile isn't sent into a game.
            if (start) onScreen(screen -> screen.startActivity(new Intent(screen, GameActivity.class).putExtra(GameActivity.GAME, game)));
        }, "game-start").start();
    }
    private void message(String title, String text) {
        if (isFinishing() || isDestroyed()) return;
        new AlertDialog.Builder(this).setTitle(title).setMessage(text).setPositiveButton("OK", null).show();
    }
    // The chosen file's size, when its provider tells (-1 otherwise).
    private static long sizeOf(Context app, Uri uri) {
        try (Cursor cursor = app.getContentResolver().query(uri, new String[] { OpenableColumns.SIZE }, null, null, null)) {
            if (cursor != null && cursor.moveToFirst() && !cursor.isNull(0)) return cursor.getLong(0);
        } catch (RuntimeException e) {
            android.util.Log.w("QilinImport", "Cannot read the chosen file's size", e);
        }
        return -1;
    }
    private static void copyDisc(Context app, Uri uri, File temporary) throws IOException {
        long size = sizeOf(app, uri);
        // The copy needs the disc's size free (an earlier disc of the same game is only removed once
        // the new one is in place): said now, not as a write error a few minutes in.
        long free = discs(app).getUsableSpace();
        if (size > 0 && free > 0 && free < size + 64 * MB)
            throw new IOException("Not enough free storage to copy this disc image: it needs " + (size / MB + 64) + " MB, "
                + free / MB + " MB are free. Free some space and try again.");
        long copied = 0;
        try (InputStream in = app.getContentResolver().openInputStream(uri);
             OutputStream out = new FileOutputStream(temporary)) {
            if (in == null) throw new IOException("Cannot open the selected file.");
            byte[] buffer = new byte[(int) MB]; int n; long shownMb = -1;
            while ((n = in.read(buffer)) != -1) {
                out.write(buffer, 0, n); copied += n;
                long mb = copied / MB;
                if (mb / 8 != shownMb) {
                    shownMb = mb / 8;
                    setProgress("Preparing your game… " + mb + " MB copied");
                }
            }
        }
        // A cloud or network file whose transfer broke off ends early: said as that, not as a bad disc.
        if (size > 0 && copied != size)
            throw new IOException("The copy of the disc image stopped early (" + copied / MB + " of " + size / MB
                + " MB). Try again, or first copy the .iso to this device's own storage.");
        setProgress("Checking which game it is…");
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (busy) return;
        Uri uri = data.getData();
        Context app = getApplicationContext();
        File logToSave = logFile();
        begin(request == IMPORT ? "Copying disc image…" : "Exporting log…");
        new Thread(() -> {
            try {
                if (request == IMPORT) {
                    String game = DeviceBuild.importDisc(app, incoming(app), g -> importDestination(app, g), "disc.importing.iso", temporary -> {
                        copyDisc(app, uri, temporary);
                        return temporary;
                    });
                    endTask(null, null);
                    onScreen(screen -> screen.status.setText("Added " + DeviceRecipe.title(game)
                        + (DeviceBuild.ready(screen, game) ? "" : ": tap Build " + DeviceRecipe.title(game))));
                } else {
                    try (InputStream in = new FileInputStream(logToSave);
                         OutputStream out = app.getContentResolver().openOutputStream(uri)) {
                        if (out == null) throw new IOException("Cannot write the log.");
                        byte[] buffer = new byte[65536]; int n;
                        while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n);
                    }
                    endTask(null, null);
                }
            } catch (Exception e) {
                endTask(request == IMPORT ? "Could not add the game image" : "Could not save the log", describe(e));
            }
        }, "disc-copy").start();
    }
}
