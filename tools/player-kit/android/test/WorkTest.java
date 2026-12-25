package io.github.qilin1066.tokyobus;

import java.io.IOException;

// The launcher's plain-Java decisions (Work), on a desktop JVM: run.cmake compiles and runs it.
public final class WorkTest {
    private static int failures;

    private static void check(boolean ok, String what) {
        if (!ok) {
            ++failures;
            System.err.println("FAILED: " + what);
        }
    }

    public static void main(String[] args) {
        final long gb = 1024 * Work.MB;
        // Compile jobs: by cores, by the memory free (768 MB kept, 600 MB each), by the files; at least one.
        check(Work.compileJobs(8, 8 * gb, 29) == 8, "8 cores and 8 GB free: 8 at once");
        check(Work.compileJobs(8, 2 * gb, 29) == 2, "2 GB free: 2 at once");
        check(Work.compileJobs(8, 500 * Work.MB, 29) == 1, "less free than kept back: one");
        check(Work.compileJobs(8, 0, 29) == 1, "memory unknown (0): one");
        check(Work.compileJobs(8, 64 * gb, 3) == 3, "never more than the files");
        check(Work.compileJobs(0, 64 * gb, 3) == 1, "no core count: one");
        check(Work.compileJobs(4, 64 * gb, 0) == 1, "no files: one");
        // A compiler ended by a signal is run again on its own; one that failed by itself isn't.
        check(Work.killed(137) && Work.killed(143), "ended by SIGKILL or SIGTERM");
        check(!Work.killed(0) && !Work.killed(1) && !Work.killed(128) && !Work.killed(255), "ended by itself");
        // Messages: a full device said as such, anywhere in the causes; never empty.
        check(Work.describe(new IOException("write failed", new IOException("ENOSPC (No space left on device)")))
            .startsWith("This device's storage is full"), "ENOSPC in a cause");
        check(Work.describe(new IOException("No space left on device")).startsWith("This device's storage is full"), "No space left");
        check(Work.describe(new IOException("Bad disc")).equals("Bad disc"), "a message as it is");
        check(Work.describe(new IllegalStateException()).equals("IllegalStateException"), "no message: the error's name");
        check(Work.describe(new IOException("")).equals("IOException"), "an empty message: the error's name");
        // Progress lines.
        check(Work.copyProgress(5 * Work.MB, 100 * Work.MB).endsWith("5 of 100 MB"), "copy with a size");
        check(Work.copyProgress(5 * Work.MB, -1).endsWith("5 MB copied"), "copy without a size");
        check(Work.compileProgress(3, 29, 4).equals("Compiling: 3 of 29 files done (4 at once)…"), "compile progress, parallel");
        check(Work.compileProgress(3, 29, 1).equals("Compiling: 3 of 29 files done…"), "compile progress, one at a time");
        if (failures > 0) {
            System.err.println(failures + " check(s) failed");
            System.exit(1);
        }
        System.out.println("WorkTest: all checks passed");
    }
}
