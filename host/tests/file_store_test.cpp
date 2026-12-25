#include "qilin/host/file_store.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#endif
namespace fs = std::filesystem;
namespace io = qilin::host;
int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* label) { if (!ok) { ++failures; std::fprintf(stderr, "FAIL: %s\n", label); } };
    auto name = fs::path(u8"qilin_storage_保_é_");
    name += std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto dir = fs::temp_directory_path() / name;
    if (!fs::create_directory(dir)) return 1;
    const auto file = dir / fs::path(u8"card_保存.bin");
    std::string bytes = "unchanged";
    bool missing = false;
    check(!io::read_file(file, bytes, &missing) && missing && bytes == "unchanged", "missing read preserves the output");
    check(!io::read_file(dir, bytes, &missing) && !missing && bytes == "unchanged", "a directory is not a missing save");
    check(io::atomic_write(file, "one") && io::atomic_write(file, "two"), "replace an existing Unicode file");
    check(io::read_file(file, bytes) && bytes == "two", "read the replacement");
    {
        auto invalid_name = file.native();
        invalid_name.push_back(fs::path::value_type{});
        invalid_name += fs::path("suffix").native();
        const fs::path invalid(invalid_name);
        bytes = "unchanged";
        check(!io::read_file(invalid, bytes, &missing) && !missing && bytes == "unchanged",
              "an invalid native path cannot read the file named before its NUL");
        check(!io::atomic_write(invalid, "aliased") && io::read_file(file, bytes) && bytes == "two",
              "an invalid native destination cannot replace a valid file");
        check(!io::atomic_copy(invalid, file) && io::read_file(file, bytes) && bytes == "two",
              "an invalid native copy source cannot alias a valid file");
        check(!io::atomic_copy(file, invalid) && io::read_file(file, bytes) && bytes == "two",
              "an invalid native copy destination cannot alias a valid file");
        const uint8_t patch[] = {'X', 'X', 'X'};
        check(!io::write_range(invalid, patch, sizeof patch, 0, 1) &&
                  io::read_file(file, bytes) && bytes == "two",
              "an invalid native range path cannot alter the file named before its NUL");
    }
    check(!io::atomic_write(file, [](std::FILE* staged) {
              std::fputs("partial", staged);
              return false;
          }) && io::read_file(file, bytes) && bytes == "two", "a failed streaming encoder preserves the old file");
    check(!io::atomic_write(file, [](std::FILE* staged) {
              return std::fgetc(staged) == EOF;
          }) && io::read_file(file, bytes) && bytes == "two", "a stream error refuses publication even when the encoder reports success");
#ifdef _WIN32
    const HANDLE locked = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    check(locked != INVALID_HANDLE_VALUE, "lock fixture");
    if (locked != INVALID_HANDLE_VALUE) {
        check(!io::atomic_write(file, "blocked"), "a locked destination refuses replacement");
        CloseHandle(locked);
        check(io::read_file(file, bytes) && bytes == "two", "locked replacement preserves original bytes");
    }
    {
        // A save held without sharing (a virus scanner, a cloud folder's upload): there, so waited for, and never
        // taken for a missing one.
        const auto held_file = dir / "held-card.bin";
        check(io::atomic_write(held_file, "the save"), "held file fixture contents");
        const auto hold = [&] { return CreateFileW(held_file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr); };
        const auto for_a_moment = [&](auto&& use) {
            const HANDLE holder = hold();
            check(holder != INVALID_HANDLE_VALUE, "held file fixture handle");
            std::thread release([&] {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                if (holder != INVALID_HANDLE_VALUE) CloseHandle(holder);
            });
            use();
            release.join();
        };
        for_a_moment([&] {
            bytes.clear();
            check(io::read_file(held_file, bytes, &missing) && !missing && bytes == "the save", "a save held for a moment is read");
        });
        for_a_moment([&] {
            check(io::atomic_copy(held_file, dir / "held-copy.bin") && io::read_file(dir / "held-copy.bin", bytes) && bytes == "the save",
                  "a save held for a moment is copied");
        });
        const HANDLE holder = hold();
        bytes = "unchanged";
        const auto start = std::chrono::steady_clock::now();
        check(!io::read_file(held_file, bytes, &missing) && !missing && bytes == "unchanged", "a save held for good is there, but not read");
        const auto waited = std::chrono::steady_clock::now() - start;
        check(waited >= io::kHeldWait && waited < io::kHeldWait * 5, "and the wait for it ends");
        if (holder != INVALID_HANDLE_VALUE) CloseHandle(holder);
        bool held = true;
        check(!io::retry_while_held(dir / "none.bin", [] { return false; }, io::kHeldWait, &held) && !held, "a file that isn't there isn't held");
    }
    const auto briefly_locked = dir / "briefly-locked.bin";
    check(io::atomic_write(briefly_locked, "before"), "brief lock fixture contents");
    const HANDLE reader = CreateFileW(briefly_locked.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                      nullptr, OPEN_EXISTING, 0, nullptr);
    check(reader != INVALID_HANDLE_VALUE, "brief lock fixture handle");
    if (reader != INVALID_HANDLE_VALUE) {
        std::atomic<bool> staged{false};
        std::thread release([&] {
            while (!staged) std::this_thread::yield();
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            CloseHandle(reader);
        });
        const bool written = io::atomic_write(briefly_locked, [&](std::FILE* out) {
            const bool ok = std::fputs("after", out) >= 0;
            staged = true;
            return ok;
        });
        staged = true;
        release.join();
        check(written && io::read_file(briefly_locked, bytes) && bytes == "after",
              "a completed save survives a temporary reader on Windows");
    }
    const auto staged_file = dir / "first-save.stage";
    const auto first_save = dir / "first-save.bin";
    check(io::atomic_write(staged_file, "first save"), "new save lock fixture contents");
    const HANDLE staged_reader = CreateFileW(staged_file.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                            nullptr, OPEN_EXISTING, 0, nullptr);
    check(staged_reader != INVALID_HANDLE_VALUE, "new save lock fixture handle");
    if (staged_reader != INVALID_HANDLE_VALUE) {
        std::thread release([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            CloseHandle(staged_reader);
        });
        const bool written = io::atomic_replace_staged(staged_file, first_save);
        release.join();
        check(written && !fs::exists(staged_file) && io::read_file(first_save, bytes) && bytes == "first save",
              "a first save survives a temporary reader on its staging file");
    }
