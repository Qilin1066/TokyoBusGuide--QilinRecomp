// The saves' history (save_history.hpp) for a memory card that is a folder: copies kept before the card changes, five,
// listed newest first; a restore asked for is done at the next start, the present card kept first; a restore cut short
// is put right; what isn't a copy in the history is refused.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <chrono>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "qilin/path.hpp"
#include "save_history.hpp"

namespace {

namespace fs = std::filesystem;
int failures = 0;

void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAIL %s\n", what);
    ++failures;
}

std::string read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void write(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}
// The game's save as a card holds it: a folder with its files (tbg1's are named like this).
void save(const fs::path& card, const std::string& text) {
    write(card / "BISLPM-65032" / "icon.sys", "icon");
    write(card / "BISLPM-65032" / "BISLPM-65032", text);
}
std::string saved(const fs::path& card) { return read(card / "BISLPM-65032" / "BISLPM-65032"); }

// A data folder so deep in others that its files lie past Windows' 260 characters, given as \\?\C:\... as such a folder
// must be: the card, its history and a restore work there too.
void check_deep_folder(const fs::path& root) {
    fs::path top = root / "deep";
#if defined(_WIN32)
    top = fs::path(L"\\\\?\\" + fs::absolute(top).make_preferred().native());
#endif
    const fs::path data = top / std::string(120, 'a') / std::string(120, 'b') / std::string(60, 'c');
    const fs::path card = tokyobus::card_folder_of(data);
    std::string error;
    for (int k = 0; k < 7; ++k) {
        save(card, "deep " + std::to_string(k));
        check(tokyobus::backup_card(data, error), "a card in a very deep folder copied into the history");
    }
    const auto kept = tokyobus::save_backups(data);
    check(kept.size() == 5 && saved(kept.back().dir) == "deep 2", "five copies kept in a very deep folder");
    if (kept.size() != 5) return;
    check(tokyobus::request_save_restore(data, kept.back().dir, error), "a restore asked for in a very deep folder");
    const bool restored = tokyobus::apply_save_restore(data, error);
    if (!restored) std::fprintf(stderr, "     %s\n", error.c_str());
    check(restored && saved(card) == "deep 2" && !tokyobus::save_restore_pending(data), "a restore done in a very deep folder");
    std::error_code ec;
    fs::remove_all(top, ec);
}

