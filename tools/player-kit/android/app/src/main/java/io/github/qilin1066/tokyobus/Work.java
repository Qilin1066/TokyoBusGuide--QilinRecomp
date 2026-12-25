package io.github.qilin1066.tokyobus;

// The launcher's plain-Java decisions, kept free of Android's classes so that a desktop JDK runs
// their test (tools/player-kit/android/test/WorkTest.java, ctest android_logic_test).
final class Work {
    private Work() {}

    static final long MB = 1024 * 1024;
    // What one compile of the generated code needs at its peak: games.sh's COMPILE_MEMORY_MB, about
    // twice the most measured (clang -O2 on tbg1's largest VU program, 287 MB).
    static final long COMPILE_MEMORY = 600 * MB;
    // Memory left to the system and the app's other work while the compilers run.
    static final long MEMORY_KEPT = 768 * MB;

    // How many of the generated files to compile at once: one per core, as many as the memory free
    // now holds (MEMORY_KEPT kept back), never more than there are files, and at least one.
    static int compileJobs(int cores, long availableMemory, int files) {
        long byMemory = availableMemory > MEMORY_KEPT ? (availableMemory - MEMORY_KEPT) / COMPILE_MEMORY : 0;
        long jobs = Math.min(Math.max(cores, 1), Math.min(byMemory, Math.max(files, 1)));
        return (int) Math.max(1, jobs);
    }

    // Whether a program's exit code says a signal ended it (128 + its number, as Process reports it): with several
    // compilers running, most likely Android, short of memory. Its file is compiled again on its own.
    static boolean killed(int code) { return code > 128 && code < 160; }

    // What went wrong, for the player: never an empty dialog, and a full device said as such.
    static String describe(Throwable e) {
        for (Throwable cause = e; cause != null; cause = cause.getCause()) {
            String text = cause.getMessage();
            if (text != null && (text.contains("ENOSPC") || text.contains("No space left")))
                return "This device's storage is full. Free some space and try again.";
        }
        if (LostSource.is(e)) return LostSource.TEXT;
        String text = e.getMessage();
        return text != null && !text.isEmpty() ? text : e.getClass().getSimpleName();
    }

    // The copy's progress line: "N of M MB" when the provider gave the file's size, else "N MB".
    static String copyProgress(long copied, long size) {
        return size > 0 ? "Copying your disc image… " + copied / MB + " of " + size / MB + " MB"
                        : "Copying your disc image… " + copied / MB + " MB copied";
    }

    // The build's progress line while files compile in parallel.
    static String compileProgress(int done, int files, int jobs) {
        return "Compiling: " + done + " of " + files + " files done" + (jobs > 1 ? " (" + jobs + " at once)…" : "…");
    }
}
