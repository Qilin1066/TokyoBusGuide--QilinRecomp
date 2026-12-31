package io.github.qilin1066.tokyobus;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;

// How the last starts with an imported driver went, kept as files beside it.
final class TurnipStartup {
    static final String PENDING = "startup.pending";  // made before a start, renamed to READY at its first picture
    static final String READY = "startup.ready";
    static final String MISSED = "startup.missed";    // the start before this one had no picture either

    private TurnipStartup() {}

    // Whether the driver in this folder has shown a picture and not failed twice in a row since (tryIt): one to keep
    // and to go back to, also when its last start was swiped away.
    static boolean works(Path folder) {
        return Files.isRegularFile(folder.resolve(READY)) && !(Files.exists(folder.resolve(PENDING)) && Files.exists(folder.resolve(MISSED)));
    }

    // Whether the game may start with the driver in this folder. A driver that has shown a picture before gets one
    // more try: a start that is swiped away while it loads, or ended for want of memory, isn't the driver's fault.
    static boolean tryIt(Path folder) throws IOException {
        Path pending = folder.resolve(PENDING), missed = folder.resolve(MISSED);
        if (!Files.exists(pending)) {
            Files.deleteIfExists(missed);
            return true;
        }
        if (!Files.isRegularFile(folder.resolve(READY)) || Files.exists(missed)) return false;
        Files.move(pending, missed);
        return true;
    }
}
