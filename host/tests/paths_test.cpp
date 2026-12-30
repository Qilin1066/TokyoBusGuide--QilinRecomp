// The data folder (paths.cpp) when its name is outside the system's ANSI code
// page, as a Japanese or Cyrillic user name on an English Windows makes it:
// the environment is read as Unicode, and a save and a settings file written
// there read back. The game has no UTF-8 manifest: a narrow getenv would give
// the name in the ANSI code page, with '?' for what it lacks.
//   (no argument)       QILIN_SAVE_DIR names the folder;
//   --game-variable     the game's own variable (save_dir_variable()) names it,
//                       and comes before QILIN_SAVE_DIR, which names another;
//   --portable [<app>]  (Windows, portable_paths_test.cmake) the folder found
//                       without either, from where the program is, for the
//                       game <app> (set_app_name; QILIN_APP without it), must
//                       be QILIN_EXPECT_DATA_DIR.
#include "qilin/host/file_store.hpp"
#include "qilin/host/paths.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>

// The project's runtime path helpers, where the test is built with them
// (recomp/runtime): the development switches that name a file read the
// environment and open their files the same way.
#if __has_include("path.hpp")
#include "path.hpp"
#define QILIN_PATHS_TEST_RUNTIME 1
#endif

namespace fs = std::filesystem;

namespace {
std::string utf8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}
// Sets (or, given nothing, clears) a variable, its text kept whole on Windows.
bool set_env(const std::string& name, const fs::path& value) {
#if defined(_WIN32)
    return _wputenv_s(fs::path(name).c_str(), value.c_str()) == 0;
#else
    return value.empty() ? unsetenv(name.c_str()) == 0 : setenv(name.c_str(), value.c_str(), 1) == 0;
#endif
}
}  // namespace

