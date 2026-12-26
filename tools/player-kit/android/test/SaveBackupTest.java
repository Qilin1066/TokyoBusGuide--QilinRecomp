package io.github.qilin1066.tokyobus;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

// The Android app's save backup on a desktop JVM (run.cmake): SaveBackupTest <empty folder>.
public final class SaveBackupTest {
    private static final List<String> GAMES = Arrays.asList("tokyobus1", "tokyobus2");  // (DeviceRecipe.GAMES)

    private static void same(String what, Object got, Object want) {
        if (!got.equals(want)) throw new AssertionError(what + ": got [" + got + "], want [" + want + "]");
    }

    private static byte[] zip(String... names) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(bytes)) {
            for (String name : names) {
                zip.putNextEntry(new ZipEntry(name));
                zip.write(name.getBytes(StandardCharsets.UTF_8));
                zip.closeEntry();
            }
        }
        return bytes.toByteArray();
    }

    private static InputStream in(byte[] bytes) { return new ByteArrayInputStream(bytes); }

    // (Java 8's library: a desktop JDK that old may run this.)
    private static void write(Path file, String text) throws IOException { Files.write(file, text.getBytes(StandardCharsets.UTF_8)); }
    private static String read(Path file) throws IOException { return new String(Files.readAllBytes(file), StandardCharsets.UTF_8); }

    private interface Task { void run() throws IOException; }
    private static String refused(Task task) {
        try {
            task.run();
        } catch (IOException e) {
            return e.getMessage();
        }
        return "";
    }

    public static void main(String[] args) throws IOException {
        same("a backup's entry", SaveBackup.underCard("tokyobus1/memcards/card0/A/a"), "A/a");
        same("a PC's folder", SaveBackup.underCard("memcards\\card0\\A\\a"), "A/a");
        same("an older copy", SaveBackup.underCard("tokyobus1/save-backups/card0/20260101/A/a"), "");
        same("another file", SaveBackup.underCard("notes.txt"), "");
        same("by folder", SaveBackup.owner("qilin/tokyobus2/memcards/card0/A/a", GAMES), "tokyobus2");
        same("by disc number", SaveBackup.owner("card0/BISLPM-65982X/a", GAMES), "tokyobus2");
        same("not said", SaveBackup.owner("card0/A/a", GAMES), "");

        File files = new File(args[0]);
        Path one = files.toPath().resolve("qilin/tokyobus1/memcards/card0/BISLPM-65032/save");
        Path two = files.toPath().resolve("qilin/tokyobus2/memcards/card0/BISLPM-65982/save");
        Files.createDirectories(one.getParent());
        same("no save yet", SaveBackup.saved(files, GAMES), Arrays.asList());
        Files.createDirectories(two.getParent());
        write(one, "one"); write(two, "two");
        same("both saved", SaveBackup.saved(files, GAMES), GAMES);
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        SaveBackup.write(files, GAMES, out);
        byte[] backup = out.toByteArray();
        same("its games", SaveBackup.contents(in(backup), GAMES), GAMES);
        write(one, "one since"); write(two, "two since");
        SaveBackup.restore(files, GAMES, in(backup), Arrays.asList("tokyobus2"));
        same("the one asked for", read(two), "two");
        same("the other left alone", read(one), "one since");
        Path kept = files.toPath().resolve("qilin/tokyobus2/card0.before-restore/BISLPM-65982/save");
        same("the card before kept", read(kept), "two since");
        SaveBackup.restore(files, GAMES, in(backup), GAMES);
        same("both", read(one) + read(two), "onetwo");

        // Refused, the saves as they were.
        same("not a zip", refused(() -> SaveBackup.contents(in("no zip".getBytes(StandardCharsets.UTF_8)), GAMES)).startsWith("There are no saves"), true);
        same("cut short", refused(() -> SaveBackup.restore(files, GAMES, in(Arrays.copyOf(backup, backup.length / 3)), GAMES)).isEmpty(), false);
        same("cut off after a file", refused(() -> SaveBackup.restore(files, GAMES, in(Arrays.copyOf(backup, new String(backup, StandardCharsets.ISO_8859_1).indexOf("PK\1\2"))), GAMES))
            .startsWith("This zip is damaged"), true);
        same("a path outside", refused(() -> SaveBackup.restore(files, GAMES, in(zip("tokyobus1/memcards/card0/../../../../x")), Arrays.asList("tokyobus1"))),
            "The zip holds an invalid path.");
        same("untouched", read(one) + read(two), "onetwo");

        // The app ended with a card set aside and the new one not in place yet.
        File data = SaveBackup.data(files, "tokyobus2");
        SaveBackup.restore(files, GAMES, in(backup), Arrays.asList("tokyobus2"));
        Files.delete(two); Files.delete(two.getParent()); Files.delete(two.getParent().getParent());
        Files.createDirectory(data.toPath().resolve("card0.restoring"));
        SaveBackup.recover(data);
        same("put back", read(two), "two");
        same("nothing left over", new File(data, "card0.restoring").exists(), false);
        System.out.println("SaveBackup: ok");
    }
}
