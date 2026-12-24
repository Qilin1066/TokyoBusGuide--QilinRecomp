package io.github.qilin1066.tokyobus;

import java.io.BufferedInputStream;
import java.io.EOFException;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.UncheckedIOException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Collections;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;
import java.util.stream.Collectors;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipException;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

// The games' memory cards to and from a zip the player keeps: the games' data folders are inside the app, where no file
// manager reaches them, so a new phone or an uninstall lost the saves. The zip holds each game's card folder as the
// desktops' data folder does (tokyobus1/memcards/card0/...), so saves can be moved between a PC and a phone. A card
// with no game's folder above it is told apart by the disc number in its save folders' names. No Android classes:
// a desktop JDK runs its test (ctest android_logic_test).
final class SaveBackup {
    private static final String CARD = "memcards/card0";
    // Beside memcards, on the same storage: the card before the last restore, and one being unpacked.
    private static final String KEPT = "card0.before-restore", STAGED = "card0.restoring";
    private static final long LIMIT = 64L << 20;  // far above a card's 8 MB: a wrong or broken zip can't fill the device

    private SaveBackup() {}

    static File data(File files, String game) { return new File(files, "qilin/" + game); }
    private static File card(File data) { return new File(data, CARD); }

    // Whether a game has saved: a file in one of the card's folders.
    static boolean exists(File data) {
        Path card = card(data).toPath();
        if (!Files.isDirectory(card)) return false;
        try (Stream<Path> entries = Files.walk(card)) {
            return entries.anyMatch(file -> Files.isRegularFile(file) && card.relativize(file).getNameCount() > 1);
        } catch (IOException | UncheckedIOException e) {
            return true;  // (the backup itself says what can't be read)
        }
    }

    static List<String> saved(File files, List<String> games) {
        return games.stream().filter(game -> exists(data(files, game))).collect(Collectors.toList());
    }

    static void write(File files, List<String> games, OutputStream out) throws IOException {
        try (ZipOutputStream zip = new ZipOutputStream(out)) {
            for (String game : saved(files, games)) {
                Path root = card(data(files, game)).toPath();
                List<Path> all;
                try (Stream<Path> entries = Files.walk(root)) {
                    all = entries.sorted().collect(Collectors.toList());
                } catch (UncheckedIOException e) {
                    throw e.getCause();
                }
                for (Path file : all) {
                    if (file.equals(root)) continue;
                    boolean folder = Files.isDirectory(file);
                    String name = game + "/" + CARD + "/" + root.relativize(file).toString().replace('\\', '/');
                    zip.putNextEntry(new ZipEntry(folder ? name + "/" : name));
                    if (!folder) Files.copy(file, zip);
                    zip.closeEntry();
                }
            }
        }
    }

    // An entry's path within the card, wherever card0 is in the zip ("" for none): a PC's whole data folder zipped has
    // the card's older copies too (save-backups/card0/<time>), which aren't the saves.
    static String underCard(String name) {
        String path = "/" + name.replace('\\', '/');
        int at = path.indexOf("/card0/");
        if (at < 0 || path.substring(0, at + 1).contains("/save-backups/")) return "";
        return path.substring(at + "/card0/".length());
    }

    // Whose card an entry is on: the game's data folder above it, else the disc number its save folder names; "" unknown.
    static String owner(String name, List<String> games) {
        String path = name.replace('\\', '/'), under = underCard(name);
        for (String part : path.substring(0, path.length() - under.length()).split("/"))
            for (String game : games) if (part.equalsIgnoreCase(game)) return game;
        String folder = under.split("/")[0];
        if (folder.contains("65032")) return games.get(0);
        if (folder.contains("65982")) return games.get(1);
        return "";
    }

    private interface EntryUse {
        void use(String owner, String name, InputStream contents) throws IOException;
    }