#endif
    bytes = "preserved";
    check(!io::read_file(file, bytes, &missing, 2) && !missing && bytes == "preserved", "oversized image refused before reading");
    check(io::read_file(file, bytes, &missing, 3) && !missing && bytes == "two", "an image of exactly the limit is read");
    auto legacy = file; legacy += ".tmp";
    check(io::atomic_write(legacy, "unrelated"), "stale temporary fixture");
    check(io::atomic_write(file, "three") && io::read_file(legacy, bytes) && bytes == "unrelated", "do not clobber another temporary file");
    std::string pattern(2 * 65536 + 17, '\0');
    for (size_t i = 0; i < pattern.size(); ++i) pattern[i] = static_cast<char>(i % 251);
    const auto copy = dir / "copy.bin";
    check(io::atomic_write(file, pattern) && io::atomic_copy(file, copy), "stream a copy over multiple chunks");
    check(io::read_file(copy, bytes) && bytes == pattern, "copy retains binary bytes");
    check(io::atomic_copy(copy, copy) && io::read_file(copy, bytes) && bytes == pattern, "copy to self");
    check(!io::atomic_copy(dir / "missing", copy) && io::read_file(copy, bytes) && bytes == pattern, "failed copy keeps destination");
    const auto blocked = dir / "blocked";
    fs::create_directory(blocked);
    check(!io::atomic_write(blocked, "no") && fs::is_directory(blocked), "failed replacement keeps its destination");
    std::vector<uint8_t> image(131072, 0x12);
    const auto card = dir / "memory_card_a1.bin";
    check(io::write_range(card, image.data(), image.size(), 128, 128), "a new VMU file gets the complete image");
    std::fill_n(image.begin() + 128, 128, uint8_t{0xAB});
    check(io::write_range(card, image.data(), image.size(), 128, 128), "a small VMU packet is written");
    check(io::read_file(card, bytes) && bytes.size() == image.size() &&
          std::equal(image.begin(), image.end(), bytes.begin(), [](uint8_t a, char b) { return a == static_cast<uint8_t>(b); }), "packet leaves surrounding card data unchanged");
    check(!io::write_range(card, image.data(), image.size(), image.size() - 1, 2), "invalid packet range rejected");
    check(!io::write_range(card, nullptr, image.size(), 0, 128), "a missing VMU image buffer is rejected");
    check(io::atomic_write(card, "short") && !io::write_range(card, image.data(), image.size(), 0, 128) &&
          io::read_file(card, bytes) && bytes == "short", "a malformed existing card is not overwritten");
    check(!io::write_range(blocked, image.data(), image.size(), 0, 128) && fs::is_directory(blocked), "an unopenable existing card is not truncated");
