// The saves' history, as Toy Commander's and 18 Wheeler's (from Punch-Out's), for a memory card that is a folder tree
// (memcard.hpp: memcards/card0 in the data folder, its files written in place). Before the first change to the card in
// a run, a flushed copy of the whole folder is kept in save-backups/card0/ in the data folder, the five newest kept and the last
// one of each of the seven days before them. The
// settings menu lists them; one picked is restored at the next start (restore-save.txt names it), before the game reads
// anything, the present card backed up first so that a restore can itself be undone.
//
// Runtime code: no std::format.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace tokyobus {

inline constexpr size_t kSaveBackupsKept = 5;
inline constexpr size_t kSaveBackupDays = 7;  // and of the days before those, the last copy of each

struct SaveBackup {
    std::filesystem::path dir;  // the copy: save-backups/card0/<time>-<sequence>
    std::string label;          // "Memory card / 2026-11-22 10:41:07" (the computer's own time)
};

// The memory card's folder in the data folder `data` (memcards/card0: port 1's, the only card inserted).
std::filesystem::path card_folder_of(const std::filesystem::path& data);

// A flushed copy of the card into the history (nothing if there is no card yet, or it is empty), the oldest
// removed (kSaveBackupsKept, kSaveBackupDays). False, with `error` saying why, if the copy couldn't be made.
bool backup_card(const std::filesystem::path& data, std::string& error);
// Every copy, the newest first.
std::vector<SaveBackup> save_backups(const std::filesystem::path& data);
// Ask for a copy to be restored at the next start.
bool request_save_restore(const std::filesystem::path& data, const std::filesystem::path& backup, std::string& error);
// At start-up, before the card is read: the restore asked for, if any (and a restore cut short by a crash finished or
// undone). False, with `error`, if one was asked for and couldn't be done (the request is kept, for a look at it).
bool apply_save_restore(const std::filesystem::path& data, std::string& error);
// Query or cancel a request before the next game start.
bool save_restore_pending(const std::filesystem::path& data);
bool cancel_save_restore(const std::filesystem::path& data, std::string& error);

// Start this program again with its command line (the menu's "Restore and restart"); main records the command line
// first. The new copy waits for this one's hold on the data folder (paths.hpp's lock) to go.
void set_command_line(int argc, char** argv);
// Returns only where it can't be started, `error` saying so: the restore stays queued and the game goes on. An iPad's app
// says that it closes and has to be opened again; Android's leaves `restart-game` in the app's own folder, with the
// game's name, for the launcher to open it again. `data`: the game's data folder.
void restart_program(const std::filesystem::path& data, std::string& error);

}  // namespace tokyobus
