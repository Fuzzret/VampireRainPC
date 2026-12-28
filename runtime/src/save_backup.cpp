// Save backups (see save_backup.h).
#include "save_backup.h"
#include "kernel.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>

namespace saves
{
    namespace
    {
        namespace fs = std::filesystem;
        constexpr size_t kKeep = 10;
        constexpr uintmax_t kMaxBytes = 64u << 20; // saves are tiny; more isn't one

        fs::path g_dataDir;
        std::mutex g_pendingMutex;

        fs::path BackupDir() { return g_dataDir / "save_backups"; }
        fs::path PendingPath() { return BackupDir() / "next_start.txt"; }

        // The name of a backup: YYYYMMDD-HHMMSS. Nothing else is ever used as
        // a folder name.
        bool IsName(const std::string& s)
        {
            if (s.size() != 15 || s[8] != '-')
                return false;
            for (size_t i = 0; i < s.size(); i++)
                if (i != 8 && (s[i] < '0' || s[i] > '9'))
                    return false;
            return true;
        }

        // Every file under `dir`, as paths relative to it, in order.
        std::vector<fs::path> Files(const fs::path& dir, uintmax_t& bytes)
        {
            std::vector<fs::path> out;
            std::error_code ec;
            bytes = 0;
            for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
                if (it->is_regular_file(ec))
                {
                    bytes += it->file_size(ec);
                    out.push_back(it->path().lexically_relative(dir));
                }
            std::sort(out.begin(), out.end());
            return out;
        }

        bool SameFile(const fs::path& a, const fs::path& b)
        {
            std::ifstream x(a, std::ios::binary), y(b, std::ios::binary);
            using It = std::istreambuf_iterator<char>;
            return x && y && std::equal(It(x), It(), It(y), It());
        }

        // False if there are saves and no copy of them could be made. `keep`: a
        // backup that must not be cleared away now.
        bool BackUp(const std::string& keep)
        {
            const fs::path content = g_dataDir / "content", backups = BackupDir();
            std::error_code ec;
            uintmax_t bytes = 0, ignored = 0;
            const std::vector<fs::path> files = Files(content, bytes);
            if (files.empty())
                return true;
            if (bytes > kMaxBytes)
                return false;

            // Copies are named by date, so the last name is the newest.
            std::vector<fs::path> old;
            for (fs::directory_iterator it(backups, ec), end; !ec && it != end; it.increment(ec))
                if (it->is_directory(ec) && IsName(it->path().filename().string()))
                    old.push_back(it->path());
            std::sort(old.begin(), old.end());
            if (!old.empty() && Files(old.back(), ignored) == files &&
                std::all_of(files.begin(), files.end(), [&](const fs::path& f) { return SameFile(content / f, old.back() / f); }))
                return true;

            char stamp[32];
            time_t now = time(nullptr);
            do // the game can start twice in a second
                strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", localtime(&now));
            while (now++, fs::exists(backups / stamp, ec));
            const fs::path dest = backups / stamp, temp = backups / (std::string(stamp) + ".tmp");
            fs::remove_all(temp, ec);
            fs::create_directories(backups, ec);
            fs::copy(content, temp, fs::copy_options::recursive, ec);
            if (!ec)
                fs::rename(temp, dest, ec); // only a complete copy gets the real name
            if (ec)
            {
                LOG("[saves] couldn't back up the saves: %s", ec.message().c_str());
                fs::remove_all(temp, ec);
                return false;
            }
            LOG("[saves] backed up to save_backups/%s", stamp);
            for (size_t i = 0; old.size() + 1 - i > kKeep; i++)
                if (old[i].filename().string() != keep)
                    fs::remove_all(old[i], ec);
            return true;
        }

        // Puts a backup in the place of the saves. They are only moved aside
        // once the whole copy is there, and come back if anything fails.
        bool Restore(const std::string& name)
        {
            const fs::path from = BackupDir() / name, content = g_dataDir / "content";
            const fs::path temp = g_dataDir / "content.new", aside = g_dataDir / "content.old";
            std::error_code ec, ignored;
            if (!IsName(name) || !fs::is_directory(from, ec))
                return false;
            fs::remove_all(temp, ec);
            fs::copy(from, temp, fs::copy_options::recursive, ec);
            if (!ec && fs::exists(content, ignored))
            {
                fs::remove_all(aside, ec);
                if (!ec)
                    fs::rename(content, aside, ec);
            }
            if (!ec)
            {
                fs::rename(temp, content, ec);
                if (ec)
                    fs::rename(aside, content, ignored);
            }
            if (ec)
                LOG("[saves] restoring: %s", ec.message().c_str());
            fs::remove_all(temp, ignored);
            if (fs::exists(content, ignored))
                fs::remove_all(aside, ignored);
            return !ec;
        }