#ifdef _WIN32
    {
        // A card deleted while something still holds it open (delete pending)
        // can't be opened or even queried until that handle closes: waited out.
        const auto pending = dir / "pending-card.bin";
        check(io::atomic_write(pending, "old"), "delete-pending fixture contents");
        const HANDLE holder = CreateFileW(pending.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                          nullptr, OPEN_EXISTING, 0, nullptr);
        FILE_DISPOSITION_INFO dispose{TRUE};
        check(holder != INVALID_HANDLE_VALUE && SetFileInformationByHandle(holder, FileDispositionInfo, &dispose, sizeof dispose),
              "delete-pending fixture");
        if (holder != INVALID_HANDLE_VALUE) {
            std::thread release([&] {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                CloseHandle(holder);
            });
            const bool written = io::write_range(pending, image.data(), image.size(), 0, 128);
            release.join();
            check(written && io::read_file(pending, bytes) && bytes.size() == image.size(), "a card being deleted is waited out and made anew");
        }
    }
#endif
    {
        auto first = image;
        auto second = image;
        first[0] = 0xa1;
        second[1] = 0xb2;
        for (int i = 0; i < 12; ++i) {
            const auto new_card = dir / ("racing-card-" + std::to_string(i));
            std::atomic<bool> ready{false}, go{false};
            bool first_ok = false;
            std::thread writer([&] {
                ready = true;
                while (!go) std::this_thread::yield();
                first_ok = io::write_range(new_card, first.data(), first.size(), 0, 1);
            });
            while (!ready) std::this_thread::yield();
            go = true;
            const bool second_ok = io::write_range(new_card, second.data(), second.size(), 1, 1);
            writer.join();
            check(first_ok && second_ok && io::read_file(new_card, bytes) && bytes.size() == image.size() &&
                  static_cast<uint8_t>(bytes[0]) == 0xa1 && static_cast<uint8_t>(bytes[1]) == 0xb2,
                  "concurrent creation retains both packet updates");
        }
    }
    {
        const auto large = dir / "sparse-card.bin";
        constexpr size_t large_size = (size_t{2} << 30) + 128;
#ifdef _WIN32
        const HANDLE sparse = CreateFileW(large.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (sparse != INVALID_HANDLE_VALUE) {
            DWORD transferred = 0;
            if (DeviceIoControl(sparse, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &transferred, nullptr)) {
                LARGE_INTEGER end{};
                end.QuadPart = large_size;
                check(SetFilePointerEx(sparse, end, nullptr, FILE_BEGIN) && SetEndOfFile(sparse), "create large sparse fixture");
            }
            CloseHandle(sparse);
        }
#else
        std::ofstream(large, std::ios::binary).close();
        fs::resize_file(large, large_size);
#endif
        if (fs::exists(large) && fs::file_size(large) == large_size)
            check(io::write_range(large, image.data(), large_size, large_size, 0), "verify a large file length without narrowing");
    }
    check(io::atomic_write(copy, "") && io::read_file(copy, bytes) && bytes.empty(), "empty files");
    {
        // A save or a settings file copied from a disc or an archive can keep a read-only mark:
        // written all the same (on Windows every later write of it failed).
        const auto marked = dir / "read-only.bin", staged = dir / "staged.bin";
        const auto mark = [&] {
            fs::permissions(marked, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
        };
        check(io::atomic_write(marked, "old"), "a file to mark");
        mark();
        check(io::atomic_write(marked, "new") && io::read_file(marked, bytes) && bytes == "new", "a read-only file is replaced");
        check(io::atomic_write(staged, "staged"), "a staged file");
        mark();
        check(io::atomic_replace_staged(staged, marked) && io::read_file(marked, bytes) && bytes == "staged", "by a staged one too");
#ifdef _WIN32
        mark();
        const uint8_t whole[6] = {'S', 't', 'a', 'g', 'e', 'd'};
        check(io::write_range(marked, whole, sizeof whole, 0, 1) && io::read_file(marked, bytes) && bytes == "Staged", "and written in place");
        mark();
        check(!io::atomic_create(marked, [](std::FILE*) { return true; }) && (GetFileAttributesW(marked.c_str()) & FILE_ATTRIBUTE_READONLY),
              "a file that must not be replaced keeps its mark");
        fs::permissions(marked, fs::perms::owner_write, fs::perm_options::add);
#endif
        fs::remove(marked);
    }
    {
        auto parent = dir;
#ifdef _WIN32
        const auto native = parent.native();
        if (!native.starts_with(L"\\\\?\\"))
            parent = native.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + native.substr(2) : L"\\\\?\\" + native;
#endif
        const auto long_name = parent / (std::string(250, 'w') + ".bin");
        check(io::atomic_write(long_name, "long name") && io::read_file(long_name, bytes) && bytes == "long name",
              "valid long file names do not make the staging name too long");
        fs::remove(long_name);
    }
    for (const auto& entry : fs::directory_iterator(dir)) check(entry.path() == legacy || entry.path().filename().u8string().find(u8".tmp.") == std::u8string::npos, "temporary files cleaned up");
    fs::remove_all(dir);
    std::printf("file_store_test: %s\n", failures ? "FAILED" : "passed");
    return failures != 0;
}
