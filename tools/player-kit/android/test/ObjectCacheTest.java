package io.github.qilin1066.tokyobus;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

// The compiled files kept between builds (ObjectCache), on a desktop JVM: run.cmake compiles and runs it with an
// empty folder of its own.
public final class ObjectCacheTest {
    private static int failures;

    private static void check(boolean ok, String what) {
        if (!ok) {
            ++failures;
            System.err.println("FAILED: " + what);
        }
    }

    private static Path file(Path folder, String name, String text) throws Exception {
        Files.createDirectories(folder);
        return Files.write(folder.resolve(name), text.getBytes(StandardCharsets.UTF_8));
    }

    private static String text(Path file) throws Exception {
        return new String(Files.readAllBytes(file), StandardCharsets.UTF_8);
    }

    public static void main(String[] args) throws Exception {
        Path root = Path.of(args[0]), folder = root.resolve("objects"), stage = root.resolve("stage");
        // Two lists of texts never read the same.
        check(!ObjectCache.key(List.of("ab", "c")).equals(ObjectCache.key(List.of("a", "bc"))), "the parts' lengths count");
        String one = ObjectCache.key(List.of("one")), two = ObjectCache.key(List.of("two"));

        ObjectCache first = new ObjectCache(folder);
        check(first.find(one) == null, "nothing kept yet");
        Path kept = first.keep(one, file(stage, "chunk-0.o", "code one"));
        check(kept.startsWith(folder) && text(kept).equals("code one"), "kept in its folder");
        first.keep(two, file(stage, "chunk-1.o", "code two"));

        // Another build: found whole, and not where it was cut short.
        ObjectCache second = new ObjectCache(folder);
        check(kept.equals(second.find(one)), "found again");
        file(folder, two + ".o", "code");
        check(second.find(two) == null, "a file cut short is compiled again");
        Files.delete(folder.resolve(one + ".sum"));
        check(second.find(one) == null, "a file without its digest is compiled again");
        second.keep(one, file(stage, "chunk-0.o", "code one"));

        // What a whole build didn't use goes.
        ObjectCache third = new ObjectCache(folder);
        check(third.find(one) != null, "still there");
        third.trim();
        check(Files.exists(folder.resolve(one + ".o")) && Files.exists(folder.resolve(one + ".sum")), "the used one stays");
        check(Files.notExists(folder.resolve(two + ".o")) && Files.notExists(folder.resolve(two + ".sum")), "the unused one goes");
        new ObjectCache(root.resolve("none")).trim();  // (no folder: nothing to do, no error)

        // A folder that can't be made: the build has its file all the same.
        Path object = file(stage, "chunk-2.o", "code three");
        check(object.equals(new ObjectCache(file(root, "a file", "")).keep(one, object)) && text(object).equals("code three"), "not kept: where it was");
        if (failures > 0) {
            System.err.println(failures + " check(s) failed");
            System.exit(1);
        }
        System.out.println("ObjectCacheTest: ok");
    }
}
