package io.github.qilin1066.tokyobus;

import android.app.ActivityManager;
import android.content.Context;
import android.os.SystemClock;
import android.os.storage.StorageManager;
import android.util.Log;
import java.io.BufferedInputStream;
import java.io.File;
import java.io.IOException;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.FileVisitResult;
import java.nio.file.LinkOption;
import java.nio.file.NoSuchFileException;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.UUID;
import java.util.concurrent.Callable;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.function.Consumer;
import java.util.stream.Collectors;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

final class DeviceBuild {
    // The CPU the app's libraries were installed for: ARM64 on a phone, x86_64 in CI's emulator
    // (the self-test APK). Everything the build compiles and links is for that CPU.
    private static final boolean X86_64 = System.getProperty("os.arch", "").contains("x86_64");
    private static final String TRIPLE = X86_64 ? "x86_64-linux-android" : "aarch64-linux-android";
    private static final String PLATFORM = TRIPLE + "33";

    private DeviceBuild() {}

    static File tool(Context context, String name) {
        return new File(context.getApplicationInfo().nativeLibraryDir, "lib" + name + ".so");
    }

    static boolean installed(Context context) { return context.getPackageName().endsWith(".device"); }

    // A game runs in a process of its own (GameActivity's, ":game"), which ends itself when the
    // game's screen closes. Before a game starts, the last game's process, should it still be
    // ending, is waited for, and ended if it lingers: a game's library is only ever loaded into a
    // new process, never beside another game's. False if it would not end.
    static boolean endGameProcess(Context context) throws InterruptedException {
        ActivityManager manager = context.getSystemService(ActivityManager.class);
        String name = context.getPackageName() + ":game";
        long deadline = SystemClock.uptimeMillis() + 5000;
        boolean ended = false;
        for (;;) {
            int pid = 0;
            List<ActivityManager.RunningAppProcessInfo> processes = manager.getRunningAppProcesses();
            if (processes != null)
                for (ActivityManager.RunningAppProcessInfo process : processes)
                    if (name.equals(process.processName)) pid = process.pid;
            if (pid == 0) return true;
            if (SystemClock.uptimeMillis() >= deadline) {
                if (ended) return false;
                android.os.Process.killProcess(pid);
                ended = true;
                deadline = SystemClock.uptimeMillis() + 3000;
            }
            Thread.sleep(50);
        }
    }

    static File log(Context context) { return new File(context.getFilesDir(), "device-build.log"); }

    // The compiler kit, the build lock and the self-test, which the games share.
    private static Path root(Context context) {
        return context.getDir("recompile", Context.MODE_PRIVATE).toPath();
    }

    // One game's build: its library, its receipt and its disc selection (DeviceRecipe.GAMES).
    private static Path work(Context context, String game) throws IOException {
        if (!DeviceRecipe.GAMES.contains(game)) throw new IOException("Unknown game " + game + ".");
        return Files.createDirectories(root(context).resolve("games").resolve(game));
    }

    static File library(Context context, String game) {
        return root(context).resolve("games").resolve(game).resolve("libmain.so").toFile();
    }

    private static String kitId(Context context) {
        File apk = new File(context.getApplicationInfo().sourceDir);
        return apk.getPath() + ":" + apk.length() + ":" + apk.lastModified();
    }

    private static String inputId(Context context, String game) throws IOException {
        String selection = imageSelection(context, game);
        String apk = kitId(context);
        if (!selection.isEmpty()) apk += ":" + selection;
        File disc = DeviceRecipe.identityFile(context, game);
        return apk + ":" + disc.length() + ":" + disc.lastModified();
    }

    private static String readText(Path file) throws IOException {
        return new String(Files.readAllBytes(file), StandardCharsets.UTF_8);
    }

    private static void writeText(Path file, String contents) throws IOException {
        Files.write(file, contents.getBytes(StandardCharsets.UTF_8));
    }

    static boolean ready(Context context, String game) {
        if (!installed(context)) return true;
        try {
            File built = library(context, game);
            return DeviceRecipe.identityFile(context, game).exists() && built.isFile() && built.length() > 0 &&
                   readText(work(context, game).resolve("complete")).equals(Durable.receipt(inputId(context, game), built));
        } catch (IOException e) {
            return false;
        }
    }