int main(int argc, char** argv) {
    int failures = 0;
    const auto check = [&](bool ok, const char* label) {
        if (!ok) ++failures, std::fprintf(stderr, "FAIL: %s\n", label);
    };
    const std::string_view mode = argc > 1 ? argv[1] : "";
    const bool portable = mode == "--portable", own_variable = mode == "--game-variable", relative = mode == "--relative";
    const bool relative_xdg = mode == "--xdg-relative";
    if (!mode.empty() && !portable && !own_variable && !relative && !relative_xdg) return 2;
    std::string app = QILIN_APP;
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path scratch = fs::temp_directory_path() / ("qilin_paths_test_" + std::to_string(nonce));
    const fs::path top = scratch / fs::path(u8"qilin_data_保存_Ж_é");
    fs::path dir = top / "qilin" / app;
    const fs::path other = scratch / fs::path(u8"qilin_data_other_データ");
    const auto initial_cwd = fs::current_path();
    fs::path named_save = dir;
    std::error_code ec;
    if (portable) {
#if defined(_WIN32)
        const wchar_t* expected = _wgetenv(L"QILIN_EXPECT_DATA_DIR");
        if (!expected || !*expected) return 2;
        dir = expected;
        if (argc > 2) app = argv[2], qilin::host::set_app_name(argv[2]);
        check(set_env(qilin::host::save_dir_variable(), {}) && set_env("QILIN_SAVE_DIR", {}), "clear the data folder's variables");
#else
        return 2;
#endif
    } else {
        if (!fs::create_directory(scratch, ec)) return 2;
        if (own_variable) {
            check(set_env(qilin::host::save_dir_variable(), dir) && set_env("QILIN_SAVE_DIR", other), "set the game's variable and QILIN_SAVE_DIR");
            named_save = other;
        } else if (relative_xdg) {
            check(set_env(qilin::host::save_dir_variable(), {}) && set_env("QILIN_SAVE_DIR", {}) &&
                  set_env("XDG_DATA_HOME", "relative-xdg") && set_env("HOME", top), "configure XDG and HOME");
            dir = top / ".local" / "share" / "qilin" / app;
            named_save.clear();
        } else {
            if (relative) {
                fs::current_path(scratch);
                named_save = dir.lexically_relative(scratch);
            }
            check(set_env(qilin::host::save_dir_variable(), {}) && set_env("QILIN_SAVE_DIR", named_save), "set QILIN_SAVE_DIR");
        }
    }
    const fs::path folder = qilin::host::user_folder();
    if (relative) fs::current_path(initial_cwd);
    const bool same_folder = qilin::host::plain_folder(folder) == dir || (relative && fs::equivalent(folder, dir, ec));
    check(same_folder, "the data folder is the expected location, every character kept");
    check(fs::is_directory(dir, ec), "the data folder is made");
    check(!own_variable || !fs::exists(other, ec), "the game's own variable comes before QILIN_SAVE_DIR");
    const std::string name = reinterpret_cast<const char*>(u8"qilin_data_保存_Ж_é");
    const std::string tail = name + "/qilin/" + app, windows_tail = name + "\\qilin\\" + app;
    check(portable || relative_xdg || utf8(folder).ends_with(tail) || utf8(folder).ends_with(windows_tail),
          "the data folder's name in messages is UTF-8");

    {
        using qilin::host::long_folder, qilin::host::plain_folder;
        const fs::path deep = dir / std::string(90, 'a') / std::string(90, 'b'), given = long_folder(deep);
        check(plain_folder(given) == deep && long_folder(given) == given, "a long folder and back");
        check(long_folder("saves") == fs::path("saves") && plain_folder(dir) == dir, "others stay as they are");
#if defined(_WIN32)
        check(given.native().starts_with(L"\\\\?\\"), "a long folder without the limit of 260");
        const fs::path share = fs::path(L"\\\\server\\share") / std::string(150, 'c');
        check(long_folder(share).native().starts_with(L"\\\\?\\UNC\\server\\") && plain_folder(long_folder(share)) == share, "one on a server too");
#endif
        fs::create_directories(given, ec);
        const fs::path file = given / std::string(90, 'd');
        std::string back;
        check(!ec && qilin::host::atomic_write(file, "kept") && qilin::host::read_file(file, back) && back == "kept", "a file past 260 characters");
        fs::remove_all(given.parent_path(), ec);
    }
    std::string bytes;
    check(qilin::host::atomic_write(folder / "memory_card_a1.bin", std::string(128, '\x5A')), "write a memory card there");
    check(qilin::host::read_file(folder / "memory_card_a1.bin", bytes) && bytes == std::string(128, '\x5A'), "read it back");
    check(qilin::host::atomic_write(folder / (app + ".ini"), "msaa = 4\n"), "write a settings file there");
    check(qilin::host::read_file(folder / (app + ".ini"), bytes) && bytes == "msaa = 4\n", "read it back");
    check(qilin::host::atomic_write(folder / fs::path(u8"セーブ.bin"), "saved"), "write a file with a Unicode name there");
    check(qilin::host::read_file(dir / fs::path(u8"セーブ.bin"), bytes) && bytes == "saved", "read it back");
    if (portable) fs::remove(folder / fs::path(u8"セーブ.bin"), ec);

#if defined(QILIN_PATHS_TEST_RUNTIME)
    // The development switches that name a file (QILIN_SHOT, QILIN_DUMP, QILIN_WAV and others) read the
    // environment and open their files the same way: every character kept.
    if (!portable) {
        check(qilin::env_utf8("QILIN_SAVE_DIR") == qilin::utf8_path(named_save), "an environment variable's text is read as UTF-8");
    }
    check(qilin::env_utf8("QILIN_NOT_SET_ANYWHERE").empty(), "one that isn't set is empty");
#if defined(_WIN32)
    check(qilin::utf8_path(fs::path(L"odd\xD83D.sav")) == "odd\xEF\xBF\xBD.sav", "half a UTF-16 pair in a name (Windows allows it) is shown, not an exception");
    check(qilin::utf8_path(fs::path(L"\xD83D\xDE00 \x4FDD")) == "\xF0\x9F\x98\x80 \xE4\xBF\x9D", "and every other name as it is");
#endif
    const std::string shot = qilin::utf8_path(folder / "frame_1.ppm");
    if (std::FILE* f = qilin::open_utf8(shot, "wb")) {
        check(std::fputs("P6", f) >= 0 && std::fclose(f) == 0, "write a file named in UTF-8");
        check(qilin::host::read_file(folder / "frame_1.ppm", bytes) && bytes == "P6", "it is in the folder with that name");
        if (portable) fs::remove(folder / "frame_1.ppm", ec);
    } else {
        check(false, "open a file named in UTF-8");
    }
#endif

    if (!portable) fs::remove_all(scratch, ec);
    if (failures) return 1;
    std::printf("paths: ok (%s)\n", utf8(folder).c_str());
    return 0;
}
