package io.github.qilin1066.tokyobus;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

public final class TurnipArchiveTest {
    private static final String LIBRARY = "libvulkan_freedreno.so";

    private static byte[] zip(String name, int architecture, int metadataBytes) throws IOException {
        return zip("", name, architecture, metadataBytes);
    }

    private static byte[] zip(String prefix, String name, int architecture, int metadataBytes, String... extras)
        throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(bytes)) {
            zip.putNextEntry(new ZipEntry(prefix + "meta.json"));
            zip.write(new byte[metadataBytes]);
            zip.closeEntry();
            zip.putNextEntry(new ZipEntry(prefix + name));
            // Just an ELF header, never loaded, sufficient to check the archive's ABI filter.
            byte[] header = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, (byte) architecture, 0};
            zip.write(header);
            zip.closeEntry();
            for (String extra : extras) {
                zip.putNextEntry(new ZipEntry(extra));
                zip.closeEntry();
            }
        }
        return bytes.toByteArray();
    }

    private static void checkPack(Path parent, byte[] pack, boolean accept)
        throws IOException {
        Path target = Files.createTempDirectory(parent, "pack-");
        try {
            try {
                TurnipArchive.unpack(new ByteArrayInputStream(pack), target);
            } catch (IOException e) {
                if (accept) throw e;
                return;
            }
            if (!accept || !Files.isRegularFile(target.resolve(LIBRARY)) ||
                !Files.isRegularFile(target.resolve("meta.json")))
                throw new AssertionError("Unexpected result for the Turnip ZIP");
            try (var children = Files.list(target)) {
                if (children.count() != 2) throw new AssertionError("Unexpected files extracted from the Turnip ZIP");
            }
        } finally {
            try (var children = Files.newDirectoryStream(target)) {
                for (Path child : children) {
                    if (Files.isRegularFile(child)) child.toFile().setWritable(true);
                    Files.delete(child);
                }
            }
            Files.delete(target);
        }
    }

    private static byte[] corruptChecksum(byte[] source) {
        byte[] pack = source.clone();
        for (int i = 0; i + 20 < pack.length; ++i) {
            if (pack[i] != 0x50 || pack[i + 1] != 0x4b || pack[i + 2] != 1 || pack[i + 3] != 2) continue;
            pack[i + 16] ^= 1;  // the central directory's CRC32 for the first entry
            return pack;
        }
        throw new AssertionError("Missing ZIP central directory");
    }

    public static void main(String[] args) throws IOException {
        Path parent = Files.createTempDirectory("tokyobus-turnip-test-");
        try {
            byte[] valid = zip(LIBRARY, 183, 2);
            checkPack(parent, valid, true);
            checkPack(parent, zip("", LIBRARY, 183, 2, "LICENSE", "README.md", "COPYING.txt"), true);
            checkPack(parent, zip("android/", LIBRARY, 183, 2, "manifest.json",
                "android/LICENSE.txt", "android/README"), true);
            checkPack(parent, zip("Turnip-v25.3/", LIBRARY, 183, 2, "Turnip-v25.3/", "README.md",
                "Turnip-v25.3/LICENSE.txt"), true);
            checkPack(parent, zip("android/", LIBRARY, 183, 2, "android/", "README.md"), true);
            checkPack(parent, zip("Turnip/", LIBRARY, 183, 2, "Other/meta.json"), false);
            checkPack(parent, zip("Turnip/", LIBRARY, 183, 2, LIBRARY), false);
            checkPack(parent, zip("Turnip/", "../" + LIBRARY, 183, 2), false);
            checkPack(parent, zip("../", LIBRARY, 183, 2), false);
            checkPack(parent, zip("", LIBRARY, 183, 2, "../README.md"), false);
            checkPack(parent, zip("", LIBRARY, 183, 2, "README.md.so"), false);
            // What a pack may hold besides: never unpacked, no reason to refuse it.
            checkPack(parent, zip("", LIBRARY, 183, 2, "LICENSE/", "LICENSE/mesa.txt", "NOTICE", "changelog.txt",
                "Release notes (R8).md", ".DS_Store", "__MACOSX/._meta.json"), true);
            checkPack(parent, zip("", LIBRARY, 183, 2, "Other/" + LIBRARY), false);
            checkPack(parent, zip("", LIBRARY, 183, 2, "Other/meta.json"), false);
            checkPack(parent, zip("", LIBRARY, 183, 2, "notes/../../a.txt"), false);
            checkPack(parent, zip("", LIBRARY, 183, 2, "..\\a.txt"), false);
            checkPack(parent, zip(LIBRARY, 62, 2), false);
            checkPack(parent, zip("../" + LIBRARY, 183, 2), false);
            checkPack(parent, zip(LIBRARY, 183, 17 * 1024), false);
            checkPack(parent, Arrays.copyOf(valid, valid.length - 10), false);
            checkPack(parent, corruptChecksum(valid), false);
            checkPack(parent, zip("android/", LIBRARY, 183, 2, "manifest.json", "android/",
                "linux/meta.json", "linux/" + LIBRARY, "LICENSES/mesa/MIT"), true);
            checkPack(parent, zip("android/", LIBRARY, 183, 2, "linux/" + LIBRARY), false);
            checkPack(parent, zip("android/", "../" + LIBRARY, 183, 2, "manifest.json"), false);
            checkPack(parent, zip("android/", LIBRARY, 183, 2, "manifest.json", "meta.json"), false);
            checkPack(parent, zip("android/", LIBRARY, 62, 2, "manifest.json", "linux/" + LIBRARY), false);
            // A name that is no text in the encoding the entry says it has.
            byte[] broken = zip("", LIBRARY, 183, 2, "n\u00e9.txt");
            int broke = 0;
            for (int i = 0; i + 1 < broken.length; ++i)
                if (broken[i] == (byte) 0xc3 && broken[i + 1] == (byte) 0xa9) {
                    broken[i] = broken[i + 1] = (byte) 0xff;
                    ++broke;
                }
            if (broke != 2) throw new AssertionError("The entry's name wasn't found twice");
            checkPack(parent, broken, false);
            // Java says so with a ZipException, Android with an IllegalArgumentException, opening the pack or listing it.
            for (boolean opening : new boolean[] {true, false}) {
                Path target = Files.createTempDirectory(parent, "pack-");
                try {
                    TurnipArchive.unpack(new ByteArrayInputStream(valid), target, file -> {
                        if (opening) throw new IllegalArgumentException("MALFORMED");
                        return new java.util.zip.ZipFile(file) {
                            @Override public java.util.Enumeration<? extends ZipEntry> entries() {
                                throw new IllegalArgumentException("MALFORMED");
                            }
                        };
                    });
                    throw new AssertionError("A pack that can't be listed was taken");
                } catch (IOException expected) {
                    // refused as a damaged one
                }
                Files.delete(target);
            }
            // The metadata's depth: a real pack's, brackets in its words, and what only wants to use up the stack.
            if (TurnipArchive.nested("{\"libraryName\": \"" + LIBRARY + "\", \"abis\": [\"arm64\"], \"x\": {}}")
                || TurnipArchive.nested("{\"description\": \"" + "[".repeat(5000) + "\\\"" + "{".repeat(5000) + "\"}")
                || TurnipArchive.nested("[]".repeat(5000)))
                throw new AssertionError("Ordinary metadata taken for nested");
            if (!TurnipArchive.nested("[".repeat(16000)) || !TurnipArchive.nested("{\"a\":".repeat(2500)))
                throw new AssertionError("Deeply nested metadata not told");
            if (Files.exists(parent.resolve(LIBRARY))) throw new AssertionError("Archive escaped its import directory");
            System.out.println("TurnipArchiveTest: all passed");
        } finally {
            Files.delete(parent);
        }
    }
}
