package io.github.qilin1066.tokyobus;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.file.Path;
import java.util.List;

final class DeviceRecipe {
    private DeviceRecipe() {}

    private static boolean commander(Context context) {
        return context.getString(R.string.qilin_game).equals("tokyobus1");
    }

    static File input(Context context) { return LauncherActivity.discFile(context); }
    static File identityFile(Context context) { return input(context); }
    static List<String> compilerFlags() { return List.of(); }

    static void checkDisc(Context context, Path work, File disc) throws IOException, InterruptedException {
        DeviceBuild.run(context, work, "Disc check", List.of(DeviceBuild.tool(context, "qilin_lift").getPath(),
            "identify", disc.getPath(), "--json", "--build", commander(context) ? "Tokyo Bus Guide (Japan)" : "Tokyo Bus Guide 2 (Japan)"));
    }

    static void generate(Context context, File disc, Path kit, Path stage, Path output)
            throws IOException, InterruptedException {
        String qilin = DeviceBuild.tool(context, "qilin_lift").getPath();
        DeviceBuild.run(context, stage, "Game recompiler", List.of(qilin,
            "lift", disc.getPath(), "--out", output.toString()));
    }
}
