// Where this port keeps what it writes (saves, settings, the pipeline cache).
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <filesystem>

namespace qilin::host {

// The game's data folder, as the other Qilin recomps keep theirs:
// qilin/<app> in the platform's per-user application data (Windows:
// %LOCALAPPDATA%; macOS: ~/Library/Application Support; elsewhere
// $XDG_DATA_HOME or ~/.local/share), or TOKYOBUS_SAVE_DIR if set, else
// QILIN_SAVE_DIR (the launcher's, game.txt's data_folder = beside). On
// Windows, without either, data/<app> beside the download where its kit says
// data_folder = beside (kit/game.txt, or kit/games/<app>.txt over it: the
// program started by itself from work/<app>/), and beside the program outside
// a kit where the build defines QILIN_DATA_BESIDE. Created if missing. <app>
// is set_app_name's: each game has its own folder, the launcher's game name
// (tokyobus1, tokyobus2: tools/player-kit/games.sh).
std::filesystem::path user_folder();
// Before the first user_folder(): the data folder's name ("tokyobus" if never set).
void set_app_name(const char* name);

// One copy of the game to a data folder: two would overwrite each other's settings, saves, pipeline cache and log.
// Takes `tokyobus.lock` in user_folder() for this process (held until it ends, however it ends: the system drops
// the lock with the process); false if another process holds it (after waiting up to `wait_ms` for it to let go). If
// the folder can't be locked at all (a file system without locks), says so on stderr and returns true: the lock
// guards, it never stops the game on its own account.
bool lock_user_folder(unsigned wait_ms);
// Lets go of it (the test's; the game holds it to its end).
void unlock_user_folder();

}  // namespace qilin::host
