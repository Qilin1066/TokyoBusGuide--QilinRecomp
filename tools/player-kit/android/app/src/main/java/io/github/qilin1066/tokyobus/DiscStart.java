package io.github.qilin1066.tokyobus;

import java.io.IOException;
import java.io.InputStream;
import java.io.PushbackInputStream;
import java.nio.charset.StandardCharsets;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// Which game a PlayStation 2 disc image is, by the program its SYSTEM.CNF starts, near the image's beginning: another
// game's was copied whole and only then refused. An image that doesn't say it there goes on, and is checked after.
final class DiscStart {
    private static final int LOOKED_AT = 2 << 20;
    private static final Pattern BOOT = Pattern.compile("BOOT2\\s*=\\s*cdrom0:\\\\?([A-Z]{4}_\\d{3}\\.\\d{2})", Pattern.CASE_INSENSITIVE);

    private DiscStart() {}

    // The same stream, whole, or the refusal of another game's disc.
    static InputStream checked(InputStream in) throws IOException {
        if (in == null) return null;
        PushbackInputStream whole = new PushbackInputStream(in, LOOKED_AT);
        byte[] first = new byte[LOOKED_AT];
        int have = 0;
        for (int n; have < first.length && (n = whole.read(first, have, first.length - have)) != -1;) have += n;
        whole.unread(first, 0, have);
        String program = program(first, have);
        if (program == null || program.equals("SLPM_650.32") || program.equals("SLPM_659.82")) return whole;
        throw new IOException("This is another game's disc (" + program + "). This app plays Tokyo Bus Guide (SLPM-65032) and "
            + "Tokyo Bus Guide 2 (SLPM-65982): choose the image of one of them.");
    }

    // "SLPM_650.32", or null.
    static String program(byte[] first, int have) {
        Matcher boot = BOOT.matcher(new String(first, 0, have, StandardCharsets.ISO_8859_1));
        return boot.find() ? boot.group(1).toUpperCase(java.util.Locale.ROOT) : null;
    }
}
