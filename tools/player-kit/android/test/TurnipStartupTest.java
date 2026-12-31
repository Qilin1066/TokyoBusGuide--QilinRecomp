package io.github.qilin1066.tokyobus;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;

final class TurnipStartupTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    private static void start(Path folder) throws IOException { Files.createFile(folder.resolve(TurnipStartup.PENDING)); }

    private static void picture(Path folder) throws IOException {
        Files.move(folder.resolve(TurnipStartup.PENDING), folder.resolve(TurnipStartup.READY), StandardCopyOption.REPLACE_EXISTING);
    }

    public static void main(String[] args) throws IOException {
        Path folder = Files.createTempDirectory("turnip-startup");
        try {
            check(TurnipStartup.tryIt(folder), "a new driver is tried");
            check(!TurnipStartup.works(folder), "it isn't known to work yet");
            start(folder);
            check(!TurnipStartup.tryIt(folder), "a driver that never showed a picture isn't tried again");
            picture(folder);
            check(TurnipStartup.tryIt(folder), "one that did is");
            check(TurnipStartup.works(folder), "and it is one to go back to");
            start(folder);
            check(TurnipStartup.works(folder), "also after a start without a picture: another ZIP chosen then keeps it");
            check(TurnipStartup.tryIt(folder), "one start without a picture doesn't cost a working driver");
            start(folder);
            check(!TurnipStartup.works(folder) && !TurnipStartup.tryIt(folder), "two in a row do");
            picture(folder);
            check(TurnipStartup.tryIt(folder), "a picture clears the count");
            start(folder);
            check(TurnipStartup.tryIt(folder), "and the next miss is the first again");
        } finally {
            for (String name : new String[] {TurnipStartup.PENDING, TurnipStartup.READY, TurnipStartup.MISSED})
                Files.deleteIfExists(folder.resolve(name));
            Files.delete(folder);
        }
        System.out.println("TurnipStartupTest: all passed");
    }
}
