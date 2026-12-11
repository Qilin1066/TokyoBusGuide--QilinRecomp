// The data folder's lock (host/include/qilin/host/paths.hpp): taken once, refused to a second taker while held (the
// second open of the lock file is what another copy of the game would make), given up and taken again. Billy Hatcher's.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "qilin/host/paths.hpp"

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}
void set_env(const std::string& name, const std::string& value) {
#if defined(_WIN32)
    _putenv_s(name.c_str(), value.c_str());
#else
    if (value.empty()) unsetenv(name.c_str());
    else setenv(name.c_str(), value.c_str(), 1);
#endif
}
}  // namespace

int main() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("qilin_folder_lock_test_" QILIN_APP);
    std::filesystem::remove_all(dir);
    // The launcher's variable, the game's own cleared (it would come first).
    set_env(qilin::host::save_dir_variable(), "");
    set_env("QILIN_SAVE_DIR", dir.string());
    check(qilin::host::user_folder() == dir, "the folder is QILIN_SAVE_DIR's");
    check(qilin::host::lock_user_folder(0), "the first taker gets the lock");
    check(std::filesystem::exists(dir / (QILIN_APP ".lock")), "the lock is <game>.lock in the folder");
    check(!qilin::host::lock_user_folder(0), "a second taker is refused while it's held");
    check(!qilin::host::lock_user_folder(200), "and still refused after waiting");
    qilin::host::unlock_user_folder();
    check(qilin::host::lock_user_folder(0), "once let go, it can be taken again");
    qilin::host::unlock_user_folder();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::puts(g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
