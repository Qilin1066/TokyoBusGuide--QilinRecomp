// What a crash says (crash_report.hpp), each crash in a child process whose messages are read here;
// what is being written then (writes_under_way.hpp), the system's request to end (quit_request.hpp;
// Windows' messages go to this program's own hidden window only), a start that never showed its picture
// (start_mark.hpp) and memory refused (short_memory.hpp). Nothing is shown: the messages go to a
// pipe, and no box comes then.
#include "qilin/host/crash_report.hpp"
#include "qilin/host/file_writer.hpp"
#include "qilin/host/quit_request.hpp"
#include "qilin/host/short_memory.hpp"
#include "qilin/host/start_mark.hpp"
#include "qilin/host/writes_under_way.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>
#include <random>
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

// The address and thread sanitizers bring an operator new of their own, which ends the process at a
// size nothing could serve instead of throwing: that request is left out under them.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define QILIN_TEST_SANITIZED_NEW 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define QILIN_TEST_SANITIZED_NEW 1
#endif
#endif
#ifndef QILIN_TEST_SANITIZED_NEW
#define QILIN_TEST_SANITIZED_NEW 0
#endif

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}

int* volatile g_nowhere = nullptr;
// The fault itself, which UBSan's check of the pointer would otherwise end the program before.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline, no_sanitize("undefined")))
#endif
void store_nowhere() { *g_nowhere = 1; }
bool g_crash_again = false;

#if defined(_WIN32)
LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
    host::begin_crash_report();
    if (g_crash_again) store_nowhere();
    char what[512];
    host::describe_exception(e, what, sizeof what);
    std::fprintf(stderr, "crashed: %s\n", what);
    host::show_stop_reason("test", what);  // (nothing: the messages go to a pipe)
    std::fflush(stderr);
    host::settle_writes();
    std::_Exit(70);
}
void stopped(const char* what) { std::fprintf(stderr, "stopped: %s\n", what); }
#else
void crashed(int number, siginfo_t* info, void* context) {
    host::begin_crash_report();
    if (g_crash_again) store_nowhere();
    static char what[512];
    host::describe_signal(number, info, context, what, sizeof what);
    (void)!write(2, "crashed: ", 9);
    (void)!write(2, what, std::strlen(what));
    (void)!write(2, "\n", 1);
    host::settle_writes();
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
    if (std::strcmp(mode, "saving") == 0)
        host::file_writer().post([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            std::fputs("the save is written\n", stderr);
            std::fflush(stderr);
        });
    store_nowhere();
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
    const std::string saving = run(program, "saving", clean);
    std::printf("%s", saving.c_str());
    check(!clean && has(saving, "crashed: ") && has(saving, "the save is written"), "a crash waits for the save another thread is writing");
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

using Clock = std::chrono::steady_clock;
long long ms_since(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

void writes() {
    using std::chrono::milliseconds;
    check(host::settle_writes(), "nothing is being written");
    host::write_posted();
    auto start = Clock::now();
    check(!host::settle_writes(milliseconds(200)) && ms_since(start) >= 190 && ms_since(start) < 2000, "a write that never ends is waited for no longer than the limit");
    {
        const host::WriteRunning running;
        start = Clock::now();
        check(!host::settle_writes(milliseconds(5000)) && ms_since(start) < 2000, "the thread that crashed while it wrote doesn't wait for itself");
    }
    check(host::settle_writes(), "and nothing is left after it");
}

// Windows signing out: its messages, sent to this program's own hidden window and to nothing else.
void session_end() {
    using std::chrono::milliseconds;
#if defined(_WIN32)
    const auto window_there = [] {
        for (int k = 0; k < 400 && !host::session_window(); ++k) Sleep(5);
        return static_cast<HWND>(host::session_window());
    };
    // Refused: the class's name is taken.
    WNDCLASSW taken{};
    taken.lpfnWndProc = DefWindowProcW;
    taken.hInstance = GetModuleHandleW(nullptr);
    taken.lpszClassName = L"QilinSessionEnd";
    check(RegisterClassW(&taken) != 0, "(the window's class is taken)");
    host::watch_session_end();
    host::quit_done();
    check(!host::session_window() && !host::quit_requested(), "a window that can't be made: the program goes on");
    UnregisterClassW(taken.lpszClassName, taken.hInstance);

    host::watch_session_end(milliseconds(300));
    HWND window = window_there();
    DWORD process = 0;
    const DWORD thread = window ? GetWindowThreadProcessId(window, &process) : 0;
    check(window && process == GetCurrentProcessId() && thread != GetCurrentThreadId(), "the hidden window is there, on a thread of its own");
    if (!window || process != GetCurrentProcessId()) return;
    check(!IsWindowVisible(window) && GetAncestor(window, GA_PARENT) == GetDesktopWindow(), "not shown, and top-level");
    check(SendMessageW(window, WM_QUERYENDSESSION, 0, 0) == TRUE && !host::quit_requested(), "asked whether the session may end: yes, and the game goes on");
    SendMessageW(window, WM_ENDSESSION, FALSE, 0);
    SendMessageW(window, WM_CLOSE, 0, 0);
    check(!host::quit_requested() && IsWindow(window), "a cancelled sign-out leaves the game running");
    auto start = Clock::now();
    SendMessageW(window, WM_ENDSESSION, TRUE, 0);
    const long long waited = ms_since(start);
    bool soon = false;
    check(host::quit_requested(&soon) && soon, "the session ends: the ordinary quit is asked for");
    check(waited >= 290 && waited < 2000, "a program that doesn't answer is waited for no longer than the limit");
    host::quit_done();
    check(!IsWindow(window) && !host::session_window(), "the window goes at the end");

    host::watch_session_end(milliseconds(20000));
    window = window_there();
    if (!window) return check(false, "a second window");
    start = Clock::now();
    std::atomic<long long> let_go{-1};
    std::thread system([&] {
        SendMessageW(window, WM_ENDSESSION, TRUE, 0);
        let_go = ms_since(start);
    });
    std::this_thread::sleep_for(milliseconds(300));
    check(let_go < 0, "the system is held while the game saves");
    const auto done = Clock::now();
    host::quit_done();
    check(ms_since(done) < 900, "the end doesn't wait for the window that waits for it");
    system.join();
    check(let_go >= 290 && let_go < 5000, "and let go once the saves are on the disk");
    host::quit_done();  // (twice: nothing)
#else
    host::watch_session_end(milliseconds(1));
    host::quit_done();
    check(!host::session_window() && !host::quit_requested(), "no such window outside Windows");
#endif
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
    const fs::path folder = (fs::temp_directory_path() / QILIN_APP "_start_mark_test").concat("-" + std::to_string(std::random_device{}()));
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
#if !QILIN_TEST_SANITIZED_NEW
    volatile std::size_t too_much = std::size_t(1) << (sizeof(std::size_t) * 8 - 2);
    bool refused = false;
    try {
        ::operator delete(::operator new(too_much));
    } catch (const std::bad_alloc&) {
        refused = true;
    }
    check(refused, "an allocation nothing could serve is refused, without a wait where it may be");
#endif
    std::thread thread = host::needed_thread([] {});
    thread.join();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--child") == 0) {
        if (std::strcmp(argv[2], "session") != 0) return child(argv[2]);
        session_end();
        return failures ? 1 : 0;
    }
    crashes(argv[0]);
    starts();
    memory();
    writes();
    bool clean = false;  // (a program of its own: what it is asked can't be taken back)
    const std::string session = run(argv[0], "session", clean);
    std::printf("%s", session.c_str());
    check(clean, "the session's end");
    quitting();
    return failures ? 1 : 0;
}
