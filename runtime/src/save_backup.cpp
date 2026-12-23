// Save backups (see save_backup.h).
#include "save_backup.h"
#include "kernel.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iterator>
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
    }

    void BackUp(const fs::path& dataDir)
    {
        const fs::path content = dataDir / "content", backups = dataDir / "save_backups";
        std::error_code ec;
        uintmax_t bytes = 0, ignored = 0;
        const std::vector<fs::path> files = Files(content, bytes);
        if (files.empty() || bytes > kMaxBytes)
            return;

        // Copies are named by date, so the last name is the newest.
        std::vector<fs::path> old;
        for (fs::directory_iterator it(backups, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_directory(ec) && it->path().extension() != ".tmp")
                old.push_back(it->path());
        std::sort(old.begin(), old.end());
        if (!old.empty() && Files(old.back(), ignored) == files &&
            std::all_of(files.begin(), files.end(), [&](const fs::path& f) { return SameFile(content / f, old.back() / f); }))
            return;

        char stamp[32];
        time_t now = time(nullptr);
        strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", localtime(&now));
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
            return;
        }
        LOG("[saves] backed up to save_backups/%s", stamp);
        for (size_t i = 0; old.size() + 1 - i > kKeep; i++)
            fs::remove_all(old[i], ec);
    }
}
