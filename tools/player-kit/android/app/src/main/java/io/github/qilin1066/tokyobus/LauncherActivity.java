package io.github.qilin1066.tokyobus;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.ApplicationExitInfo;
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
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.function.Consumer;

public final class LauncherActivity extends Activity {
    private static final int IMPORT = 1, EXPORT_LOG = 2, NOTIFICATIONS = 3, BACK_UP = 4, RESTORE = 5,
        IMPORT_TURNIP = 6;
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
    // The task's thread, for Stop, and whether the player asked it to stop (its failure is then a stop).
    private static Thread worker;
    private static volatile boolean stopping;
    private static boolean askedNotifications;
    private boolean resumed;
    // There while a copy or a build is under way (Durable): one the app was ended in is told at the next start.
    private static File underway(Context c) { return new File(c.getFilesDir(), "work-underway"); }

    private Button choose, log, stop, remove, backUp, restore, gpuDriver;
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
    // The game's data folder (main.cpp), its log and settings in it.
    private static File gameFolder(Context c, String game) { return new File(c.getFilesDir(), "qilin/" + game); }
    // The Vulkan version the device declares, 0 for none (VulkanSupport).
    private int vulkanVersion() {
        int version = 0;
        for (FeatureInfo f : getPackageManager().getSystemAvailableFeatures())
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(f.name)) version = Math.max(version, f.version);
        return version;
    }
    // The device's own driver, or a Turnip driver the player chose that has passed the same check.
    private boolean canUseVulkan() {
        return TurnipDriver.selected(this) != null || VulkanSupport.enough(vulkanVersion());
    }
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        shown = this;
        if (!busy) {
            String[] cut = Durable.cutOff(underway(this));
            if (cut != null) pendingMessage = cut;
        }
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
        notice.setText(Say.it(this, "Experimental Android build\nAndroid 13+ · ARM64 · Vulkan 1.3"));
        notice.setTextSize(14); notice.setPadding(0, 8, 0, pad); view.addView(notice);
        status = new TextView(this); status.setTextSize(18);
        status.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(status);
        TextView instruction = new TextView(this);
        instruction.setText(Say.it(this, "Choose your own Japanese disc, copied to an ISO file: Tokyo Bus Guide SLPM-65032 "
            + "version 1.04, or Tokyo Bus Guide 2 SLPM-65982 version 1.02. The app tells which game it is; then "
            + "build that game on this device (it goes on in the background; a notification shows it). With both discs, add each: "
            + "every game keeps its own build and saves. Play them by touch or with a game controller."));
        instruction.setPadding(0, 8, 0, 12); view.addView(instruction);
        choose = new Button(this); choose.setAllCaps(false); view.addView(choose);
        choose.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*").addCategory(Intent.CATEGORY_OPENABLE);
            pick(i, IMPORT);
        });
        for (String game : DeviceRecipe.GAMES) {
            Button play = new Button(this); play.setAllCaps(false); view.addView(play); games.add(play);
            play.setOnClickListener(v -> {
                if (busy) return;
                if (DeviceBuild.ready(this, game)) startGame(game);
                else buildGame(game);
            });
        }
        log = new Button(this); log.setText(Say.it(this, "Save troubleshooting log")); log.setAllCaps(false); view.addView(log);
        log.setOnClickListener(v -> {
            if (logFiles().isEmpty()) { message("No log yet", "Build or start the game first."); return; }
            pick(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, "tokyo-bus-guide-log.txt"), EXPORT_LOG);
        });
        backUp = new Button(this); backUp.setText(Say.it(this, "Back up saves")); backUp.setAllCaps(false); view.addView(backUp);
        backUp.setOnClickListener(v -> {
            if (busy) return;
            if (SaveBackup.saved(getFilesDir(), DeviceRecipe.GAMES).isEmpty()) {
                message("No saves yet", "No game has saved anything on this device.");
                return;
            }
            pick(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("application/zip")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, "tokyo-bus-guide-saves.zip"), BACK_UP);
        });
        restore = new Button(this); restore.setText(Say.it(this, "Restore saves")); restore.setAllCaps(false); view.addView(restore);
        restore.setOnClickListener(v -> pick(new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*")
            .addCategory(Intent.CATEGORY_OPENABLE), RESTORE));
        gpuDriver = new Button(this); gpuDriver.setAllCaps(false); view.addView(gpuDriver);
        gpuDriver.setVisibility(TurnipDriver.available(this) ? android.view.View.VISIBLE : android.view.View.GONE);
        gpuDriver.setOnClickListener(v -> chooseGpuDriver());
        // A copy or build under way can be stopped: its compilers are ended and what it made so far removed.
        stop = new Button(this); stop.setText(Say.it(this, "Stop")); stop.setAllCaps(false); view.addView(stop);
        stop.setOnClickListener(v -> {
            Thread task = worker;
            if (!busy || task == null) return;
            stopping = true;
            task.interrupt();
            setProgress("Stopping…");
        });
        // A game's disc copy and build take gigabytes: they can be taken off the device, its saves kept.
        remove = new Button(this); remove.setText(Say.it(this, "Remove a game from this device…")); remove.setAllCaps(false); view.addView(remove);
        remove.setOnClickListener(v -> chooseGameToRemove());
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        // Android 15 draws apps under the status bar, the navigation bar and a camera's cut-out.
        scroll.setOnApplyWindowInsetsListener((v, insets) -> {
            android.graphics.Insets bars = insets.getInsets(
                android.view.WindowInsets.Type.systemBars() | android.view.WindowInsets.Type.displayCutout());
            v.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return android.view.WindowInsets.CONSUMED;
        });
        if (android.os.Build.VERSION.SDK_INT >= 35) {  // the bars' own icons, dark on this light screen
            int dark = android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                | android.view.WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS;
            android.view.WindowInsetsController controller = getWindow().getInsetsController();
            if (controller != null) controller.setSystemBarsAppearance(dark, dark);
        }
        update();
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        if (BuildConfig.DEBUG && state == null && !busy && getIntent().getBooleanExtra("qilin.selftest", false)) selfTest();
    }
    @Override protected void onResume() {
        super.onResume();
        shown = this;
        resumed = true;
        WorkService.seen(this);
        update();
        showPendingMessage();
        restartGame();
        MAIN.postDelayed(this::tellGameExit, 1000);  // (Android notes a process's end a moment after it)
    }
    @Override protected void onPause() {
        resumed = false;
        super.onPause();
    }
    // A game that has just stopped by itself, said once.
    private void tellGameExit() {
        if (!resumed || busy) return;
        java.util.List<ApplicationExitInfo> runs = GameExit.last(this);
        if (runs.isEmpty()) return;
        ApplicationExitInfo run = runs.get(0);
        android.content.SharedPreferences seen = getSharedPreferences("launcher", MODE_PRIVATE);
        if (run.getTimestamp() <= seen.getLong("exit", 0)) return;
        seen.edit().putLong("exit", run.getTimestamp()).apply();
        String text = GameExit.text(run.getReason(), run.getStatus(), run.getImportance());
        if (!text.isEmpty() && System.currentTimeMillis() - run.getTimestamp() < 10 * 60 * 1000) message("The game stopped", text);
    }
    // "Restore and restart" in a game's settings menu: the game ends and leaves this file with its name, to be opened
    // again (tokyobus/src/save_history.cpp, restart_program). An old one is only removed.
    private void restartGame() {
        File marker = new File(getFilesDir(), "restart-game");
        if (busy || !marker.isFile()) return;
        long age = System.currentTimeMillis() - marker.lastModified();
        String game = "";
        try {
            game = new String(java.nio.file.Files.readAllBytes(marker.toPath()), java.nio.charset.StandardCharsets.UTF_8).trim();
        } catch (IOException e) {
            android.util.Log.w("QilinRestart", "Cannot read which game to open again", e);
        }
        if (!marker.delete() || age < 0 || age > 60000) return;
        if (DeviceRecipe.GAMES.contains(game) && DeviceBuild.ready(this, game) && canUseVulkan()) startGame(game);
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
            if (busy && screen != null && !screen.isDestroyed()) screen.status.setText(Say.it(screen, text));
        });
    }
    // The end of a task: the screen updated, and its message (title, text; or none) shown there, or
    // kept for the next launcher screen if none is showing.
    private static void endTask(String title, String text) {
        MAIN.post(() -> {
            busy = false;
            progress = "";
            worker = null;
            WorkService.stop();
            if (title != null) pendingMessage = new String[] { title, text };
            LauncherActivity screen = shown;
            if (screen != null && !screen.isDestroyed()) {
                screen.update();
                if (!screen.isFinishing()) screen.showPendingMessage();
            }
        });
    }
    // The end of a copy or a build (not one the player stopped): endTask, and a notification for a player elsewhere.
    private static void endLong(Context app, String title, String text, String doneTitle, String doneText) {
        Durable.end(underway(app));
        endTask(title, text);
        MAIN.post(() -> {
            if (shown == null || !shown.resumed)
                WorkService.done(app, title != null ? title : doneTitle, title != null ? text : doneText);
        });
    }
    private void begin(String text) {
        busy = true;
        stopping = false;
        progress = text;
        // Android 13 shows the work's notification only once the player allows it: asked once a launch.
        if (!askedNotifications && checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS)
                != PackageManager.PERMISSION_GRANTED) {
            askedNotifications = true;
            requestPermissions(new String[] { android.Manifest.permission.POST_NOTIFICATIONS }, NOTIFICATIONS);
        }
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
    static String describe(Throwable e) { return Work.describe(e); }
    // A task's thread, started as the one Stop interrupts.
    private static void startWorker(Runnable task, String name) {
        Thread thread = new Thread(task, name);
        worker = thread;
        LauncherActivity screen = shown;
        if (screen != null && !screen.isDestroyed()) screen.update();  // (Stop shown)
        thread.start();
    }
    // A task that failed after the player pressed Stop was stopped, not broken.
    private static void endFailed(String title, Throwable e) {
        if (stopping) endTask("Stopped", "Nothing was kept of what was under way. Start it again when you like.");
        else endTask(title, describe(e));
    }
    // The system's file picker; a device without one (some TV boxes, a stripped-down system) says so.
    private void pick(Intent intent, int request) {
        try {
            startActivityForResult(intent, request);
        } catch (android.content.ActivityNotFoundException e) {
            message("No file picker", "This device has no app for choosing files. Install a file manager, then try again.");
        }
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
            onScreen(screen -> screen.status.setText(Say.it(screen, outcome)));
        }, "self-test").start();
    }
    // Every log there is, the game last played first: each game's with its settings, the driver check's and the build's.
    // Only the newest was saved before, and the cause was often in another.
    private java.util.List<File> logFiles() {
        java.util.List<String> played = new java.util.ArrayList<>(DeviceRecipe.GAMES);
        java.util.Map<String, Long> when = new java.util.HashMap<>();  // (read once: a game still ending writes to its log)
        for (String game : played) when.put(game, new File(gameFolder(this, game), "tokyobus.log").lastModified());
        played.sort((a, b) -> Long.compare(when.get(b), when.get(a)));
        java.util.List<File> found = new java.util.ArrayList<>();
        for (String game : played) {
            File log = new File(gameFolder(this, game), "tokyobus.log"), settings = new File(gameFolder(this, game), "tokyobus.ini");
            if (!log.isFile()) continue;
            found.add(log);
            if (settings.isFile()) found.add(settings);
        }
        for (File f : new File[] {TurnipDriver.probeLog(this), DeviceBuild.log(this)})
            if (f.isFile()) found.add(f);
        return found;
    }
    // The game was built here and its disc's copy is on the shared storage, which Android doesn't give now. The app
    // asked for the disc again, as if it had never been there.
    private boolean storageAway() {
        return getExternalFilesDir(null) == null && DeviceRecipe.GAMES.stream().anyMatch(game -> DeviceBuild.library(this, game).isFile());
    }
    static final String STORAGE_AWAY = "The device's storage isn't available right now, and the game is on it. If this stays so, restart the device.";
    private void update() {
        choose.setEnabled(!busy); log.setEnabled(!busy); backUp.setEnabled(!busy); restore.setEnabled(!busy);
        gpuDriver.setEnabled(!busy);
        stop.setVisibility(busy && worker != null ? android.view.View.VISIBLE : android.view.View.GONE);
        // A build or a copy takes minutes: the screen stays on meanwhile, so that the device doesn't
        // lock and leave the app in the background, where Android may end it and the work with it.
        if (busy) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        int vulkan = vulkanVersion();
        boolean turnip = TurnipDriver.selected(this) != null;
        boolean supported = turnip || VulkanSupport.enough(vulkan);
        gpuDriver.setText(Say.it(this, turnip ? "GPU driver: Turnip" : "GPU driver: system"));
        int imported = 0, ready = 0;
        for (int i = 0; i < games.size(); ++i) {
            String game = DeviceRecipe.GAMES.get(i);
            boolean has = discFile(this, game).isFile();
            boolean built = has && DeviceBuild.ready(this, game);
            if (has) ++imported;
            if (built) ++ready;
            Button play = games.get(i);
            play.setVisibility(has ? android.view.View.VISIBLE : android.view.View.GONE);
            play.setText(Say.it(this, (DeviceBuild.installed(this) && !built ? "Build " : "Play ") + DeviceRecipe.title(game)));
            // (A build needs no Vulkan: it can be made before a driver is chosen.)
            play.setEnabled(has && !busy && (supported || DeviceBuild.installed(this) && !built));
        }
        choose.setText(Say.it(this, imported > 0 ? "Add or change a game image" : "Choose game image"));
        remove.setVisibility(imported > 0 ? android.view.View.VISIBLE : android.view.View.GONE);
        remove.setEnabled(!busy);
        if (busy) { status.setText(Say.it(this, progress)); return; }
        boolean away = imported == 0 && storageAway();
        if (away) choose.setEnabled(false);
        status.setText(Say.it(this, !supported ? VulkanSupport.status(vulkan, TurnipDriver.available(this))
            : away ? STORAGE_AWAY : imported == 0 ? "Choose your game to get started" : ready == imported ? "Ready to play" : "Ready to build your game"));
    }
    private void buildGame(String game) {
        Context app = getApplicationContext();
        begin("Building " + DeviceRecipe.title(game) + "…");
        startWorker(() -> {
            Durable.begin(underway(app), "device-build");
            try {
                DeviceBuild.build(app, game, LauncherActivity::setProgress);
                endLong(app, null, null, DeviceRecipe.title(game) + " is built", "Ready to play.");
            } catch (Exception e) {
                if (stopping) {
                    Durable.end(underway(app));
                    endTask("Stopped", "The files compiled so far are kept: the next build goes on from there.");
                    return;
                }
                // A compiler or linker that ran out of room fails with only its exit code here (its
                // message is in the build log): a nearly full device is said beside it.
                String text = describe(e);
                long free = app.getFilesDir().getUsableSpace() / MB;
                if (free < 512 && !text.startsWith("This device's storage is full"))
                    text += "\n\nOnly " + free + " MB of storage is free on this device: the build may have run out of room.";
                endLong(app, "Could not build the game", text, null, null);
            }
        }, "device-build");
    }
    // The game in a new :game process: the last game's, should it still be ending, ends first
    // (DeviceBuild.endGameProcess), so that no process ever holds two games' libraries.
    private void startGame(String game) {
        if (!canUseVulkan()) return;
        Context app = getApplicationContext();
        begin("Starting " + DeviceRecipe.title(game) + "…");
        new Thread(() -> {
            boolean ended;
            try {
                ended = DeviceBuild.endGameProcess(app);
                // (A restore of saves the app was ended in: the card is put back before the game would make a new one.)
                if (ended && !driverStarts(app)) return;
                if (ended) SaveBackup.recover(SaveBackup.data(app.getFilesDir(), game));
            } catch (InterruptedException e) {
                ended = false;
            } catch (IOException e) {
                endTask("Could not start the game", "Its saves could not be put back after a restore that stopped: " + describe(e));
                return;
            }
            boolean start = ended;
            endTask(start ? null : "Could not start the game", "The last game is still closing. Try again in a moment.");
            // Only from a launcher screen still showing: a player who left meanwhile isn't sent into a game.
            if (start) onScreen(screen -> {
                if (!screen.resumed) return;
                // (Until this screen is back: a second tap before the game's screen came up ended the game again.)
                for (Button play : screen.games) play.setEnabled(false);
                screen.startActivity(new Intent(screen, GameActivity.class).putExtra(GameActivity.GAME, game));
            });
        }, "game-start").start();
    }
    // Whether the chosen Turnip driver may start a game. One whose last starts never came to a picture is left for the
    // last driver that did, or for the player to choose, and that is said instead of the game started.
    private static boolean driverStarts(Context app) {
        if (!TurnipDriver.available(app)) return true;
        String text;
        try {
            text = TurnipDriver.recoverStartup(app);
        } catch (IOException e) {
            text = describe(e);
        }
        if (text != null) endTask("Could not start the game", text);
        else TurnipDriver.clearUnused(app);
        return text == null;
    }
    private void chooseGpuDriver() {
        if (busy) return;
        Context app = getApplicationContext();
        new AlertDialog.Builder(this).setTitle(Say.it(this, "GPU driver"))
            .setMessage(Say.it(this, "Turnip is optional for supported Adreno GPUs. A driver ZIP contains native code. Choose one from a source you trust."))
            .setNegativeButton(Say.it(this, "Cancel"), null)
            .setNeutralButton(Say.it(this, "Use system driver"), (d, which) -> {
                if (busy) return;
                begin("GPU driver: system");
                new Thread(() -> {
                    try {
                        TurnipDriver.useSystem(app);
                        endTask(null, null);
                    } catch (Exception e) {
                        endTask("Could not change the GPU driver", describe(e));
                    }
                }, "system-driver").start();
            })
            .setPositiveButton(Say.it(this, "Choose Turnip ZIP"), (d, which) ->
                // (Some file providers call a downloaded ZIP a generic binary. TurnipArchive checks what is in it.)
                pick(new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*")
                    .putExtra(Intent.EXTRA_MIME_TYPES, new String[] {
                        "application/zip", "application/x-zip-compressed", "application/octet-stream" })
                    .addCategory(Intent.CATEGORY_OPENABLE), IMPORT_TURNIP))
            .show();
    }
    // A driver ZIP the player chose: unpacked, tried in a process of its own, and used only if it starts Vulkan 1.3.
    private void installTurnip(Context app, Uri uri) {
        begin("Checking the Turnip driver…");
        startWorker(() -> {
            try {
                TurnipDriver.install(app, uri);
                endTask(null, null);
            } catch (Exception e) {
                endFailed("Could not install Turnip", e);
            }
        }, "turnip-install");
    }
    private void message(String title, String text) {
        if (isFinishing() || isDestroyed()) return;
        new AlertDialog.Builder(this).setTitle(Say.it(this, title)).setMessage(Say.it(this, text)).setPositiveButton("OK", null).show();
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
        long free = DeviceBuild.freeSpace(app, discs(app));
        if (size > 0 && free > 0 && free < size + 64 * MB)
            throw new IOException("Not enough free storage to copy this disc image: it needs " + (size / MB + 64) + " MB, "
                + free / MB + " MB are free. Free some space and try again.");
        if (size > 0) DeviceBuild.makeRoom(app, discs(app), size + 64 * MB);
        long copied = 0;
        try (InputStream in = DiscStart.checked(app.getContentResolver().openInputStream(uri));
             OutputStream out = new FileOutputStream(temporary)) {
            if (in == null) throw new IOException("Cannot open the selected file.");
            byte[] buffer = new byte[(int) MB]; int n; long shownMb = -1;
            while ((n = in.read(buffer)) != -1) {
                // Stop: the copy ends here, and importDisc removes what was copied.
                if (Thread.currentThread().isInterrupted()) throw new java.io.InterruptedIOException("The copy was stopped.");
                out.write(buffer, 0, n); copied += n;
                long mb = copied / MB;
                if (mb / 8 != shownMb) {
                    shownMb = mb / 8;
                    setProgress(Work.copyProgress(copied, size));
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
        if (request == BACK_UP) { backUpSaves(app, uri); return; }
        if (request == RESTORE) { lookAtBackup(app, uri); return; }
        if (request == IMPORT_TURNIP) {
            if (TurnipDriver.available(app)) installTurnip(app, uri);
            return;
        }
        java.util.List<File> logs = logFiles();
        begin(request == IMPORT ? "Copying disc image…" : "Exporting log…");
        startWorker(() -> {
            if (request == IMPORT) Durable.begin(underway(app), "disc-copy");
            try {
                if (request == IMPORT) {
                    String game = DeviceBuild.importDisc(app, incoming(app), g -> importDestination(app, g), "disc.importing.iso", temporary -> {
                        copyDisc(app, uri, temporary);
                        return temporary;
                    });
                    endLong(app, null, null, DeviceRecipe.title(game) + " is copied",
                        DeviceBuild.ready(app, game) ? "Ready to play." : "Next: build it.");
                    onScreen(screen -> screen.status.setText(Say.it(screen, "Added " + DeviceRecipe.title(game)
                        + (DeviceBuild.ready(screen, game) ? "" : ": tap Build " + DeviceRecipe.title(game)))));
                } else {
                    try (OutputStream out = openTruncated(app, uri)) {
                        if (out == null) throw new IOException("Cannot write the log.");
                        for (File f : logs) {
                            out.write(("==== " + f.getParentFile().getName() + "/" + f.getName() + " ====\n")
                                .getBytes(java.nio.charset.StandardCharsets.UTF_8));
                            java.nio.file.Files.copy(f.toPath(), out);
                            out.write('\n');
                        }
                    }
                    endTask(null, null);
                }
            } catch (Exception e) {
                if (request == IMPORT && !stopping) {
                    endLong(app, "Could not add the game image", describe(e), null, null);
                    return;
                }
                if (request == IMPORT) Durable.end(underway(app));
                endFailed("Could not save the log", e);
            }
        }, "disc-copy");
    }
    private void backUpSaves(Context app, Uri uri) {
        begin("Backing up your saves…");
        new Thread(() -> {
            // Made here first: a save that can't be read, or no room, ended the backup after the file chosen, often the
            // last backup, had been emptied for it.
            File made = new File(app.getCacheDir(), "saves.zip");
            try {
                try (OutputStream out = new FileOutputStream(made)) { SaveBackup.write(app.getFilesDir(), DeviceRecipe.GAMES, out); }
                try (OutputStream out = openTruncated(app, uri)) {
                    if (out == null) throw new IOException("Cannot write the backup.");
                    java.nio.file.Files.copy(made.toPath(), out);
                }
                endTask("Saves backed up", "Keep a copy of the file somewhere other than this device.");
            } catch (Exception e) {
                endTask("Could not back up the saves", describe(e));
            } finally {
                if (!made.delete()) made.deleteOnExit();
            }
        }, "saves-backup").start();
    }
    // Which games' saves a backup holds, then the question, then the restore.
    private void lookAtBackup(Context app, Uri uri) {
        begin("Looking at the backup…");
        new Thread(() -> {
            try (InputStream in = app.getContentResolver().openInputStream(uri)) {
                if (in == null) throw new IOException("Cannot open the selected file.");
                java.util.List<String> found = SaveBackup.contents(in, DeviceRecipe.GAMES);
                endTask(null, null);
                onScreen(screen -> screen.askRestore(uri, found));
            } catch (Exception e) {
                endTask("Could not restore the saves", describe(e));
            }
        }, "saves-look").start();
    }
    private void askRestore(Uri uri, java.util.List<String> found) {
        if (busy) return;
        String[] titles = new String[found.size()];
        boolean[] chosen = new boolean[found.size()];
        for (int i = 0; i < titles.length; ++i) { titles[i] = DeviceRecipe.title(found.get(i)); chosen[i] = true; }
        new AlertDialog.Builder(this).setTitle(Say.it(this, "Replace the saves on this device?"))
            .setMultiChoiceItems(titles, chosen, (d, which, on) -> chosen[which] = on)
            .setPositiveButton(Say.it(this, "Restore"), (d, which) -> {
                java.util.List<String> wanted = new java.util.ArrayList<>();
                for (int i = 0; i < chosen.length; ++i) if (chosen[i]) wanted.add(found.get(i));
                if (!wanted.isEmpty()) restoreSaves(uri, wanted);
            }).setNegativeButton(Say.it(this, "Cancel"), null).show();
    }
    private void restoreSaves(Uri uri, java.util.List<String> wanted) {
        if (busy) return;
        Context app = getApplicationContext();
        begin("Restoring your saves…");
        new Thread(() -> {
            // (A running game would write its card over the restored one: it ends first, as before a game starts.)
            try (InputStream in = app.getContentResolver().openInputStream(uri)) {
                if (in == null) throw new IOException("Cannot open the selected file.");
                if (!DeviceBuild.endGameProcess(app)) throw new IOException("The game is still closing. Try again in a moment.");
                SaveBackup.restore(app.getFilesDir(), DeviceRecipe.GAMES, in, wanted);
                endTask("Saves restored", "The saves that were on this device before are kept inside the app until the next restore.");
            } catch (Exception e) {
                endTask("Could not restore the saves", describe(e));
            }
        }, "saves-restore").start();
    }
    // The chosen document, emptied first: "w" alone leaves the end of a longer file that was there
    // (a log saved over an older, longer one kept the old one's tail). A provider without "wt" gets "w".
    private static OutputStream openTruncated(Context app, Uri uri) throws IOException {
        try {
            return app.getContentResolver().openOutputStream(uri, "wt");
        } catch (IllegalArgumentException | UnsupportedOperationException | java.io.FileNotFoundException e) {
            return app.getContentResolver().openOutputStream(uri, "w");
        }
    }
    private void chooseGameToRemove() {
        if (busy) return;
        java.util.List<String> present = new java.util.ArrayList<>();
        for (String game : DeviceRecipe.GAMES) if (discFile(this, game).isFile()) present.add(game);
        if (present.isEmpty()) return;
        if (present.size() == 1) { confirmRemove(present.get(0)); return; }
        String[] titles = new String[present.size()];
        for (int i = 0; i < titles.length; ++i) titles[i] = DeviceRecipe.title(present.get(i));
        new AlertDialog.Builder(this).setTitle(Say.it(this, "Remove which game?"))
            .setItems(titles, (d, which) -> confirmRemove(present.get(which))).setNegativeButton(Say.it(this, "Cancel"), null).show();
    }
    private void confirmRemove(String game) {
        if (isFinishing() || isDestroyed()) return;
        long mb = (discFile(this, game).length() + DeviceBuild.library(this, game).length()) / MB;
        new AlertDialog.Builder(this).setTitle(Say.it(this, "Remove " + DeviceRecipe.title(game) + "?"))
            .setMessage(Say.it(this, "Its disc copy and build are taken off this device (about " + mb + " MB). Its saves are kept: "
                + "add the disc again to play on where you were."))
            .setPositiveButton(Say.it(this, "Remove"), (d, which) -> removeGame(game)).setNegativeButton(Say.it(this, "Cancel"), null).show();
    }
    private void removeGame(String game) {
        if (busy) return;
        Context app = getApplicationContext();
        begin("Removing " + DeviceRecipe.title(game) + "…");
        new Thread(() -> {
            try {
                // A game still closing holds its disc open: it ends first, as before a game starts.
                if (!DeviceBuild.endGameProcess(app)) throw new IOException("The game is still closing. Try again in a moment.");
                DeviceBuild.removeGame(app, game, importDestination(app, game));
                endTask(null, null);
                onScreen(screen -> screen.status.setText(Say.it(screen, "Removed " + DeviceRecipe.title(game) + ". Its saves are kept.")));
            } catch (Exception e) {
                endTask("Could not remove the game", describe(e));
            }
        }, "game-remove").start();
    }
}
