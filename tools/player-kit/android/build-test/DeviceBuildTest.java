package io.github.qilin1066.tokyobus;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

// The app's own build (DeviceBuild, DeviceRecipe) on a desktop JVM, with stand-ins for Android and for the programs it
// starts (host/tests/android): a library cut short, programs Android ends, a copy, and work cut off with the app.
//   DeviceBuildTest <empty folder> <tool.sh, or a program that does the same>
public final class DeviceBuildTest {
    private static Path top, tool;
    private static int phones;
    private static final String GAME = DeviceRecipe.GAMES.get(0);

    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    // A version of the app: its compiler's files, one header's text among them.
    private static void install(Path home, String version, String header) throws IOException {
        write(home.resolve("base.apk"), version);
        try (ZipOutputStream kit = new ZipOutputStream(Files.newOutputStream(home.resolve("device-kit.zip")))) {
            for (String name : List.of("runtime.a", "libs.a", "builtins.a", "include/a.h",
                    "clang/include/a.h", "sysroot/usr/include/c++/v1/vector", "sysroot/usr/lib/aarch64-linux-android/33/crtbegin_so.o",
                    "sysroot/usr/lib/x86_64-linux-android/33/crtbegin_so.o")) {
                kit.putNextEntry(new ZipEntry(name));
                kit.write((name.startsWith("include/") ? header : name.endsWith(".a") ? version : "x").getBytes(StandardCharsets.UTF_8));
            }
        }
    }
    // A phone with the app installed and a disc copied; `fail` is tool.sh's.
    private static Context phone(String fail) throws IOException, InterruptedException {
        Path home = Files.createDirectories(top.resolve("phone" + ++phones));
        Path lib = Files.createDirectories(home.resolve("lib"));
        Files.createDirectories(home.resolve("files"));
        for (String name : List.of("qilin_lift", "qilin_clang")) {
            Files.copy(tool, lib.resolve("lib" + name + ".so"));
            check(lib.resolve("lib" + name + ".so").toFile().setExecutable(true), "a program that can be started");
        }
        install(home, "app", "x");
        Context c = new Context(home.toFile());
        add(c, "disc");
        Files.deleteIfExists(home.resolve("files/calls"));
        if (fail != null) write(home.resolve("files/fail"), fail + "\n");
        return c;
    }
    private static void write(Path file, String text) throws IOException { Files.write(file, text.getBytes(StandardCharsets.UTF_8)); }
    private static long calls(Context c, String step) throws IOException {
        return Files.readAllLines(c.getFilesDir().toPath().resolve("calls")).stream().filter(step::equals).count();
    }
    // The build's failure in words, or null.
    private static String build(Context c) throws InterruptedException {
        try {
            DeviceBuild.build(c, GAME, text -> {});
            return null;
        } catch (IOException e) {
            return e.getMessage();
        }
    }
    private static boolean ready(Context c) { return DeviceBuild.ready(c, GAME); }
    private static File library(Context c) { return DeviceBuild.library(c, GAME); }
    // A copy of a disc holding `text`, as the start screen makes it.
    private static void add(Context c, String text) throws IOException, InterruptedException {
        DeviceBuild.importDisc(c, new File(c.getFilesDir(), "incoming"), game -> LauncherActivity.place(c), "disc.importing", incoming -> {
            write(incoming.toPath(), text);
            return incoming;
        });
    }

    private static void cutShort() throws IOException, InterruptedException {
        Context c = phone(null);
        check(!ready(c), "nothing built yet");
        check(build(c) == null && ready(c), "built");
        check(calls(c, "lift") == 1 && calls(c, "ld.lld") == 1, "each step once");
        long compiled = calls(c, "clang"), whole = library(c).length();
        check(library(c).setWritable(true), "the library can be cut");
        write(library(c).toPath(), "cut");
        check(!ready(c), "a library cut short isn't ready to play");
        check(build(c) == null && ready(c) && library(c).length() == whole, "and building mends it");
        check(calls(c, "clang") == compiled, "from the files compiled before");
    }

