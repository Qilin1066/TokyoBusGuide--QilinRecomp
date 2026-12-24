// What a crash says (crash_report.hpp), each crash in a child process whose messages are read here;
// the system's request to end (quit_request.hpp), a start that never showed its picture
// (start_mark.hpp) and memory refused (short_memory.hpp). Nothing is shown: the messages go to a
// pipe, and no box comes then.
#include "qilin/host/crash_report.hpp"
#include "qilin/host/quit_request.hpp"
#include "qilin/host/short_memory.hpp"
#include "qilin/host/start_mark.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#define popen _popen
#define pclose _pclose
#else
#include <unistd.h>
#endif

namespace host = qilin::host;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}

int* volatile g_nowhere = nullptr;
bool g_crash_again = false;

#if defined(_WIN32)
LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
    host::begin_crash_report();
    if (g_crash_again) *g_nowhere = 1;
    char what[512];
    host::describe_exception(e, what, sizeof what);
    std::fprintf(stderr, "crashed: %s\n", what);
    host::show_stop_reason("test", what);  // (nothing: the messages go to a pipe)
    std::fflush(stderr);
    std::_Exit(70);
}
void stopped(const char* what) { std::fprintf(stderr, "stopped: %s\n", what); }
#else
void crashed(int number, siginfo_t* info, void* context) {
    host::begin_crash_report();
    if (g_crash_again) *g_nowhere = 1;
    static char what[512];
    host::describe_signal(number, info, context, what, sizeof what);
    (void)!write(2, "crashed: ", 9);
    (void)!write(2, what, std::strlen(what));
    (void)!write(2, "\n", 1);
    host::end_with_signal(number);
}
#endif

int child(const char* mode) {
#if defined(_WIN32)
    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
    SetUnhandledExceptionFilter(crashed);
    host::report_c_library_stops(stopped);
#else
    host::prepare_signal_reports();
    struct sigaction action {};
    action.sa_sigaction = crashed;
    action.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&action.sa_mask);
    for (const int number : host::kCrashSignals) sigaction(number, &action, nullptr);
#endif
    g_crash_again = std::strcmp(mode, "again") == 0;
    if (std::strcmp(mode, "abort") == 0) std::abort();
    *g_nowhere = 1;
    return 0;
}

// The child's messages, and whether it ended with 0.
std::string run(const std::string& program, const char* mode, bool& clean) {
    std::string command = "\"" + program + "\" --child " + mode + " 2>&1";
#if defined(_WIN32)
    command = "\"" + command + "\"";  // (cmd takes the outer quotes off)
#endif
    std::string out;
    std::FILE* const pipe = popen(command.c_str(), "r");
    if (!pipe) return "(it couldn't be started)";
    char part[512];
    while (std::fgets(part, sizeof part, pipe)) out += part;
    clean = pclose(pipe) == 0;
    return out;
}

void crashes(const std::string& program) {
    const auto has = [](const std::string& text, const char* part) { return text.find(part) != std::string::npos; };
    bool clean = true;
    const std::string fault = run(program, "fault", clean);
    std::printf("%s", fault.c_str());
#if defined(_WIN32)
    check(!clean && has(fault, "crashed: an access violation (writing address") && has(fault, "+0x"), "a fault: its kind, the address, the module");
#else
    // (A sanitizer or an emulator may give another address: the kind is what counts.)
    check(!clean && has(fault, "crashed: a ") && has(fault, "address 0x"), "a fault: its kind and the address");
#endif
    const std::string aborted = run(program, "abort", clean);
    std::printf("%s", aborted.c_str());
    check(!clean && has(aborted, "an abort"), "an abort is reported");
    const std::string again = run(program, "again", clean);
#if defined(_WIN32)
    check(!clean, "a crash inside the report ends the program");  // (the system's doing: no filter is asked twice)
#else
    check(!clean && has(again, "crashed again while reporting"), "a crash inside the report ends the program");
#endif
}

void quitting() {
    bool soon = true;
    check(!host::quit_requested(&soon) && !soon, "nobody has asked the program to end");
    host::take_quit_requests(false);
#if defined(_WIN32)
    host::request_quit();
#else
    raise(SIGTERM);
    raise(SIGPIPE);  // (ignored)
#endif
    check(host::quit_requested(&soon) && !soon, "the system's request is counted, and the program goes on");
    host::request_quit(true);
    check(host::quit_requested(&soon) && soon, "one that ends it soon");
}

void set_variable(const char* name, const char* value) {
#if defined(_WIN32)
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

void starts() {
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / QILIN_APP "_start_mark_test";
    std::error_code ec;
    fs::remove_all(folder, ec);
    fs::create_directories(folder);
    const fs::path mark = folder / QILIN_APP ".starting";
    set_variable("QILIN_VULKAN_LAYERS", "");
    check(host::begin_start(folder).empty() && fs::exists(mark), "a start leaves its mark, and leaves nothing out");
    host::start_done();
    check(!fs::exists(mark), "which goes at the first picture");
    check(host::begin_start(folder).empty(), "so the next start is as ever");
    check(!host::begin_start(folder).empty(), "after one that never got there, overlays are left out");
    set_variable("QILIN_VULKAN_LAYERS", "on");
    check(host::begin_start(folder).empty(), "unless they are asked for");
    host::start_done();
    set_variable("QILIN_VULKAN_LAYERS", "off");
    check(!host::begin_start(folder).empty(), "or always, when that is asked for");
    host::start_done();
    host::start_done();
    fs::remove_all(folder, ec);
}

void memory() {
    host::watch_memory();
    const host::MayFail may_fail;
    volatile std::size_t too_much = std::size_t(1) << (sizeof(std::size_t) * 8 - 2);
    bool refused = false;
    try {
        ::operator delete(::operator new(too_much));
    } catch (const std::bad_alloc&) {
        refused = true;
    }
    check(refused, "an allocation nothing could serve is refused, without a wait where it may be");
    std::thread thread = host::needed_thread([] {});
    thread.join();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--child") == 0) return child(argv[2]);
    crashes(argv[0]);
    starts();
    memory();
    quitting();
    return failures ? 1 : 0;
}