// One long enough that the card's files still fit in Windows' 260 characters, but not their copies' names: given by its
// plain name, each change to the card was refused for want of a copy.
void check_long_folder(const fs::path& root) {
    fs::path data = root / "long";
    while (data.native().size() < 170) data /= std::string(std::min<size_t>(40, 191 - data.native().size()), 'd');
    const fs::path card = tokyobus::card_folder_of(data);
    std::string error;
    save(card, "long 0");
    check(tokyobus::backup_card(data, error), "a card in a long folder copied before it changes");
    save(card, "long 1");
    const auto kept = tokyobus::save_backups(data);
    check(kept.size() == 1 && saved(kept[0].dir) == "long 0", "its copy listed");
    check(kept.size() == 1 && tokyobus::request_save_restore(data, kept[0].dir, error) && tokyobus::apply_save_restore(data, error) &&
              saved(card) == "long 0" && saved(data / "memcards" / "card0") == "long 0",
          "and put back, the same card by its plain name");
    fs::path top = root / "long";
#if defined(_WIN32)
    top = fs::path(L"\\\\?\\" + fs::absolute(top).make_preferred().native());
#endif
    std::error_code ec;
    fs::remove_all(top, ec);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const fs::path root = fs::absolute(argv[1]).lexically_normal() / fs::path(u8"data_保_é");
    if (!root.parent_path().filename().string().starts_with("save-history-")) return 2;
    std::error_code ec;
    fs::remove_all(root.parent_path(), ec);
    fs::create_directories(root);
    struct Cleanup {
        fs::path dir;
        ~Cleanup() {
            std::error_code e;
            fs::remove_all(dir, e);
        }
    } cleanup{root.parent_path()};
    const fs::path card = tokyobus::card_folder_of(root);
    check(card == root / "memcards" / "card0", "the card is memcards/card0 in the data folder");
    std::string error;

    check(tokyobus::backup_card(root, error) && tokyobus::save_backups(root).empty(), "no card yet: nothing kept, no error");
    check_deep_folder(root);
    check_long_folder(root);
    fs::create_directories(card);
    check(tokyobus::backup_card(root, error) && tokyobus::save_backups(root).empty(), "an empty card: nothing kept");

    // Seven saves, a copy before each: the five newest stay, the newest first.
    save(card, "save 0");
    for (int k = 0; k < 7; ++k) {
        check(tokyobus::backup_card(root, error), "a copy kept before a save");
        save(card, "save " + std::to_string(k + 1));
    }
    std::vector<tokyobus::SaveBackup> list = tokyobus::save_backups(root);
    check(list.size() == 5, "five copies kept");
    check(list.size() == 5 && saved(list[0].dir) == "save 6" && saved(list[4].dir) == "save 2" &&
              read(list[0].dir / "BISLPM-65032" / "icon.sys") == "icon",
          "the newest first, whole folders, the oldest two gone");
    check(!list.empty() && list[0].label.starts_with("Memory card / ") && list[0].label.size() >= sizeof "Memory card / 2026-11-22 10:41:07" - 1,
          "labelled with the computer's own time");

    {
        const auto folder = root / "label-test";
        const auto history = folder / "save-backups" / "card0";
        const auto older = history / "00001700000000000000-000001";
        const auto newer = history / "00001700000000000000-000002";
        save(older, "older");
        save(newer, "newer");
        const auto choices = tokyobus::save_backups(folder);
        check(choices.size() == 2 && choices[0].dir == newer && choices[0].label.ends_with(" (1 of 2)") &&
              choices[1].dir == older && choices[1].label.ends_with(" (2 of 2)"),
              "same-second card backups have distinct labels ordered newest first");
    }
    {
        // Ten days with two copies each, then five of one day more: the five latest stay, and the last of each of the
        // seven days before.
        const auto folder = root / "days";
        const auto history = folder / "save-backups" / "card0";
        const auto at = [&](int64_t day, int64_t hour) {
            char name[40];
            std::snprintf(name, sizeof name, "%020lld-000000", static_cast<long long>((day * 24 + hour) * 3'600'000'000));
            return history / name;
        };
        save(tokyobus::card_folder_of(folder), "today");
        for (int day = 100; day < 110; ++day) save(at(day, 3), "morning"), save(at(day, 20), "evening");
        for (int hour = 1; hour <= 5; ++hour) save(at(110, hour), "last day");
        check(tokyobus::backup_card(folder, error), "a copy made beside older days' copies");
        bool evenings = true;
        for (int day = 103; day < 110; ++day) evenings = evenings && fs::exists(at(day, 20)) && !fs::exists(at(day, 3));
        check(evenings && !fs::exists(at(102, 20)) && fs::exists(at(110, 5)) && tokyobus::save_backups(folder).size() == 5 + 7 + 0,
              "the five latest stay, and the last copy of each of the seven days before");
    }
#ifdef _WIN32
    {
        // A save another program holds for a moment (a virus scanner): the card's copy waits for it.
        const auto folder = root / "held-save";
        const auto live = tokyobus::card_folder_of(folder);
        write(live / "SAVE", "held");
        const HANDLE holder = CreateFileW((live / "SAVE").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        check(holder != INVALID_HANDLE_VALUE, "hold a save");
        std::thread release([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            CloseHandle(holder);
        });
        check(tokyobus::backup_card(folder, error) && tokyobus::save_backups(folder).size() == 1, "a save held for a moment is copied into the history");
        release.join();
    }
    {
        const auto folder = root / "locked-retention";
        const auto live = tokyobus::card_folder_of(folder);
        const auto history = folder / "save-backups" / "card0";
        const std::string prefix = "00001700000000000000-00000";
        save(live, "live before restore");
        for (int i = 0; i < 5; ++i) save(history / (prefix + std::to_string(i)), "restore target");
        const auto expired = history / (prefix + "0");
        const auto selected = history / (prefix + "4");
        const HANDLE held = CreateFileW(expired.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        check(held != INVALID_HANDLE_VALUE, "hold an expired backup directory open");
        if (held != INVALID_HANDLE_VALUE) {
            check(tokyobus::request_save_restore(folder, selected, error), "queue restore with an expired backup locked");
            check(tokyobus::apply_save_restore(folder, error) && error.empty(),
                  "a locked expired folder does not fail a completed card restore");
            const auto choices = tokyobus::save_backups(folder);
            check(saved(live) == "restore target" && !tokyobus::save_restore_pending(folder) &&
                  choices.size() == 6 && saved(choices.front().dir) == "live before restore",
                  "the completed card restore retains the previous card and clears its request");
            CloseHandle(held);
            check(tokyobus::backup_card(folder, error) && !fs::exists(expired) &&
                  tokyobus::save_backups(folder).size() == 5,
                  "the next backup prunes expired copies after the lock clears");
        }
    }
#endif

    // A restore of the oldest kept: at the next start, the present card kept first.
    const auto stray_request = root / "restore-save.txt.tmp";
    write(stray_request, "keep this");
    const auto pending_request_path = root / "restore-save.txt";
    check(tokyobus::request_save_restore(root, list.front().dir, error), "queue a backup to supersede");
    const auto superseded_request = read(pending_request_path);
    check(tokyobus::request_save_restore(root, list[4].dir, error) && fs::exists(root / "restore-save.txt"), "a restore asked for");
    fs::rename(pending_request_path, root / "restore-save.applying.txt");
    std::ofstream(pending_request_path, std::ios::binary) << superseded_request;
    check(read(stray_request) == "keep this", "a queued restore keeps unrelated temporary files");
    write(card / "extra" / "file", "a folder the copy hadn't");
#if defined(_WIN32)
    const HANDLE card_lock = CreateFileW(card.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    check(card_lock != INVALID_HANDLE_VALUE, "the live card can be locked against rename");
    if (card_lock != INVALID_HANDLE_VALUE) {
        check(!tokyobus::apply_save_restore(root, error) && saved(card) == "save 7", "a locked card prevents replacement");
        check(saved(list[4].dir) == "save 2" && tokyobus::save_restore_pending(root), "a failed restore keeps the requested old copy");
        check(tokyobus::save_backups(root).size() == 5, "a failed restore leaves no extra copy");
        CloseHandle(card_lock);
    }
#endif
    check(tokyobus::apply_save_restore(root, error) && saved(card) == "save 2", "the copy restored at the start");
    check(!fs::exists(pending_request_path), "a completed restore clears the superseded request");
    fs::remove(pending_request_path);
    check(!fs::exists(card / "extra"), "the card is the copy, nothing of the present one left in it");
    check(!fs::exists(root / "restore-save.txt") && !fs::exists(root / "memcards" / "card0.old") &&
              !fs::exists(root / "memcards" / "card0.restore.tmp"),
          "the request done and removed, nothing left aside");
    list = tokyobus::save_backups(root);
    check(list.size() == 5 && saved(list[0].dir) == "save 7", "the card it replaced is kept, so the restore can be undone");
    check(tokyobus::apply_save_restore(root, error), "no request: nothing to do");

    // Cancelling while one restore is being applied and another is queued cancels both: one press, nothing pending.
    {
        check(tokyobus::request_save_restore(root, list[1].dir, error), "a restore to cancel");
        fs::rename(pending_request_path, root / "restore-save.applying.txt");
        check(tokyobus::request_save_restore(root, list[2].dir, error), "another queued behind it");
        const std::string kept = saved(card);
        check(tokyobus::cancel_save_restore(root, error) && !tokyobus::save_restore_pending(root) &&
                  !fs::exists(root / "restore-save.applying.txt") && !fs::exists(pending_request_path),
              "one cancel leaves no restore pending");
        check(saved(card) == kept && tokyobus::apply_save_restore(root, error), "the card untouched, nothing left to apply");
    }

    // A request edited on Windows (a BOM, CRLF) keeps its meaning.
    {
        check(tokyobus::request_save_restore(root, list[0].dir, error), "a request to edit");
        std::string request = read(root / "restore-save.txt");
        request.pop_back();
        write(root / "restore-save.txt", "\xEF\xBB\xBF" + request + "\r\n");
        list = tokyobus::save_backups(root);
        check(tokyobus::apply_save_restore(root, error) && saved(card) == "save 7", "a BOM and CRLF in the request");
    }

    // What isn't a copy in the history is refused, asked for or written by hand.
    const std::string before = saved(card);
    check(!tokyobus::request_save_restore(root, card, error), "the card itself isn't a copy");
    check(!tokyobus::request_save_restore(root, root / "save-backups" / "card0" / ".." / ".." / "memcards", error), "nor a path out of the history");
    write(root / "restore-save.txt", "../memcards/card0\n");
    check(!tokyobus::apply_save_restore(root, error) && saved(card) == before && fs::exists(root / "restore-save.txt"),
          "a request naming something else: refused, the card unchanged, the request kept");
    write(root / "restore-save.txt", std::string(1025, 'x'));
    check(!tokyobus::apply_save_restore(root, error) && saved(card) == before, "an oversized request refused");
    fs::remove(root / "restore-save.txt");
    const fs::path large = root / "save-backups" / "card0" / "99999999999999999999-000000";
    write(large / "big", std::string((8u << 20) + 1, 'x'));
    check(!tokyobus::request_save_restore(root, large, error), "a copy larger than a card is no copy");
    size_t usable = tokyobus::save_backups(root).size();
    check(usable == 5, "and it isn't listed");
    fs::remove_all(large);

    // A restore cut short by a crash: the card moved aside and no card: put back at the next start.
    fs::rename(card, root / "memcards" / "card0.old");
    check(tokyobus::apply_save_restore(root, error) && saved(card) == before && !fs::exists(root / "memcards" / "card0.old"),
          "a card left aside is put back");
    // A temporary copy left by a crash goes at the next copy.
    fs::create_directories(root / "save-backups" / "card0" / "00000000000000000001-000000.tmp");
    const auto unrelated = root / "save-backups" / "card0" / "manual.tmp";
    write(unrelated / "note.txt", "keep");
    check(tokyobus::backup_card(root, error) && !fs::exists(root / "save-backups" / "card0" / "00000000000000000001-000000.tmp"),
          "a copy cut short is removed");
    check(read(unrelated / "note.txt") == "keep", "cleanup only removes the program's own temporary snapshots");
#if defined(_WIN32)
    auto visible = tokyobus::save_backups(root);
    const auto future = visible.front().dir.parent_path() / "09223372036854775807-000000";
    fs::rename(visible.front().dir, future);
    visible = tokyobus::save_backups(root);
    check(!visible.empty() && visible.front().dir == future && !visible.front().label.ends_with("Unknown date"),
          "a snapshot named by a time to come is dated by when it was written");
    fs::remove_all(future);
#endif
    {
        // The clock set back: a new copy is the newest all the same, and stays when the oldest goes.
        const fs::path clocked = root.parent_path() / "clocked";
        for (int k = 0; k < 5; ++k)
            save(clocked / "save-backups" / "card0" / ("00007258118400000000-00000" + std::to_string(k)), "from 2200");
        save(tokyobus::card_folder_of(clocked), "after the clock went back");
        check(tokyobus::backup_card(clocked, error), "a backup with the clock set back");
        const auto kept = tokyobus::save_backups(clocked);
        check(kept.size() == 5 && saved(kept.front().dir) == "after the clock went back" && kept.front().label.find("2200-") == std::string::npos,
              "is offered first, under its own date, and isn't the one to go");
    }

    // A history through a link is refused before a copy is claimed.
    const fs::path linked = root.parent_path() / "linked", outside = root.parent_path() / "outside";
    save(tokyobus::card_folder_of(linked), "unchanged");
    fs::create_directories(outside);
    fs::create_directory_symlink(outside, linked / "save-backups", ec);
    if (!ec) {
        check(!tokyobus::backup_card(linked, error) && fs::is_empty(outside), "a linked history refused");
    } else {
        std::printf("(no directory link here: %s)\n", ec.message().c_str());
    }

    if (failures) return 1;
    std::printf("save history: ok\n");
    return 0;
}
