package io.github.qilin1066.tokyobus;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Bundle;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;

public final class LauncherActivity extends Activity {
    private static final int IMPORT = 1, EXPORT_LOG = 2;
    private Button choose, log;
    // Each game's Build or Play button (DeviceRecipe.GAMES), shown once its disc is imported.
    private final java.util.List<Button> games = new java.util.ArrayList<>();
    private boolean copying;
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
    private boolean hasVulkan13() {
        for (FeatureInfo f : getPackageManager().getSystemAvailableFeatures())
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(f.name) && f.version >= 0x00403000) return true;
        return false;
    }
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        // The Tokyo Bus Guide app before this one held both games: its disc becomes Tokyo Bus Guide's.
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
            + "build that game on this device. With both discs, add each: every game keeps its own build and saves. "
            + "Connect a game controller to play.");
        instruction.setPadding(0, 8, 0, 12); view.addView(instruction);
        choose = new Button(this); choose.setAllCaps(false); view.addView(choose);
        choose.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*").addCategory(Intent.CATEGORY_OPENABLE);
            startActivityForResult(i, IMPORT);
        });
        for (String game : DeviceRecipe.GAMES) {
            Button play = new Button(this); play.setAllCaps(false); view.addView(play); games.add(play);
            play.setOnClickListener(v -> {
                if (DeviceBuild.ready(this, game)) startGame(game);
                else buildGame(game);
            });
        }
        log = new Button(this); log.setText("Save troubleshooting log"); log.setAllCaps(false); view.addView(log);
        log.setOnClickListener(v -> {
            if (!logFile().isFile()) { message("No log yet", "Build or start the game first."); return; }
            startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, logFile().getName()), EXPORT_LOG);
        });
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        update();
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        if (BuildConfig.DEBUG && state == null && getIntent().getBooleanExtra("qilin.selftest", false)) selfTest();
    }
    private void selfTest() {
        copying = true; update();
        new Thread(() -> {
            String result;
            try {
                DeviceBuild.selfTest(this, value -> runOnUiThread(() -> status.setText(value)));
                result = "SELFTEST OK\n";
            } catch (Exception e) {
                result = "SELFTEST FAILED: " + e + "\n";
            }
            try {
                java.nio.file.Files.write(DeviceBuild.log(this).toPath(), result.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                    java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
            } catch (java.io.IOException ignored) {}
            String shown = result.trim();
            runOnUiThread(() -> { copying = false; update(); status.setText(shown); });
        }, "self-test").start();
    }
    // The newest of the build log and the games' own logs: the one the last "See the build log", or
    // the game last played, meant.
    private File logFile() {
        File newest = DeviceBuild.log(this);
        for (String game : DeviceRecipe.GAMES) {
            File log = new File(getFilesDir(), "qilin/" + game + "/" + game + ".log");
            if (log.isFile() && (!newest.isFile() || log.lastModified() > newest.lastModified())) newest = log;
        }
        return newest;
    }
    private void update() {
        choose.setEnabled(!copying); log.setEnabled(!copying);
        if (copying) { for (Button play : games) play.setEnabled(false); return; }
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
            play.setEnabled(supported && has);
        }
        status.setText(!supported ? "This device needs a Vulkan 1.3 driver to play."
            : imported == 0 ? "Choose your game to get started" : ready == imported ? "Ready to play" : "Ready to build your game");
        choose.setText(imported > 0 ? "Add or change a game image" : "Choose game image");
    }
    private void buildGame(String game) {
        copying = true;
        update();
        new Thread(() -> {
            try {
                DeviceBuild.build(this, game, value -> runOnUiThread(() -> status.setText(value)));
                runOnUiThread(() -> { copying = false; update(); });
            } catch (Exception e) {
                runOnUiThread(() -> {
                    copying = false;
                    update();
                    message("Could not build the game", e.getMessage());
                });
            }
        }, "device-build").start();
    }
    // The game in a new :game process: the last game's, should it still be ending, ends first
    // (DeviceBuild.endGameProcess), so that no process ever holds two games' libraries.
    private void startGame(String game) {
        copying = true;
        update();
        status.setText("Starting " + DeviceRecipe.title(game) + "…");
        new Thread(() -> {
            boolean ended;
            try {
                ended = DeviceBuild.endGameProcess(this);
            } catch (InterruptedException e) {
                ended = false;
            }
            boolean start = ended;
            runOnUiThread(() -> {
                copying = false;
                update();
                if (start) startActivity(new Intent(this, GameActivity.class).putExtra(GameActivity.GAME, game));
                else message("Could not start the game", "The last game is still closing. Try again in a moment.");
            });
        }, "game-start").start();
    }
    private void message(String title, String text) {
        new AlertDialog.Builder(this).setTitle(title).setMessage(text).setPositiveButton("OK", null).show();
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (copying) return;
        Uri uri = data.getData();
        copying = true; update();
        status.setText(request == IMPORT ? "Copying disc image…" : "Exporting log…");
        new Thread(() -> {
            try {
                if (request == IMPORT) {
                    DeviceBuild.importDisc(this, incoming(this), game -> importDestination(this, game), "disc.importing.iso", temporary -> {
                        try (InputStream in = getContentResolver().openInputStream(uri);
                             OutputStream out = new FileOutputStream(temporary)) {
                            if (in == null) throw new java.io.IOException("Cannot open the selected file.");
                            byte[] buffer = new byte[1024 * 1024]; int n; long copied = 0, shown = -1;
                            while ((n = in.read(buffer)) != -1) {
                                out.write(buffer, 0, n); copied += n;
                                long mb = copied / (1024 * 1024);
                                if (mb / 8 != shown) {
                                    shown = mb / 8;
                                    runOnUiThread(() -> status.setText("Preparing your game… " + mb + " MB copied"));
                                }
                            }
                        }
                        runOnUiThread(() -> status.setText("Checking which game it is…"));
                        return temporary;
                    });
                } else if (request == EXPORT_LOG) {
                    try (InputStream in = new FileInputStream(logFile());
                         OutputStream out = getContentResolver().openOutputStream(uri)) {
                        if (out == null) throw new java.io.IOException("Cannot write the log.");
                        byte[] buffer = new byte[65536]; int n;
                        while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n);
                    }
                }
                runOnUiThread(() -> { copying = false; update(); });
            } catch (Exception e) {
                runOnUiThread(() -> { copying = false; update(); message("Could not complete the copy", e.getMessage() != null ? e.getMessage() : e.toString()); });
            }
        }, "disc-copy").start();
    }
}