        // Opens every mission and trial. The save has a big-endian number for
        // each of the 56: -1 while it is closed, and 1 when it has been opened
        // (more once it was played).
        bool Unlock()
        {
            constexpr size_t kSaveSize = 4424, kFirst = 0x94, kCount = 56;
            const fs::path save = g_dataDir / "content" / "00000001" / "rain_ww" / "savegame.dat";
            std::vector<char> data;
            {
                std::ifstream f(save, std::ios::binary);
                data.assign(std::istreambuf_iterator<char>(f), {});
            }
            if (data.size() != kSaveSize)
                return false; // no save yet, or not the format we know
            for (int pass = 0; pass < 2; pass++) // check all of them, then change
                for (size_t i = 0; i < kCount; i++)
                {
                    uint32_t v;
                    memcpy(&v, &data[kFirst + i * 4], 4);
                    const int32_t state = int32_t(__builtin_bswap32(v));
                    if (state < -1 || state > 100)
                        return false;
                    if (pass && state == -1)
                    {
                        v = __builtin_bswap32(1u);
                        memcpy(&data[kFirst + i * 4], &v, 4);
                    }
                }
            const fs::path temp = save.string() + ".tmp";
            std::ofstream f(temp, std::ios::binary);
            f.write(data.data(), std::streamsize(data.size()));
            f.close();
            std::error_code ec;
            if (f)
                fs::rename(temp, save, ec);
            const bool ok = f && !ec;
            fs::remove(temp, ec);
            return ok;
        }
    }

    void Start(const fs::path& dataDir)
    {
        g_dataDir = dataDir;
        std::error_code ec;
        // A restore that was cut off between its two renames.
        const fs::path content = dataDir / "content", aside = dataDir / "content.old";
        if (!fs::exists(content, ec) && fs::is_directory(aside, ec))
            fs::rename(aside, content, ec);

        const Changes todo = Pending();
        const bool safe = BackUp(todo.restore);
        if (!todo.Any())
            return;
        // Once only, whether or not it works.
        fs::remove(PendingPath(), ec);
        if (ec || !safe)
        {
            LOG("[saves] the saves couldn't be copied first, so they were not changed");
            return;
        }
        if (!todo.restore.empty())
            LOG("[saves] %s backup %s", Restore(todo.restore) ? "went back to" : "couldn't go back to", todo.restore.c_str());
        if (todo.unlock)
            LOG("%s", Unlock() ? "[saves] every mission is open" : "[saves] couldn't open the missions: no save yet, or one in an unknown format");
    }

    std::vector<std::string> Backups()
    {
        std::vector<std::string> out;
        std::error_code ec;
        for (fs::directory_iterator it(BackupDir(), ec), end; !ec && it != end; it.increment(ec))
            if (std::string name = it->path().filename().string(); IsName(name) && it->is_directory(ec))
                out.push_back(name);
        std::sort(out.rbegin(), out.rend());
        return out;
    }

    Changes Pending()
    {
        std::lock_guard lock(g_pendingMutex);
        Changes c;
        std::ifstream f(PendingPath());
        for (std::string line; std::getline(f, line);)
            if (line == "unlock")
                c.unlock = true;
            else if (line.rfind("restore ", 0) == 0 && IsName(line.substr(8)))
                c.restore = line.substr(8);
        return c;
    }

    bool SetPending(const Changes& c)
    {
        std::lock_guard lock(g_pendingMutex);
        std::error_code ec;
        if (!c.Any())
        {
            fs::remove(PendingPath(), ec);
            return !ec;
        }
        fs::create_directories(BackupDir(), ec);
        std::ofstream f(PendingPath());
        if (!c.restore.empty())
            f << "restore " << c.restore << "\n";
        if (c.unlock)
            f << "unlock\n";
        f.close();
        return bool(f);
    }
}
