package io.github.qilin1066.tokyobus;

import android.app.GameManager;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.os.PowerManager;
import android.view.Display;
import android.view.Surface;
import android.view.SurfaceHolder;
import java.util.List;
import org.libsdl.app.SDLActivity;

public final class GameActivity extends SDLActivity {
    // The game to start (DeviceRecipe.GAMES), from LauncherActivity.
    static final String GAME = "io.github.qilin1066.tokyobus.game";
    // The game library this process has loaded: one only, never a second game's beside it.
    private static String loaded;

    private String game() {
        String game = getIntent().getStringExtra(GAME);
        return game != null ? game : DeviceRecipe.GAMES.get(0);
    }

    @Override public void loadLibraries() {
        String library = getMainSharedObject();
        // LauncherActivity starts a game only once the last game's process has ended; should this
        // process still hold another game's library, SDL shows this and the screen closes (and,
        // finishing, ends the process) instead of loading a second game into it.
        if (loaded != null && !loaded.equals(library))
            throw new UnsatisfiedLinkError("The last game was still closing. Start this one again.");
        // Started from Recents, the game's screen can come back after its build no longer matches
        // (an app update, the disc changed or removed): the launcher says to build again, instead of
        // a stale library starting or a missing one failing with dlopen's message.
        if (loaded == null && !DeviceBuild.ready(this, game()))
            throw new UnsatisfiedLinkError(DeviceRecipe.title(game()) + " needs to be built again: open "
                + getString(R.string.app_name) + " and tap Build " + DeviceRecipe.title(game()) + ".");
        System.load(library);
        loaded = library;
        nativeSetenv("XDG_DATA_HOME", getFilesDir().getAbsolutePath());
    }

    @Override protected void onCreate(android.os.Bundle state) {
        super.onCreate(state);
        // The edges are the thumbs' too, not the system's gestures'.
        getWindow().getDecorView().addOnLayoutChangeListener((view, left, top, right, bottom, l, t, r, b) ->
                view.setSystemGestureExclusionRects(List.of(new Rect(0, 0, right - left, bottom - top))));
        followPictureRate();
    }

    @Override protected String getMainSharedObject() {
        return DeviceBuild.library(this, game()).getAbsolutePath();
    }

    @Override protected String[] getArguments() {
        return new String[] { LauncherActivity.discFile(this, game()).getAbsolutePath() };
    }

    // Whether the player saves the battery: Android's battery saver, or its game dashboard's "Battery saver" for this game.
    // Asked by the game (host/src/heat.cpp).
    public boolean savesPower() {
        PowerManager power = getSystemService(PowerManager.class);
        GameManager games = getSystemService(GameManager.class);
        return power != null && power.isPowerSaveMode() || games != null && games.getGameMode() == GameManager.GAME_MODE_BATTERY;
    }

    // The game's word (main.cpp): the pictures a second it shows, 0 for as many as the screen does. The screen's own rate
    // then follows where it can do so unseen: 60 pictures a second on a screen at 90 come unevenly, and one at 120 only
    // empties the battery.
    private static final int PICTURE_RATE = 0x8001;
    private int pictureRate;

    private void askPictureRate() {
        Surface surface = mSurface.getHolder().getSurface();
        if (surface.isValid()) surface.setFrameRate(pictureRate, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
    }

    @Override protected boolean onUnhandledMessage(int command, Object value) {
        if (command != PICTURE_RATE || !(value instanceof Integer)) return false;
        pictureRate = (Integer)value;
        if (mSurface != null) askPictureRate();
        return true;
    }

    // SDL reads the screen's rate only when the surface changes, and the game times its frames by it.
    private float screenRate;
    private final DisplayManager.DisplayListener screens = new DisplayManager.DisplayListener() {
        @Override public void onDisplayAdded(int display) {}
        @Override public void onDisplayRemoved(int display) {}
        @Override public void onDisplayChanged(int display) {
            Display screen = getDisplay();
            if (screen == null || screen.getDisplayId() != display || mSurface == null) return;
            float rate = screen.getRefreshRate();
            Rect picture = mSurface.getHolder().getSurfaceFrame(), whole = getWindowManager().getMaximumWindowMetrics().getBounds();
            if (Math.abs(rate - screenRate) < 0.5f || picture.isEmpty() || !mSurface.getHolder().getSurface().isValid()) return;
            screenRate = rate;
            nativeSetScreenResolution(picture.width(), picture.height(), whole.width(), whole.height(),
                getResources().getConfiguration().densityDpi / 160f, rate);
            onNativeResize();
        }
    };

    private void followPictureRate() {
        if (mSurface == null) return;
        mSurface.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder holder) { askPictureRate(); }  // (a new one after each time away)
            @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}
            @Override public void surfaceDestroyed(SurfaceHolder holder) {}
        });
        getSystemService(DisplayManager.class).registerDisplayListener(screens, null);
    }

    @Override protected void onDestroy() {
        // SDL gives the game a second to end, and then its process is ended below: a save being written can take
        // longer. (The game ends the process itself once everything is written.)
        Thread game = mSDLThread;
        if (game != null && game.isAlive()) {
            nativeSendQuit();
            try {
                game.join(5000);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
        getSystemService(DisplayManager.class).unregisterDisplayListener(screens);
        super.onDestroy();
        if (isFinishing()) android.os.Process.killProcess(android.os.Process.myPid());
    }
}
