// Unpacks Xbox 360 content packages (STFS; see dlc.h).
//
// A package is a header (metadata) followed by 4 KB blocks. Vampire Rain's
// are a few dozen blocks each, so only the simple layout is read: the
// Marketplace ("read-only") form with a single hash table, which covers up to
// 170 blocks and holds each block's successor.

#include "dlc.h"
#include "kernel.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace
{
    constexpr uint32_t kTitleId = 0x434107D3;
    constexpr uint32_t kMarketplaceContent = 0x00000002;
    constexpr size_t kBlock = 0x1000;
    constexpr uint32_t kBlocksPerTable = 0xAA;
    constexpr size_t kMaxHeader = 0x10000;
    constexpr size_t kMaxPackage = kMaxHeader + (kBlocksPerTable + 1) * kBlock;
    constexpr size_t kDisplayName = 0x411, kDisplayNameSize = 0x100; // big-endian UTF-16, English

    uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
    uint32_t Be24(const uint8_t* p) { return uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2]; }
    uint32_t Le24(const uint8_t* p) { return uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0]; }

    // Names come from the file, so only plain ones are used as host paths.
    bool SafeName(const std::string& name)
    {
        if (name.empty() || name.size() > 42 || name.front() == '.' || name.back() == '.' || name.back() == ' ')
            return false;
        for (char c : name)
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '.' || c == '_' || c == '-'))
                return false;
        return true;
    }

    struct Package
    {
        std::vector<uint8_t> data;
        size_t base = 0; // offset of the hash table; block 0 follows it

        // Reads `size` bytes from the chain starting at `block`.
        bool Read(uint32_t block, size_t size, bool consecutive, std::vector<uint8_t>& out) const
        {
            out.clear();
            if (size > kBlocksPerTable * kBlock)
                return false;
            while (out.size() < size)
            {
                if (block >= kBlocksPerTable)
                    return false;
                const size_t at = base + (block + 1) * kBlock;
                const size_t n = std::min(kBlock, size - out.size());
                if (at + n > data.size())
                    return false;
                out.insert(out.end(), data.begin() + at, data.begin() + at + n);
                block = consecutive ? block + 1 : Be24(&data[base + block * 0x18 + 0x15]);
            }
            return true;
        }
    };

    // False (with a reason in `why`) if the file isn't a package this can use.
    bool Open(const fs::path& file, Package& p, const char*& why)
    {
        std::error_code ec;
        const uintmax_t size = fs::file_size(file, ec);
        std::ifstream in(file, std::ios::binary);
        char magic[4] = {};
        if (ec || !in.read(magic, 4) || (memcmp(magic, "LIVE", 4) && memcmp(magic, "PIRS", 4) && memcmp(magic, "CON ", 4)))
            return why = "not an Xbox 360 content package", false;
        if (size > kMaxPackage || size < 0x971A)
            return why = "not a Vampire Rain download (size)", false;
        p.data.resize(size_t(size));
        in.seekg(0);
        if (!in.read(reinterpret_cast<char*>(p.data.data()), std::streamsize(size)))
            return why = "could not be read", false;
        if (Be32(&p.data[0x360]) != kTitleId || Be32(&p.data[0x344]) != kMarketplaceContent)
            return why = "not a Vampire Rain download", false;
        const size_t header = Be32(&p.data[0x340]);
        if (!(p.data[0x37B] & 1) || header > kMaxHeader)
            return why = "package layout not supported", false;
        p.base = (header + kBlock - 1) & ~(kBlock - 1);
        if (p.base + kBlock > p.data.size())
            return why = "file is cut short", false;
        return true;
    }

    bool Unpack(const Package& p, const fs::path& dir)
    {
        // The file table: 0x40-byte entries. Block numbers here are little-endian.
        const uint32_t tableBlocks = p.data[0x37C] | p.data[0x37D] << 8;
        std::vector<uint8_t> table, contents;
        if (!tableBlocks || !p.Read(Le24(&p.data[0x37E]), tableBlocks * kBlock, false, table))
            return false;
        for (size_t at = 0; at + 0x40 <= table.size(); at += 0x40)
        {
            const uint8_t* e = &table[at];
            const uint8_t flags = e[0x28];
            const size_t length = flags & 0x3F;
            if (!length)
                break;
            const std::string name(reinterpret_cast<const char*>(e), std::min<size_t>(length, 40));
            // Vampire Rain's packages hold files only, all at the top level.
            if ((flags & 0x80) || e[0x32] != 0xFF || e[0x33] != 0xFF || !SafeName(name))
                return false;
            if (!p.Read(Le24(e + 0x2F), Be32(e + 0x34), flags & 0x40, contents))
                return false;
            std::ofstream out(dir / name, std::ios::binary);
            out.write(reinterpret_cast<const char*>(contents.data()), std::streamsize(contents.size()));
            out.close();
            if (!out)
                return false;
        }
        return true;
    }
}

namespace dlc
{
    void Install(const fs::path& packageDir, const fs::path& dataDir)
    {
        std::error_code ec;
        const fs::path content = dataDir / "content" / "00000002";
        const fs::path temp = dataDir / "dlc.tmp";
        // Subfolders are searched too: a copy of a console's Content folder works.
        for (fs::recursive_directory_iterator it(packageDir, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec))
        {
            std::error_code fileEc;
            if (!it->is_regular_file(fileEc))
                continue;
            const std::u8string utf8 = it->path().filename().u8string();
            const std::string name(utf8.begin(), utf8.end());
            Package p;
            const char* why = "file name has unusual characters";
            if (!SafeName(name) || !Open(it->path(), p, why))
            {
                LOG("[dlc] %s skipped: %s", name.c_str(), why);
                continue;
            }
            const fs::path dir = content / name;
            if (fs::is_directory(dir, fileEc))
                continue; // already installed

            // Unpack aside and rename, so a failure leaves nothing half done.
            fs::remove_all(temp, fileEc);
            fs::create_directories(temp, fileEc);
            fs::create_directories(content, fileEc);
            bool ok = Unpack(p, temp);
            if (ok)
            {
                std::ofstream title(content / (name + ".title"), std::ios::binary);
                title.write(reinterpret_cast<const char*>(&p.data[kDisplayName]), kDisplayNameSize);
                title.close();
                ok = bool(title);
            }
            if (ok)
            {
                fs::rename(temp, dir, fileEc);
                ok = !fileEc;
            }
            fs::remove_all(temp, fileEc);
            LOG("[dlc] %s %s", name.c_str(), ok ? "installed" : "could not be unpacked (damaged, or the disk is full)");
        }
    }
}
