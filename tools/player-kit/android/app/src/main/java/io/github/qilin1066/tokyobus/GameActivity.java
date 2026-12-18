package io.github.qilin1066.tokyobus;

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

    @Override protected String getMainSharedObject() {
        return DeviceBuild.library(this, game()).getAbsolutePath();
    }

    @Override protected String[] getArguments() {
        return new String[] { LauncherActivity.discFile(this, game()).getAbsolutePath() };
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        if (isFinishing()) android.os.Process.killProcess(android.os.Process.myPid());
    }
}
