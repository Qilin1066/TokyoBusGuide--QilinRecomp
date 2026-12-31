package io.github.qilin1066.tokyobus;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.channels.Channels;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.Enumeration;
import java.util.HashSet;
import java.util.Set;
import java.util.zip.CRC32;
import java.util.zip.CheckedInputStream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipException;

// AdrenoTools packs can stand alone or be the android/ part of a driver bundle.
final class TurnipArchive {
    private static final long MAX_BYTES = 128L * 1024 * 1024;
    private static final long MAX_METADATA = 16 * 1024;
    private static final String INVALID = "Choose a Turnip ZIP containing one meta.json and its ARM64 libraries.";
    private static final String TOO_LARGE = "The Turnip ZIP is too large.";
    private static final String DAMAGED = "The Turnip ZIP is damaged or incomplete.";

    private TurnipArchive() {}

    static boolean libraryName(String name) {
        return name != null && name.matches("[A-Za-z0-9_][A-Za-z0-9_.+-]{0,119}\\.so");
    }

    // A pack's meta.json is a flat list of words. Thousands of brackets, one in another, use up the stack of
    // Android's reader and closed the app.
    static boolean nested(String json) {
        int depth = 0;
        boolean quoted = false;
        for (int i = 0; i < json.length(); ++i) {
            char c = json.charAt(i);
            if (quoted) {
                if (c == '\\') ++i;
                else if (c == '"') quoted = false;
            } else if (c == '"') quoted = true;
            else if ((c == '{' || c == '[') && ++depth > 32) return true;
            else if (c == '}' || c == ']') --depth;
        }
        return false;
    }

    // What opens the pack (the test's stands for Android's).
    interface Open {
        ZipFile zip(java.io.File pack) throws IOException;
    }

    static void unpack(InputStream source, Path directory) throws IOException {
        unpack(source, directory, ZipFile::new);
    }

    static void unpack(InputStream source, Path directory, Open open) throws IOException {
        // ZipFile requires a central directory. Streaming just the local entries can mistake
        // a partial download for a complete archive.
        Path pack = Files.createTempFile(directory, "archive-", ".zip");
        byte[] buffer = new byte[65536];
        try {
            try (OutputStream copy = Files.newOutputStream(pack)) {
                copy(source, copy, buffer, MAX_BYTES);
            }
            try (ZipFile zip = open.zip(pack.toFile())) {
                unpack(zip, directory, buffer);
            } catch (ZipException | IllegalArgumentException e) {  // (a name in no encoding: Android's own word for it)
                throw new IOException(DAMAGED, e);
            }
        } finally {
            Files.deleteIfExists(pack);
        }
    }

    private static long copy(InputStream source, OutputStream target, byte[] buffer, long limit) throws IOException {
        long bytes = 0;
        for (int count; (count = source.read(buffer)) != -1;) {
            if (Thread.currentThread().isInterrupted()) throw new java.io.InterruptedIOException();
            bytes += count;
            if (bytes > limit) throw new IOException(TOO_LARGE);
            target.write(buffer, 0, count);
        }
        return bytes;
    }

    private static void unpack(ZipFile zip, Path directory, byte[] buffer) throws IOException {
        if (zip.size() > 256) throw new IOException(INVALID);
        boolean bundle = zip.getEntry("manifest.json") != null && zip.getEntry("android/meta.json") != null;
        String prefix = bundle ? "android/" : "";
        if (!bundle && zip.getEntry("meta.json") == null) {
            // Repacked drivers sometimes wrap the payload in one folder. Match exactly
            // one component and still treat every extracted name as a flat filename.
            String metadataSuffix = "/meta.json";
            for (Enumeration<? extends ZipEntry> entries = zip.entries(); entries.hasMoreElements();) {
                String path = entries.nextElement().getName();
                if (!path.endsWith(metadataSuffix)) continue;
                String folder = path.substring(0, path.length() - metadataSuffix.length());
                if (!folder.matches("[A-Za-z0-9_][A-Za-z0-9_.+\\x20-]{0,119}")) continue;
                if (!prefix.isEmpty()) throw new IOException(INVALID);
                prefix = folder + "/";
            }
            if (prefix.isEmpty()) throw new IOException(INVALID);
        }
        Set<String> seen = new HashSet<>();
        boolean library = false;
        long total = 0;
        for (Enumeration<? extends ZipEntry> entries = zip.entries(); entries.hasMoreElements();) {
            ZipEntry entry = entries.nextElement();
            String name = entry.getName();
            if (!prefix.isEmpty()) {
                // Only the Android payload is eligible. Refuse an ambiguous second pack at the root.
                if (name.equals("meta.json") || libraryName(name)) throw new IOException(INVALID);
                if (name.equals(prefix) && entry.isDirectory()) continue;
                if (name.startsWith(prefix)) name = name.substring(prefix.length());
                else if (bundle) continue;
            }
            // Whatever else a pack holds (its licence, notes, a Mac's "__MACOSX" folder) is never unpacked.
            // A path that climbs out, and a library or a meta.json in another folder, are still refused below.
            boolean climbs = ("/" + name + "/").contains("/../") || name.startsWith("/") || name.indexOf('\\') >= 0;
            if (!climbs && !name.toLowerCase(java.util.Locale.ROOT).endsWith(".so") && !name.equals("meta.json")
                && !name.endsWith("/meta.json")) continue;
            boolean metadata = name.equals("meta.json");
            boolean nativeLibrary = libraryName(name);
            if (entry.isDirectory() || !(metadata || nativeLibrary) || !seen.add(name) || seen.size() > 32)
                throw new IOException(INVALID);
            long limit = Math.min(MAX_BYTES - total, metadata ? MAX_METADATA : MAX_BYTES);
            if (entry.getSize() < 0 || entry.getSize() > limit) throw new IOException(TOO_LARGE);
            Path target = directory.resolve(name);
            try (CheckedInputStream input = new CheckedInputStream(zip.getInputStream(entry), new CRC32());
                 FileChannel file = FileChannel.open(target, StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE)) {
                OutputStream out = Channels.newOutputStream(file);
                long bytes = 0;
                if (nativeLibrary) {
                    byte[] header = input.readNBytes(20);
                    if (header.length < 20 || header[0] != 0x7f || header[1] != 'E' || header[2] != 'L'
                        || header[3] != 'F' || header[4] != 2 || header[5] != 1 || header[16] != 3
                        || header[17] != 0 || (header[18] & 255) != 183 || header[19] != 0)
                        throw new IOException(INVALID);
                    if (!target.toFile().setReadOnly()) throw new IOException("Could not make the driver file read-only.");
                    out.write(header);
                    bytes = header.length;
                }
                bytes += copy(input, out, buffer, limit - bytes);
                if (bytes != entry.getSize() || input.getChecksum().getValue() != entry.getCrc())
                    throw new IOException(DAMAGED);
                file.force(true);
                total += bytes;
            }
            library |= nativeLibrary;
        }
        if (!library || !seen.contains("meta.json")) throw new IOException(INVALID);
    }
}