    private static void ended() throws IOException, InterruptedException {
        for (String step : List.of("lift", "vu", "ld.lld")) {
            Context c = phone(step + " 2 137");
            String said = build(c);
            check(said == null && ready(c), step + " ended twice: built all the same, not \"" + said + "\"");
            check(calls(c, step) == 3, step + " started three times");
            check(calls(c, "clang") == 5, "the half file an ended " + step + " left isn't compiled");
            c = phone(step + " 9 137");
            said = build(c);
            check(said != null && said.contains("short of memory") && !ready(c), "the reason, not \"" + said + "\"");
            check(calls(c, step) == 3, step + " started again twice at most");
            c = phone(step + " 9 1");
            said = build(c);
            check(said != null && said.contains("(1)") && calls(c, step) == 1, step + " that failed by itself isn't started again");
        }
        Context c = phone("clang 99 137");
        String said = build(c);
        check(said != null && said.contains("short of memory"), "the reason for a compiler, not \"" + said + "\"");
    }

    // An update builds the game again, and compiles what it changed: nothing where the compiler, its headers and the
    // recompiled code are the same, all of it for another header or compiler.
    private static void updates() throws IOException, InterruptedException {
        Context c = phone(null);
        Path home = c.getFilesDir().toPath().getParent();
        check(build(c) == null && ready(c), "built");
        final long all = calls(c, "clang");
        install(home, "app, the next version", "x");
        check(rebuilt(c) == 0, "an update that changes none of it compiles nothing");
        install(home, "app, the version after that", "y");
        check(rebuilt(c) == all, "another header compiles all of it");
        install(home, "app, the one after", "y");
        Files.write(home.resolve("lib/libqilin_clang.so"), "\n#".getBytes(StandardCharsets.UTF_8), java.nio.file.StandardOpenOption.APPEND);
        check(rebuilt(c) == all, "another compiler does too");
    }
    // How many files the build after an update compiled.
    private static long rebuilt(Context c) throws IOException, InterruptedException {
        final long before = calls(c, "clang"), links = calls(c, "ld.lld");
        check(!ready(c) && library(c).setWritable(true), "an update is built anew");
        check(build(c) == null && ready(c) && calls(c, "ld.lld") == links + 1, "and is");
        return calls(c, "clang") - before;
    }

    private static void copies() throws IOException, InterruptedException {
        Context c = phone(null);
        check(build(c) == null && ready(c), "built");
        add(c, "another disc");
        check(new String(Files.readAllBytes(LauncherActivity.disc(c).toPath()), StandardCharsets.UTF_8).equals("another disc"), "the new copy");
        check(!ready(c) && library(c).setWritable(true), "is to be built");  // (Windows replaces no read-only file)
        check(build(c) == null && ready(c), "and is");
        try (java.util.stream.Stream<Path> files = Files.walk(c.getFilesDir().toPath().resolve("discs"))) {
            check(files.filter(Files::isRegularFile).count() == 1, "the old copy is gone");
        }
    }

    private static void cutOff() {
        File note = top.resolve("underway").toFile();
        check(Durable.cutOff(note) == null, "nothing was under way");
        Durable.begin(note, "device-build");
        String[] said = Durable.cutOff(note);
        check(said != null && said[0].contains("build") && said[1].contains("Build again"), "a build cut off is told");
        check(Durable.cutOff(note) == null, "once");
        Durable.begin(note, "disc-copy");
        said = Durable.cutOff(note);
        check(said != null && said[0].contains("copy") && said[1].contains("Choose the game again"), "a copy too");
        Durable.begin(note, "disc-copy");
        Durable.end(note);
        check(Durable.cutOff(note) == null, "one that ended isn't");
    }

    public static void main(String[] args) throws IOException, InterruptedException {
        top = new File(args[0]).toPath();
        tool = new File(args[1]).toPath();
        cutShort();
        ended();
        updates();
        copies();
        cutOff();
        System.out.println("DeviceBuildTest: passed");
    }
}

// The start screen's part in a build: where the disc is.
final class LauncherActivity {
    private LauncherActivity() {}
    static File place(Context c) { return new File(c.getFilesDir(), "discs/disc.iso"); }
    static File disc(Context c) { return discFile(c, DeviceRecipe.GAMES.get(0)); }
    static File discFile(Context c, String game) { return DeviceBuild.importedImage(c, game, place(c)); }
}

final class BuildConfig {
    static final boolean DEBUG = false;
    private BuildConfig() {}
}
