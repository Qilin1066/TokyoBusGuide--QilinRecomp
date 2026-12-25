package io.github.qilin1066.tokyobus;

import java.io.File;
import java.io.IOException;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.List;
import java.util.stream.Collectors;
import java.util.stream.Stream;

// What a build and a copy leave behind, kept whole and told of when the app or the phone itself ends in the middle.
// Plain Java, tried by check-java.sh.
final class Durable {
    private Durable() {}

    // Written files are in the system's memory for some seconds: a phone that went off then had their names and not all
    // of their contents. This returns once the contents are on the storage.
    static void toStorage(Path file) throws IOException {
        try (FileChannel written = FileChannel.open(file, StandardOpenOption.WRITE)) {
            written.force(true);
        }
    }
    static void allToStorage(Path root) throws IOException {
        List<Path> files;
        try (Stream<Path> all = Files.walk(root)) {
            files = all.filter(Files::isRegularFile).collect(Collectors.toList());
        }
        for (Path file : files) toStorage(file);
    }
    // A folder's own list (what was moved into it), where the system lets a folder be opened.
    static void listToStorage(Path folder) {
        try (FileChannel list = FileChannel.open(folder, StandardOpenOption.READ)) {
            list.force(true);
        } catch (IOException e) {
            // (the files themselves are there already)
        }
    }

    // What `complete` says: what the library was made from, and its size (one cut short is no game to play).
    static String receipt(String input, File library) { return input + ":" + library.length(); }

    // The note that a copy or a build is under way, there for as long as it is.
    static void begin(File note, String kind) {
        try {
            Files.write(note.toPath(), kind.getBytes(StandardCharsets.UTF_8));
            toStorage(note.toPath());
        } catch (IOException e) {
            // (the work goes on: only a cut-off one isn't told)
        }
    }
    static void end(File note) {
        try {
            Files.deleteIfExists(note.toPath());
        } catch (IOException e) {
            // (told as cut off at the next start)
        }
    }
    // The title and text for work that was cut off with the app, once; null when there was none.
    static String[] cutOff(File note) {
        if (!note.isFile()) return null;
        String kind = "";
        try {
            kind = new String(Files.readAllBytes(note.toPath()), StandardCharsets.UTF_8);
        } catch (IOException e) {
            // (told as a copy)
        }
        if (!note.delete()) return null;
        return kind.equals("device-build")
            ? new String[] { "The build was cut off", "The app ended before the build was done: it was closed, or the device "
                + "restarted or ran short of memory. Build again: the files compiled so far are kept." }
            : new String[] { "The copy was cut off", "The app ended before your game was copied: it was closed, or the device "
                + "restarted or ran short of memory. Choose the game again to copy it." };
    }
}
