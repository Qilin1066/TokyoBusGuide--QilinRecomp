// Where this port keeps what it writes (saves, settings, the pipeline cache).
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <filesystem>
#include <string>

namespace qilin::host {

// The game's data folder, created if missing. The first of:
// - the game's own variable, save_dir_variable() (QILIN_APP in capitals, then
//   _SAVE_DIR);
// - QILIN_SAVE_DIR (the launcher's, for game.txt's data_folder = beside);
// - on Windows, data/<app> beside the download where its launcher's kit says
//   data_folder = beside (kit/game.txt, or kit/games/<app>.txt over it: the
//   program started by itself from the kit's work/ or work/<app>/), and
//   beside the program outside a kit where the build defines
//   QILIN_DATA_BESIDE (qilin_host_library's DATA_BESIDE);
// - qilin/<app> in the platform's per-user application data (Windows:
//   %LOCALAPPDATA%; macOS: ~/Library/Application Support; iPadOS and iOS:
//   the app's Documents, which the Files app shows; elsewhere $XDG_DATA_HOME
//   or ~/.local/share).
// <app> is QILIN_APP, the game's short name, unless set_app_name gave
// another. The environment is read as UTF-16 on Windows: a user name in any
// letters. Found once, at the first call.
std::filesystem::path user_folder();
// On Windows a folder of 160 characters or more, whole, in the form without the limit of 260 (\\?\C:\...): a file's
// name in it, a save's copy with its temporary one the longest, could pass that. Others, and elsewhere, as they are.
// user_folder() is so; plain_folder() gives it back as Explorer takes it.
std::filesystem::path long_folder(const std::filesystem::path& folder);
inline std::filesystem::path plain_folder(const std::filesystem::path& folder) {
#if defined(_WIN32)
    const std::wstring& text = folder.native();
    if (text.starts_with(L"\\\\?\\UNC\\")) return std::filesystem::path(L"\\\\" + text.substr(8));
    if (text.starts_with(L"\\\\?\\")) return std::filesystem::path(text.substr(4));
#endif
    return folder;
}
// Before the first user_folder(): the data folder's name, for a program that
// carries several games, each with its own folder (the launcher's game
// names). QILIN_APP if never set; no effect once user_folder() has been asked.
void set_app_name(const char* name);
// The game's own variable naming its data folder, looked at before
// QILIN_SAVE_DIR: QILIN_APP in capitals, then _SAVE_DIR (QILIN_APP "tokyobus":
// TOKYOBUS_SAVE_DIR).
std::string save_dir_variable();

// One copy of the game to a data folder: two would overwrite each other's settings, saves, pipeline cache and log.
// Takes `<QILIN_APP>.lock` in user_folder() for this process (held until it ends, however it ends: the system drops
// the lock with the process); false if another process holds it (after waiting up to `wait_ms` for it to let go). If
// the folder can't be locked at all (a file system without locks), says so on stderr and returns true: the lock
// guards, it never stops the game on its own account.
bool lock_user_folder(unsigned wait_ms);
// Lets go of it (the test's; the game holds it to its end).
void unlock_user_folder();

}  // namespace qilin::host
