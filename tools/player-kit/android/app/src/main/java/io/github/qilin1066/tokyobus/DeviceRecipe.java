package io.github.qilin1066.tokyobus;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.List;
import org.json.JSONException;
import org.json.JSONObject;

final class DeviceRecipe {
    private DeviceRecipe() {}

    // The games this one app builds, in the desktop launcher's order (games.sh's GAMES): each name is
    // the game's data folder (files/qilin/<name>, its saves: main.cpp's set_app_name).
    static final List<String> GAMES = List.of("tokyobus1", "tokyobus2");

    private static boolean first(String game) { return game.equals("tokyobus1"); }

    static String title(String game) { return first(game) ? "Tokyo Bus Guide" : "Tokyo Bus Guide 2"; }

    // identify's name for the game's build (games.sh's G_BUILD).
    private static String build(String game) { return first(game) ? "Tokyo Bus Guide (Japan)" : "Tokyo Bus Guide 2 (Japan)"; }

    static File input(Context context, String game) { return LauncherActivity.discFile(context, game); }
    static File identityFile(Context context, String game) { return input(context, game); }
    static List<String> compilerFlags() { return List.of(); }

    private static final class Answer {
        final int code;
        final String message;
        Answer(int code, String message) { this.code = code; this.message = message; }
    }

    // qilin identify answers in JSON whatever happens (exit 0, 3 or 2), with a message for the player
    // (what the disc is and what's needed); that message is the error shown. build: a game's build,
    // or null for any this recompiler knows.
    private static Answer identify(Context context, Path work, File disc, String build) throws IOException, InterruptedException {
        List<String> args = new ArrayList<>(List.of(DeviceBuild.tool(context, "qilin_lift").getPath(),
            "identify", disc.getPath(), "--json"));
        if (build != null) args.addAll(List.of("--build", build));
        ProcessBuilder process = new ProcessBuilder(args);
        process.directory(work.toFile());
        process.environment().put("TMPDIR", work.toString());
        process.redirectError(ProcessBuilder.Redirect.appendTo(DeviceBuild.log(context)));
        Process child;
        try {
            child = process.start();
        } catch (IOException e) {
            throw new IOException("Disc check could not start: " + e.getMessage(), e);
        }
        String answer;
        int code;
        try (InputStream out = child.getInputStream()) {
            answer = new String(out.readAllBytes(), StandardCharsets.UTF_8);
            code = child.waitFor();
        } catch (InterruptedException e) {
            child.destroyForcibly();
            child.waitFor();
            throw e;
        }
        Files.write(DeviceBuild.log(context).toPath(), ("\nDisc check" + (build != null ? " (" + build + ")" : "") + "\n"
            + answer + "\n").getBytes(StandardCharsets.UTF_8), StandardOpenOption.CREATE, StandardOpenOption.APPEND);
        String message = "";
        try {
            message = new JSONObject(answer).optString("message", "");
        } catch (JSONException e) {
            // not JSON: the generic message below
        }
        return new Answer(code, message.isEmpty() ? "Disc check failed (" + code + "). See the build log." : message);
    }

    static void checkDisc(Context context, String game, Path work, File disc) throws IOException, InterruptedException {
        Answer answer = identify(context, work, disc, build(game));
        if (answer.code != 0) throw new IOException(answer.message);
    }

    // Which game the disc is, as the desktop launcher tells (launcher/input.cpp, identify_input): each
    // game's check in turn, the first that takes it. None: identify's own answer for any build.
    static String gameOf(Context context, Path work, File disc) throws IOException, InterruptedException {
        for (String game : GAMES)
            if (identify(context, work, disc, build(game)).code == 0) return game;
        Answer any = identify(context, work, disc, null);
        throw new IOException(any.code != 0 ? any.message
            : "This disc is neither Tokyo Bus Guide nor Tokyo Bus Guide 2. See the build log.");
    }

    static void generate(Context context, String game, File disc, Path kit, Path stage, Path output)
            throws IOException, InterruptedException {
        String qilin = DeviceBuild.tool(context, "qilin_lift").getPath();
        DeviceBuild.runAgain(context, stage, "Game recompiler", List.of(qilin,
            "lift", disc.getPath(), "--out", output.toString()), output);
        // The VU microprograms (kVuPrograms), as the desktop launcher's second step (games.sh).
        DeviceBuild.runAgain(context, stage, "VU recompiler", List.of(qilin,
            "vu", disc.getPath(), "--out", output.toString()), null);
        // The game the translation is of (main.cpp's kTokyobusGameKey), as 40-game.cmake writes it
        // for a desktop build.
        String key = first(game) ? "tbg1" : "tbg2";
        Files.write(output.resolve("game_key.cpp"), ("extern const char kTokyobusGameKey[];\n"
            + "const char kTokyobusGameKey[] = \"" + key + "\";\n").getBytes(StandardCharsets.UTF_8));
    }
}