    private static boolean kitComplete(Path kit) {
        return presentFile(kit.resolve("runtime.a")) && presentFile(kit.resolve("builtins.a")) &&
               presentFile(kit.resolve("sysroot/usr/lib").resolve(TRIPLE).resolve("33/crtbegin_so.o")) &&
               Files.isDirectory(kit.resolve("sysroot/usr/include/c++/v1")) &&
               Files.isDirectory(kit.resolve("clang/include")) && Files.isDirectory(kit.resolve("include"));
    }

    private static boolean presentFile(Path path) {
        File file = path.toFile();
        return file.isFile() && file.length() > 0;
    }

    private static void unpack(Context context, Path kit) throws IOException {
        Path marker = kit.resolve("apk-version");
        String version = kitId(context);
        if (presentFile(marker) && readText(marker).equals(version) && kitComplete(kit)) return;
        // An interrupted extraction or an APK update can leave files the new kit no longer supplies.
        clearTree(kit);
        try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(
                context.getAssets().open("device-kit.zip")))) {
            for (ZipEntry entry = zip.getNextEntry(); entry != null; entry = zip.getNextEntry()) {
                Path output = kit.resolve(entry.getName()).normalize();
                if (!output.startsWith(kit) || output.equals(marker) || output.equals(kit))
                    throw new IOException("Invalid path in the compiler kit");
                if (entry.isDirectory()) Files.createDirectories(output);
                else {
                    Files.createDirectories(output.getParent());
                    Files.copy(zip, output, StandardCopyOption.REPLACE_EXISTING);
                }
            }
        }
        if (!kitComplete(kit)) throw new IOException("The compiler kit is incomplete. Reinstall the app.");
        writeText(kit.resolve("compiler-id"), compilerId(context, kit));
        writeText(marker, version);
    }

    // What the compiled files depend on besides themselves: the compiler, and every header it may read, by their
    // contents (an app update that brings the same ones keeps the files).
    private static String compilerId(Context context, Path kit) throws IOException {
        List<String> parts = new ArrayList<>(List.of(ObjectCache.digest(tool(context, "qilin_clang").toPath())));
        for (String folder : List.of("include", "clang/include", "sysroot/usr/include")) {
            List<Path> headers;
            try (Stream<Path> found = Files.walk(kit.resolve(folder))) {
                headers = found.filter(Files::isRegularFile).sorted().collect(Collectors.toList());
            }
            for (Path header : headers) {
                parts.add(kit.relativize(header).toString());
                parts.add(ObjectCache.digest(header));
            }
        }
        return ObjectCache.key(parts);
    }

    // Other apps' caches count as free in Android's settings, but are removed only for an app that asks: a device with
    // room by its own count was refused.
    static long freeSpace(Context context, File folder) {
        long now = folder.getUsableSpace();
        try {
            StorageManager storage = context.getSystemService(StorageManager.class);
            return Math.max(now, storage.getAllocatableBytes(storage.getUuidForPath(folder)));
        } catch (IOException | RuntimeException e) {
            Log.w("QilinImport", "Android doesn't say how much can be freed", e);
            return now;
        }
    }

    // Has Android remove other apps' caches where that is needed for so many bytes.
    static void makeRoom(Context context, File folder, long bytes) {
        if (folder.getUsableSpace() >= bytes) return;
        try {
            StorageManager storage = context.getSystemService(StorageManager.class);
            storage.allocateBytes(storage.getUuidForPath(folder), bytes);
        } catch (IOException | RuntimeException e) {
            Log.w("QilinImport", "Android didn't make room", e);  // the copy itself says if the device fills
        }
    }

    // A program that ran and failed, with its exit code.
    private static final class StageFailed extends IOException {
        private static final long serialVersionUID = 1;
        final int code;
        StageFailed(String stage, int code) {
            super(stage + " failed (" + code + "). See the build log.");
            this.code = code;
        }
    }

    static void run(Context context, Path directory, String stage, List<String> args)
            throws IOException, InterruptedException {
        run(context, directory, stage, args, log(context));
    }

    // The same, with the program's output and the stage's name appended to a log of its own (a compile
    // running beside others: each has its log, joined into the build log in order once they end).
    static void run(Context context, Path directory, String stage, List<String> args, File output)
            throws IOException, InterruptedException {
        // The self-test APK runs each program under its tracer (selftest-trace.c): a call the system
        // call filter refuses is named in the log.
        File tracer = tool(context, "qilin_trace");
        if (BuildConfig.DEBUG && tracer.exists()) {
            List<String> traced = new ArrayList<>(args);
            traced.add(0, tracer.getPath());
            args = traced;
        }
        ProcessBuilder process = new ProcessBuilder(args);
        process.directory(directory.toFile());
        process.environment().put("TMPDIR", directory.toString());
        // An app has no home folder; zig's compiler wants one, and its caches, somewhere it can write.
        String home = context.getFilesDir().getPath();
        process.environment().put("HOME", home);
        process.environment().put("ZIG_GLOBAL_CACHE_DIR", home + "/zig-cache");
        process.environment().put("ZIG_LOCAL_CACHE_DIR", home + "/zig-cache");
        process.redirectErrorStream(true);
        process.redirectOutput(ProcessBuilder.Redirect.appendTo(output));
        Files.write(output.toPath(), ("\n" + stage + "\n").getBytes(StandardCharsets.UTF_8),
            StandardOpenOption.CREATE, StandardOpenOption.APPEND);
        Process child;
        try {
            child = process.start();
        } catch (IOException e) {
            throw new IOException(stage + " could not start: " + e.getMessage(), e);
        }
        try {
            int code = child.waitFor();
            if (code != 0) throw new StageFailed(stage, code);
        } catch (InterruptedException e) {
            child.destroyForcibly();
            // Keep the job directory and lock until the native process has actually stopped.
            for (;;) {
                try {
                    child.waitFor();
                    break;
                } catch (InterruptedException repeated) {
                    e.addSuppressed(repeated);
                }
            }
            Thread.currentThread().interrupt();
            throw e;
        }
    }

    // For the build's long steps: a program Android ended for want of memory (signal 9, exit code 137) is started again
    // after a moment, twice at most, `written` (a folder only it writes to, or null) emptied first. One that failed by
    // itself isn't.
    static void runAgain(Context context, Path directory, String stage, List<String> args, Path written)
            throws IOException, InterruptedException {
        for (int left = 2;; --left) {
            try {
                run(context, directory, stage, args);
                return;
            } catch (StageFailed e) {
                if (e.code != 137) throw e;
                if (left == 0)
                    throw new IOException("Android ended a step of the build (" + stage + ") because this device ran short of "
                        + "memory. Close your other apps, then build again: the files compiled so far are kept.", e);
            }
            Files.write(log(context).toPath(), (stage + " was ended by Android; again\n").getBytes(StandardCharsets.UTF_8),
                StandardOpenOption.CREATE, StandardOpenOption.APPEND);
            Thread.sleep(PAUSE);
            if (written != null) {
                clearTree(written);
                Files.createDirectory(written);
            }
        }
    }
    private static final long PAUSE = Long.getLong("qilin.pause", 5000);  // (shorter in DeviceBuildTest)

    private static void checkDisc(Context context, String game, File disc) throws IOException, InterruptedException {
        DeviceRecipe.checkDisc(context, game, root(context), disc);
    }

    interface LockedOperation {
        void run() throws IOException, InterruptedException;
    }

    private static void withBuildLock(Path root, LockedOperation operation) throws IOException, InterruptedException {
        try (FileChannel channel = FileChannel.open(root.resolve("build.lock"),
                StandardOpenOption.CREATE, StandardOpenOption.WRITE);
             FileLock lock = channel.tryLock()) {
            if (lock == null) throw new IOException("A build or game import is already running.");
            operation.run();
        } catch (OverlappingFileLockException e) {
            throw new IOException("A build or game import is already running.", e);
        }
    }

    private static String imageSelection(Context context, String game) throws IOException {
        try {
            String selection = readText(work(context, game).resolve("image-selection"));
            if (!selection.matches("[01]:[0-9a-f-]{36}")) throw new IOException("Invalid imported game selection.");
            return selection;
        } catch (NoSuchFileException e) {
            return "";  // An image installed before imports used two destinations.
        }
    }

    private static Path imagePath(File original, String selection) {
        Path primary = original.toPath();
        return selection.startsWith("1:") ? primary.resolveSibling(".qilin-alternate").resolve(primary.getFileName()) : primary;
    }

    static File importedImage(Context context, String game, File original) {
        try {
            return imagePath(original, imageSelection(context, game)).toFile();
        } catch (IOException e) {
            Log.w("QilinImport", "Cannot read the imported game selection", e);
            return root(context).resolve("unavailable-image").toFile();
        }
    }

    interface ImportCopy {
        void copy(File temporary) throws IOException, InterruptedException;
    }

    // Copies the player's disc into incoming (a new file or folder) and returns the disc image in it.
    interface DiscCopy {
        File copy(File incoming) throws IOException, InterruptedException;
    }

    // Where a game's imported disc goes (LauncherActivity), beside incoming.
    interface Destination {
        File of(String game);
    }

    // The disc the player chose: copied to incoming, told which game it is (DeviceRecipe.gameOf, as
    // the desktop launcher tells) and moved to that game's place, replacing that game's earlier disc
    // only. Returns the game.
    static String importDisc(Context context, File incoming, Destination destination, String stagingName, DiscCopy copy)
            throws IOException, InterruptedException {
        Path root = root(context);
        String[] game = new String[1];
        withBuildLock(root, () -> {
            clearTree(incoming.toPath());
            try {
                File image = copy.copy(incoming);
                if (!Files.isDirectory(incoming.toPath()) && !presentFile(incoming.toPath()))
                    throw new IOException("The game copy is empty or missing.");
                game[0] = installed(context) ? DeviceRecipe.gameOf(context, root, image) : DeviceRecipe.GAMES.get(0);
                importLocked(context, game[0], destination.of(game[0]), stagingName,
                    staged -> Files.move(incoming.toPath(), staged.toPath(), StandardCopyOption.ATOMIC_MOVE));
            } finally {
                try {
                    clearTree(incoming.toPath());
                } catch (IOException e) {
                    Log.w("QilinImport", "Cannot remove the incoming game copy", e);
                }
            }
        });
        return game[0];
    }

    // The app before it held both games kept one disc and one build at the top of these folders: its
    // application id is the first game's (app/build.gradle), so an update over it makes them that
    // game's. The build is redone anyway (an update changes kitId); the saves are the game's own
    // (files/qilin/<game>) and stay where they are.
    static void adoptSingleGameInstall(Context context, File oldOriginal, File newOriginal) {
        Path root = root(context);
        Path selection = root.resolve("image-selection");
        Path[] discs = { oldOriginal.toPath(), imagePath(oldOriginal, "1:") };
        boolean found = Files.exists(selection, LinkOption.NOFOLLOW_LINKS);
        for (Path disc : discs) found |= Files.exists(disc, LinkOption.NOFOLLOW_LINKS);
        if (!found) return;
        String game = DeviceRecipe.GAMES.get(0);
        try {
            withBuildLock(root, () -> {
                Path work = work(context, game);
                Path[] moved = { newOriginal.toPath(), imagePath(newOriginal, "1:") };
                for (int i = 0; i < discs.length; ++i) {
                    if (Files.notExists(discs[i], LinkOption.NOFOLLOW_LINKS)) continue;
                    Files.createDirectories(moved[i].getParent());
                    clearTree(moved[i]);
                    Files.move(discs[i], moved[i], StandardCopyOption.ATOMIC_MOVE);
                }
                if (Files.exists(selection, LinkOption.NOFOLLOW_LINKS))
                    Files.move(selection, work.resolve("image-selection"), StandardCopyOption.ATOMIC_MOVE,
                        StandardCopyOption.REPLACE_EXISTING);
                Files.deleteIfExists(root.resolve("complete"));
                Files.deleteIfExists(root.resolve("libmain.so"));
                clearTree(root.resolve("job"));
            });
        } catch (IOException | InterruptedException e) {
            Log.w("QilinImport", "Cannot take over the earlier app's game copy", e);
        }
    }

    private static void importLocked(Context context, String game, File original, String stagingName, ImportCopy copy)
            throws IOException, InterruptedException {
        Path root = work(context, game);
        String selection;
        try {
            selection = imageSelection(context, game);
        } catch (IOException e) {
            // A damaged selection hides the game's disc (importedImage); a new disc replaces it whichever
            // copy was meant, instead of this game never taking a disc again.
            Log.w("QilinImport", "Replacing an unreadable imported game selection", e);
            selection = "";
        }
        Path active = imagePath(original, selection);
        String nextSelection = (selection.startsWith("1:") ? "0:" : "1:") + UUID.randomUUID();
        Path next = imagePath(original, nextSelection);
        Path staged = next.resolveSibling(stagingName);
        Path receipt = root.resolve("image-selection.pending");
        Files.createDirectories(next.getParent());
        clearTree(staged);
        clearTree(next);

        boolean copied = false;
        try {
            copy.copy(staged.toFile());
            if (!Files.isDirectory(staged) && !presentFile(staged))
                throw new IOException("The game copy is empty or missing.");
            Durable.allToStorage(staged);  // (before the copy it replaces goes)
            Files.move(staged, next, StandardCopyOption.ATOMIC_MOVE);
            copied = true;
            writeText(receipt, nextSelection);
            Durable.toStorage(receipt);
            Files.move(receipt, root.resolve("image-selection"), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            Durable.listToStorage(next.getParent());
            Durable.listToStorage(root);
        } catch (IOException | InterruptedException | RuntimeException error) {
            discardFailedImport(staged, error);
            discardFailedImport(receipt, error);
            if (copied) discardFailedImport(next, error);
            throw error;
        }
        try {
            clearTree(active);
        } catch (IOException e) {
            Log.w("QilinImport", "Cannot remove the previous game copy", e);
        }
    }

    private static void discardFailedImport(Path file, Exception failure) {
        try {
            clearTree(file);
        } catch (IOException error) {
            failure.addSuppressed(error);
        }
    }

    static void build(Context context, String game, Consumer<String> progress) throws IOException, InterruptedException {
        withBuildLock(root(context), () -> {
            if (!ready(context, game)) buildLocked(context, game, progress);
        });
    }

    private static void clearTree(Path root) throws IOException {
        if (Files.notExists(root, LinkOption.NOFOLLOW_LINKS)) return;
        Files.walkFileTree(root, new SimpleFileVisitor<Path>() {
            @Override public FileVisitResult visitFile(Path file, BasicFileAttributes attributes) throws IOException {
                Files.delete(file);
                return FileVisitResult.CONTINUE;
            }

            @Override public FileVisitResult postVisitDirectory(Path directory, IOException error) throws IOException {
                if (error != null) throw error;
                Files.delete(directory);
                return FileVisitResult.CONTINUE;
            }
        });
    }

    private static final class BuildJob implements AutoCloseable {
        private final Path stage;

        BuildJob(Path stage) throws IOException {
            clearTree(stage);
            this.stage = Files.createDirectory(stage);
        }

        @Override public void close() throws IOException {
            clearTree(stage);
        }
    }

    // C++ sources (with the generated folder's headers) compiled and linked with the runtime into
    // libmain.so in the stage folder: the same steps for the game and for the self-test (which keeps nothing: cache is
    // null). A file an earlier build compiled from the same source isn't compiled again (ObjectCache).
    private static Path compileAndLink(Context context, Path kit, Path stage, Path generated, List<Path> sources,
                                       ObjectCache cache, Consumer<String> progress) throws IOException, InterruptedException {
        String clang = tool(context, "qilin_clang").getPath();
        Path include = kit.resolve("sysroot/usr/include");
        // What every file's result depends on besides its source: the flags, the compiler with its headers, and the
        // generated headers.
        List<String> flags = new ArrayList<>(List.of("--target=" + PLATFORM,
            "-std=c++23", "-O2", "-DNDEBUG", "-fPIC", "-ffp-contract=off", "-w", "-nostdinc"));
        flags.addAll(DeviceRecipe.compilerFlags());
        String[] objects = new String[sources.size()], keys = new String[sources.size()];
        List<Integer> order = new ArrayList<>();
        List<String> common = new ArrayList<>(flags);
        if (cache != null) {
            common.add(readText(kit.resolve("compiler-id")));
            List<Path> headers;
            try (Stream<Path> found = Files.walk(generated)) {
                headers = found.filter(file -> Files.isRegularFile(file) && !file.toString().endsWith(".cpp")).sorted()
                    .collect(Collectors.toList());
            }
            for (Path header : headers) {
                common.add(generated.relativize(header).toString());
                common.add(ObjectCache.digest(header));
            }
        }
        for (int i = 0; i < sources.size(); ++i) {
            if (cache != null) {
                List<String> parts = new ArrayList<>(common);
                parts.add(generated.relativize(sources.get(i)).toString());
                parts.add(ObjectCache.digest(sources.get(i)));
                keys[i] = ObjectCache.key(parts);
                Path kept = cache.find(keys[i]);
                if (kept != null) {
                    objects[i] = kept.toString();
                    continue;
                }
            }
            order.add(i);
        }
        final int kept = sources.size() - order.size();
        // The files compile side by side, as many at once as the cores and the memory free allow
        // (Work.compileJobs): one after another, a build took several times as long on an 8-core phone.
        ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
        ActivityManager manager = context.getSystemService(ActivityManager.class);
        if (manager != null) manager.getMemoryInfo(memory);
        int jobs = Work.compileJobs(Runtime.getRuntime().availableProcessors(), memory.availMem, order.size());
        Files.write(log(context).toPath(), ("\nCompiling " + order.size() + " files, " + jobs + " at once, " + kept + " kept from an earlier build ("
            + Runtime.getRuntime().availableProcessors() + " cores, " + memory.availMem / Work.MB + " MB of memory free)\n")
            .getBytes(StandardCharsets.UTF_8), StandardOpenOption.CREATE, StandardOpenOption.APPEND);
        List<Integer> again = Collections.synchronizedList(new ArrayList<>());
        List<List<String>> commands = new ArrayList<>(Collections.nCopies(sources.size(), null));
        List<Callable<Void>> tasks = new ArrayList<>();
        List<File> logs = new ArrayList<>();
        AtomicInteger done = new AtomicInteger(kept);
        progress.accept(Work.compileProgress(kept, sources.size(), jobs));
        for (int i : order) {
            Path source = sources.get(i);
            String object = stage.resolve("chunk-" + i + ".o").toString();
            List<String> compile = new ArrayList<>(List.of(clang, "clang"));
            compile.addAll(flags);
            compile.addAll(List.of("-isystem", include.resolve("c++/v1").toString(),
                "-isystem", kit.resolve("clang/include").toString(),
                "-isystem", include.resolve(TRIPLE).toString(), "-isystem", include.toString(),
                "-I", kit.resolve("include").toString(), "-I", generated.toString()));
            compile.addAll(List.of("-c", source.toString(), "-o", object));
            commands.set(i, compile);
            objects[i] = object;
            File jobLog = stage.resolve("chunk-" + i + ".log").toFile();
            logs.add(jobLog);
            String what = "Native compilation of " + source.getFileName();
            tasks.add(() -> {
                try {
                    run(context, stage, what, compile, jobLog);
                } catch (StageFailed e) {
                    if (!Work.killed(e.code)) throw e;
                    again.add(i);
                    return null;
                }
                if (cache != null) objects[i] = cache.keep(keys[i], new java.io.File(object).toPath()).toString();
                progress.accept(Work.compileProgress(done.incrementAndGet(), sources.size(), jobs));
                return null;
            });
        }
        compileAll(tasks, jobs, logs, log(context));
        // Those whose compiler Android ended beside the others, for want of memory: one at a time.
        for (int i : again) {
            runAgain(context, stage, "Native compilation of " + sources.get(i).getFileName() + ", again on its own", commands.get(i), null);
            if (cache != null) objects[i] = cache.keep(keys[i], new java.io.File(objects[i]).toPath()).toString();
            progress.accept(Work.compileProgress(done.incrementAndGet(), sources.size(), 1));
        }
        progress.accept("Linking the game runtime…");
        Path abiLib = kit.resolve("sysroot/usr/lib").resolve(TRIPLE);
        Path apiLib = abiLib.resolve("33");
        Path output = stage.resolve("libmain.so");
        List<String> link = new ArrayList<>(List.of(clang, "ld.lld", "-m", X86_64 ? "elf_x86_64" : "aarch64linux",
            "-shared", "--no-undefined", "--eh-frame-hdr"));
        if (!X86_64) link.add("--fix-cortex-a53-843419");
        link.addAll(List.of("-z", "now", "-z", "relro", "-z", "max-page-size=16384", "-soname", "libmain.so",
            "-o", output.toString(), apiLib.resolve("crtbegin_so.o").toString()));
        link.addAll(List.of(objects));
        link.addAll(List.of("--whole-archive", kit.resolve("runtime.a").toString(),
            "--no-whole-archive", kit.resolve("libs.a").toString(), "-L" + apiLib, "-L" + abiLib,
            "-landroid", "-llog", "-lOpenSLES", "--start-group", "-l:libc++_static.a",
            "-l:libc++abi.a", "-l:libunwind.a", kit.resolve("builtins.a").toString(),
            "--end-group", "-ldl", "-lm", "-lc", apiLib.resolve("crtend_so.o").toString()));
        runAgain(context, stage, "Native linker", link, null);
        return output;
    }

    // Runs the compiles, jobs at a time; the first failure stops the others (their compilers ended)
    // and is the one reported, as is a stop (the thread interrupted). The jobs' logs are added to the
    // build log in the files' order whatever happens.
    private static void compileAll(List<Callable<Void>> tasks, int jobs, List<File> logs, File log)
            throws IOException, InterruptedException {
        ExecutorService pool = Executors.newFixedThreadPool(jobs);
        try {
            List<Future<Void>> running = new ArrayList<>();
            for (Callable<Void> task : tasks) running.add(pool.submit(task));
            for (Future<Void> job : running) {
                try {
                    job.get();
                } catch (ExecutionException e) {
                    Throwable cause = e.getCause();
                    if (cause instanceof IOException) throw (IOException) cause;
                    if (cause instanceof InterruptedException) throw (InterruptedException) cause;
                    if (cause instanceof RuntimeException) throw (RuntimeException) cause;
                    throw new IOException(cause);
                }
            }
        } finally {
            // Interrupted jobs end their compilers (run) before their threads end.
            pool.shutdownNow();
            boolean interrupted = false;
            for (;;) {
                try {
                    if (pool.awaitTermination(1, TimeUnit.MINUTES)) break;
                } catch (InterruptedException e) {
                    interrupted = true;
                }
            }
            if (interrupted) Thread.currentThread().interrupt();
            for (File jobLog : logs) {
                if (!jobLog.isFile()) continue;
                try {
                    Files.write(log.toPath(), Files.readAllBytes(jobLog.toPath()), StandardOpenOption.CREATE, StandardOpenOption.APPEND);
                } catch (IOException e) {
                    Log.w("QilinBuild", "Cannot add a compile's log to the build log", e);
                }
            }
        }
    }

    // Takes a game's disc copy and build off this device, to free its storage: what importDisc and
    // build made (both disc copies, the selection, the library and its receipt, a build's leftovers).
    // Its saves (files/qilin/<game>) stay, and a disc added again finds them.
    static void removeGame(Context context, String game, File original) throws IOException, InterruptedException {
        withBuildLock(root(context), () -> {
            Path work = work(context, game);
            clearTree(imagePath(original, "0:"));
            clearTree(imagePath(original, "1:"));
            Files.deleteIfExists(work.resolve("complete"));
            Files.deleteIfExists(library(context, game).toPath());
            Files.deleteIfExists(work.resolve("image-selection"));
            Files.deleteIfExists(work.resolve("image-selection.pending"));
            clearTree(work.resolve("job"));
            clearTree(work.resolve("objects"));
        });
    }

    // The toolchain on this device, end to end, on a few instructions of a program that isn't the
    // game: the recompilers, the compiler and the linker, as a build runs them. CI runs it in an
    // emulator (a debug APK, LauncherActivity's qilin.selftest extra); no game data is needed.
    static void selfTest(Context context, Consumer<String> progress) throws IOException, InterruptedException {
        Path root = root(context);
        withBuildLock(root, () -> {
            writeText(log(context).toPath(), "Self-test\n");
            unpack(context, root.resolve("kit"));
            try (BuildJob job = new BuildJob(root.resolve("selftest"))) {
                Path program = job.stage.resolve("program.bin");
                // jr ra ; nop
                Files.write(program, new byte[] { 0x08, 0x00, (byte) 0xE0, 0x03, 0x00, 0x00, 0x00, 0x00 });
                // The compiler on its own first, from this app's process (Android's system call
                // filter applies to it, not to a debugging shell's).
                run(context, job.stage, "Self-test compiler version", List.of(tool(context, "qilin_clang").getPath(), "version"));
                // This recompiler lifts only a whole disc: it decodes the program (qilin disasm's raw
                // words), and the code compiled is the kit's link check (link_check.cpp, empty tables),
                // linked with the runtime and its libraries as a build links them.
                run(context, job.stage, "Self-test recompiler", List.of(tool(context, "qilin_lift").getPath(), "disasm",
                    program.toString(), "--base", "100000"));
                Path source = root.resolve("kit/selftest/link_check.cpp");
                if (!presentFile(source)) throw new IOException("The compiler kit has no self-test source.");
                Path generated = Files.createDirectory(job.stage.resolve("generated"));
                // The game key a build's `qilin lift` step writes (DeviceRecipe; link_check.cpp leaves it out on purpose),
                // "tbg1" as every other check's.
                Path key = generated.resolve("game_key.cpp");
                Files.write(key, ("extern const char kTokyobusGameKey[];\n"
                    + "const char kTokyobusGameKey[] = \"tbg1\";\n").getBytes(StandardCharsets.UTF_8));
                Path output = compileAndLink(context, root.resolve("kit"), job.stage, generated, List.of(source, key), null, progress);
                if (Files.size(output) == 0) throw new IOException("The self-test linked an empty library.");
            }
        });
    }

    private static void buildLocked(Context context, String game, Consumer<String> progress)
            throws IOException, InterruptedException {
        Path kit = root(context).resolve("kit");
        Path work = work(context, game);
        Path done = work.resolve("complete");
        String input = inputId(context, game);
        writeText(log(context).toPath(), "Preparing " + DeviceRecipe.title(game) + " on this device\n");
        File disc = DeviceRecipe.input(context, game);
        progress.accept("Checking your game image…");
        checkDisc(context, game, disc);
        progress.accept("Preparing compiler files…");
        unpack(context, kit);
        try (BuildJob job = new BuildJob(work.resolve("job"))) {
            Path stage = job.stage;
            Path generated = Files.createDirectory(stage.resolve("generated"));
            progress.accept("Recompiling your game image…");
            DeviceRecipe.generate(context, game, disc, kit, stage, generated);
            List<Path> sources;
            try (Stream<Path> entries = Files.walk(generated)) {
                sources = entries.filter(file -> file.toString().endsWith(".cpp")).sorted()
                    .collect(Collectors.toList());
            }
            if (sources.size() < 2) throw new IOException("The recompiler did not generate game code.");
            ObjectCache cache = new ObjectCache(work.resolve("objects"));
            Path output = compileAndLink(context, kit, stage, generated, sources, cache, progress);
            if (!input.equals(inputId(context, game))) throw new IOException("The game image changed during compilation.");
            Durable.toStorage(output);
            if (Files.size(output) == 0 || !output.toFile().setReadOnly())
                throw new IOException("Could not make the game runtime read-only.");
            Path receipt = stage.resolve("complete");
            writeText(receipt, Durable.receipt(input, output.toFile()));
            Durable.toStorage(receipt);
            Files.deleteIfExists(done);
            Files.move(output, library(context, game).toPath(), StandardCopyOption.REPLACE_EXISTING,
                StandardCopyOption.ATOMIC_MOVE);
            Files.move(receipt, done, StandardCopyOption.ATOMIC_MOVE);
            Durable.listToStorage(done.getParent());
            cache.trim();
        }
    }
}