    private static void files(InputStream in, List<String> games, EntryUse use) throws IOException {
        try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(in))) {
            for (ZipEntry entry = zip.getNextEntry(); entry != null; entry = zip.getNextEntry()) {
                String name = underCard(entry.getName());
                if (!name.isEmpty() && !entry.isDirectory() && !name.endsWith("/")) use.use(owner(entry.getName(), games), name, zip);
            }
        } catch (ZipException | EOFException | IllegalArgumentException e) {  // (the last: a name in no encoding it knows)
            throw new IOException("This zip is damaged, or wasn't copied whole. Copy it to this device again, then choose it. ("
                + e.getMessage() + ")", e);
        }
    }

    // The games a zip has saves of, before anything is restored.
    static List<String> contents(InputStream in, List<String> games) throws IOException {
        Set<String> found = new LinkedHashSet<>();
        files(in, games, (owner, name, contents) -> { if (!owner.isEmpty() && name.contains("/")) found.add(owner); });
        if (found.isEmpty())
            throw new IOException("There are no saves of these games in this file. Choose a zip made with \"Back up saves\", or one of a "
                + "PC's memcards/card0 folder.");
        return games.stream().filter(found::contains).collect(Collectors.toList());
    }

    // The cards of the games in `wanted`, all unpacked before any present card is touched; those are kept as
    // card0.before-restore.
    static void restore(File files, List<String> games, InputStream in, List<String> wanted) throws IOException {
        for (String game : wanted) {
            recover(data(files, game));
            Files.createDirectories(new File(data(files, game), STAGED).toPath());
        }
        try {
            Set<String> unpacked = new LinkedHashSet<>();
            long[] total = { 0 };
            byte[] buffer = new byte[1 << 16];
            files(in, games, (owner, name, contents) -> {
                if (!wanted.contains(owner)) return;
                Path staged = data(files, owner).toPath().resolve(STAGED);
                Path output = staged.resolve(name).normalize();
                if (!output.startsWith(staged) || output.equals(staged)) throw new IOException("The zip holds an invalid path.");
                Files.createDirectories(output.getParent());
                try (OutputStream file = Files.newOutputStream(output)) {
                    for (int size; (size = contents.read(buffer)) != -1;) {
                        total[0] += size;
                        if (total[0] > LIMIT) throw new IOException("The zip is too large to be these games' saves.");
                        file.write(buffer, 0, size);
                    }
                }
                unpacked.add(owner);
            });
            if (!unpacked.containsAll(wanted)) throw new IOException("The file changed while it was read. Choose it again.");
            for (String game : wanted) {
                File data = data(files, game);
                Path card = card(data).toPath(), kept = new File(data, KEPT).toPath();
                remove(kept);
                Files.createDirectories(card.getParent());
                if (Files.exists(card)) Files.move(card, kept, StandardCopyOption.ATOMIC_MOVE);
                Files.move(new File(data, STAGED).toPath(), card, StandardCopyOption.ATOMIC_MOVE);
            }
        } finally {
            for (String game : wanted) recover(data(files, game));
        }
    }

    // A restore that stopped (the app was ended): its unpacked files go, and a card set aside with nothing in its
    // place yet is put back. Asked before a game starts too.
    static void recover(File data) throws IOException {
        Path card = card(data).toPath(), kept = new File(data, KEPT).toPath(), staged = new File(data, STAGED).toPath();
        if (Files.exists(kept) && Files.exists(staged) && !Files.exists(card)) Files.move(kept, card, StandardCopyOption.ATOMIC_MOVE);
        remove(staged);
    }

    private static void remove(Path tree) throws IOException {
        if (!Files.exists(tree, LinkOption.NOFOLLOW_LINKS)) return;
        List<Path> all;
        try (Stream<Path> entries = Files.walk(tree)) {
            all = entries.collect(Collectors.toList());
        } catch (UncheckedIOException e) {
            throw e.getCause();
        }
        Collections.reverse(all);
        for (Path path : all) Files.delete(path);
    }
}
