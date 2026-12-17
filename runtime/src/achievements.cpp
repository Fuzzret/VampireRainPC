// Achievements (see achievements.h).
#include "achievements.h"

#include "kernel.h"
#include "xex_loader.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>

namespace achievements
{
    namespace
    {
        // ---- XDBF (big-endian) ----
        uint16_t Be16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }
        uint32_t Be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
        uint64_t Be64(const uint8_t* p) { return (uint64_t(Be32(p)) << 32) | Be32(p + 4); }

        constexpr uint32_t Fourcc(const char (&s)[5])
        {
            return (uint32_t(uint8_t(s[0])) << 24) | (uint32_t(uint8_t(s[1])) << 16) | (uint32_t(uint8_t(s[2])) << 8) | uint8_t(s[3]);
        }
        constexpr uint16_t kSectionMetadata = 1, kSectionImage = 2, kSectionStrings = 3;
        constexpr uint64_t kIdTitleName = 0x8000;
        constexpr uint32_t kLanguageEnglish = 1;
        // XACHIEVEMENT_DETAILS_SHOWUNACHIEVED: shown while locked; secret otherwise.
        constexpr uint32_t kFlagShowUnachieved = 0x8;

        struct Entry
        {
            const uint8_t* data = nullptr;
            uint32_t size = 0;
        };

        // Header (24 bytes): magic, version, entry slots, entries used, free
        // slots, free used. Entries (18 bytes): section, id, offset, size;
        // offsets count from after the entry and free tables.
        struct Xdbf
        {
            const uint8_t* base = nullptr;
            size_t size = 0;
            std::map<std::pair<uint16_t, uint64_t>, Entry> entries;

            bool Open(const uint8_t* d, size_t n)
            {
                if (n < 24 || Be32(d) != Fourcc("XDBF"))
                    return false;
                uint64_t slots = Be32(d + 8), used = Be32(d + 12), freeSlots = Be32(d + 16);
                uint64_t content = 24 + slots * 18 + freeSlots * 8;
                if (used > slots || content > n)
                    return false;
                for (uint64_t i = 0; i < used; i++)
                {
                    const uint8_t* e = d + 24 + i * 18;
                    uint64_t off = content + Be32(e + 10), len = Be32(e + 14);
                    if (off + len > n)
                        continue;
                    entries[{ Be16(e), Be64(e + 2) }] = { d + off, uint32_t(len) };
                }
                base = d;
                size = n;
                return true;
            }
            Entry Find(uint16_t section, uint64_t id) const
            {
                auto it = entries.find({ section, id });
                return it == entries.end() ? Entry{} : it->second;
            }
        };

        // XSTR: magic, version, size, u16 count, then { u16 id, u16 length, UTF-8 }.
        std::map<uint16_t, std::string> ReadStrings(const Entry& e)
        {
            std::map<uint16_t, std::string> out;
            if (e.size < 14 || Be32(e.data) != Fourcc("XSTR"))
                return out;
            uint32_t count = Be16(e.data + 12), pos = 14;
            for (uint32_t i = 0; i < count && pos + 4 <= e.size; i++)
            {
                uint16_t id = Be16(e.data + pos), len = Be16(e.data + pos + 2);
                pos += 4;
                if (pos + len > e.size)
                    break;
                out[id].assign(reinterpret_cast<const char*>(e.data + pos), len);
                pos += len;
            }
            return out;
        }

        // ---- State ----
        std::mutex g_mutex;
        Spa g_spa;                          // from the game files (fixed after Init)
        std::map<uint16_t, int64_t> g_unlocked; // id -> time
        std::deque<uint16_t> g_toasts;
        std::atomic<bool> g_toastWaiting{ false };
        std::string g_path;

        Info Describe(uint16_t id)
        {
            for (const Info& a : g_spa.list)
                if (a.id == id)
                {
                    Info out = a;
                    auto it = g_unlocked.find(id);
                    out.unlocked = it != g_unlocked.end();
                    out.unlockedAt = out.unlocked ? it->second : 0;
                    return out;
                }
            Info out;
            out.id = id;
            auto it = g_unlocked.find(id);
            out.unlocked = it != g_unlocked.end();
            out.unlockedAt = out.unlocked ? it->second : 0;
            return out;
        }

        // achievements.txt: one "id time" line per unlock.
        void Load()
        {
            FILE* f = fopen(g_path.c_str(), "r");
            if (!f)
                return;
            char line[128];
            while (fgets(line, sizeof(line), f))
            {
                unsigned id = 0;
                long long t = 0;
                if (line[0] == '#' || sscanf(line, "%u %lld", &id, &t) < 1 || id > 0xFFFF)
                    continue;
                g_unlocked.emplace(uint16_t(id), int64_t(t));
            }
            fclose(f);
        }

        void Save()
        {
            std::string tmp = g_path + ".tmp";
            FILE* f = fopen(tmp.c_str(), "w");
            if (!f)
            {
                LOG("[achievements] cannot write %s", tmp.c_str());
                return;
            }
            fprintf(f, "# Vampire Rain achievements earned on this PC: id, then time (seconds since 1970, UTC)\n");
            for (auto& [id, t] : g_unlocked)
                fprintf(f, "%u %lld\n", unsigned(id), (long long)t);
            bool ok = fflush(f) == 0;
            ok = fclose(f) == 0 && ok;
            std::error_code ec;
            if (ok)
                std::filesystem::rename(tmp, g_path, ec);
            if (!ok || ec)
                LOG("[achievements] could not save %s", g_path.c_str());
        }

        // The title resource inside the loaded XEX: the resource-info header
        // (0x2FF) lists { char name[8], be32 address, be32 size }; the
        // title's is named after its title id and starts with "XDBF".
        bool FindTitleResource(const uint8_t*& data, size_t& size)
        {
            uint32_t info = XexHeaderField(0x000002FF);
            if (!info)
                return false;
            uint32_t total = Load32(info);
            uint32_t titleId = 0;
            if (uint32_t exec = XexHeaderField(0x00040006))
                titleId = Load32(exec + 0x0C);
            char want[9];
            snprintf(want, sizeof(want), "%08X", titleId);
            const uint8_t* fallback = nullptr;
            size_t fallbackSize = 0;
            for (uint32_t off = 4; off + 16 <= total; off += 16)
            {
                char name[9] = {};
                memcpy(name, GuestToHost(info + off), 8);
                uint32_t addr = Load32(info + off + 8), len = Load32(info + off + 12);
                if (addr < g_module.imageBase || uint64_t(addr) + len > uint64_t(g_module.imageBase) + g_module.imageSize || len < 24)
                    continue;
                const uint8_t* p = GuestToHost(addr);
                if (Be32(p) != Fourcc("XDBF"))
                    continue;
                if (strcasecmp(name, want) == 0)
                {
                    data = p;
                    size = len;
                    return true;
                }
                if (!fallback)
                {
                    fallback = p;
                    fallbackSize = len;
                }
            }
            data = fallback;
            size = fallbackSize;
            return fallback != nullptr;
        }
    }

    bool ParseSpa(const uint8_t* data, size_t size, Spa& out)
    {
        Xdbf x;
        if (!data || !x.Open(data, size))
            return false;
        out = Spa{};

        // Strings: English if the game has it, else its default language.
        uint32_t language = kLanguageEnglish;
        if (!x.Find(kSectionStrings, language).data)
        {
            Entry xstc = x.Find(kSectionMetadata, Fourcc("XSTC"));
            if (xstc.size >= 16 && Be32(xstc.data) == Fourcc("XSTC"))
                language = Be32(xstc.data + 12);
            if (!x.Find(kSectionStrings, language).data)
                for (auto& [key, e] : x.entries)
                    if (key.first == kSectionStrings)
                    {
                        language = uint32_t(key.second);
                        break;
                    }
        }
        auto strings = ReadStrings(x.Find(kSectionStrings, language));
        auto text = [&](uint16_t id) {
            auto it = strings.find(id);
            return it == strings.end() ? std::string() : it->second;
        };
        out.title = text(uint16_t(kIdTitleName));

        // XACH: magic, version, size, u16 count, then 0x24-byte entries:
        // id, name, description, locked description (string ids), image id,
        // gamerscore, ?, flags, 16 unknown bytes.
        Entry xach = x.Find(kSectionMetadata, Fourcc("XACH"));
        if (xach.size >= 14 && Be32(xach.data) == Fourcc("XACH"))
        {
            uint32_t count = Be16(xach.data + 12);
            for (uint32_t i = 0; i < count && 14 + (i + 1) * 0x24 <= xach.size; i++)
            {
                const uint8_t* e = xach.data + 14 + i * 0x24;
                Info a;
                a.id = Be16(e);
                a.name = text(Be16(e + 2));
                a.description = text(Be16(e + 4));
                a.howTo = text(Be16(e + 6));
                a.imageId = Be32(e + 8);
                a.gamerscore = Be16(e + 12);
                a.secret = (Be32(e + 16) & kFlagShowUnachieved) == 0;
                out.list.push_back(std::move(a));
            }
        }

        std::set<uint32_t> wanted;
        for (const Info& a : out.list)
            if (a.imageId)
                wanted.insert(a.imageId);
        for (uint32_t id : wanted)
        {
            Entry img = x.Find(kSectionImage, id);
            if (img.size >= 8 && memcmp(img.data, "\x89PNG", 4) == 0)
                out.images.emplace_back(id, std::vector<uint8_t>(img.data, img.data + img.size));
        }
        return true;
    }

    void Init(const std::string& dataDir)
    {
        std::lock_guard lock(g_mutex);
        g_path = (std::filesystem::path(dataDir) / "achievements.txt").string();
        const uint8_t* data = nullptr;
        size_t size = 0;
        if (FindTitleResource(data, size) && ParseSpa(data, size, g_spa))
        {
            uint32_t score = 0;
            for (const Info& a : g_spa.list)
                score += a.gamerscore;
            LOG("[achievements] %s: %zu achievements (%u gamerscore), %zu pictures", g_spa.title.empty() ? "title" : g_spa.title.c_str(),
                g_spa.list.size(), score, g_spa.images.size());
        }
        else
            LOG("[achievements] no achievement list in the executable; unlocks are still saved, by number");
        Load();
        if (!g_unlocked.empty())
            LOG("[achievements] %zu unlocked so far (%s)", g_unlocked.size(), g_path.c_str());
    }

    void Unlock(uint32_t id)
    {
        if (id > 0xFFFF)
        {
            LOG("[achievements] ignoring achievement id %u", id);
            return;
        }
        std::lock_guard lock(g_mutex);
        if (!g_unlocked.emplace(uint16_t(id), int64_t(std::time(nullptr))).second)
            return;
        Info a = Describe(uint16_t(id));
        LOG("[achievements] unlocked %u: %s (%u G)", id, a.name.empty() ? "?" : a.name.c_str(), unsigned(a.gamerscore));
        Save();
        g_toasts.push_back(uint16_t(id));
        g_toastWaiting = true;
    }

    std::vector<Info> List()
    {
        std::lock_guard lock(g_mutex);
        std::vector<Info> out;
        std::set<uint16_t> listed;
        for (const Info& a : g_spa.list)
        {
            out.push_back(Describe(a.id));
            listed.insert(a.id);
        }
        for (auto& [id, t] : g_unlocked)
            if (!listed.count(id))
                out.push_back(Describe(id));
        return out;
    }

    Totals GetTotals()
    {
        Totals t;
        for (const Info& a : List())
        {
            t.count++;
            t.maxGamerscore += a.gamerscore;
            if (a.unlocked)
            {
                t.unlocked++;
                t.gamerscore += a.gamerscore;
            }
        }
        return t;
    }

    bool ToastWaiting() { return g_toastWaiting; }

    bool NextToast(Info& out)
    {
        std::lock_guard lock(g_mutex);
        if (g_toasts.empty())
            return false;
        out = Describe(g_toasts.front());
        g_toasts.pop_front();
        g_toastWaiting = !g_toasts.empty();
        return true;
    }

    const std::vector<uint8_t>* Image(uint32_t imageId)
    {
        for (auto& [id, png] : g_spa.images)
            if (id == imageId)
                return &png;
        return nullptr;
    }

    std::vector<uint32_t> ImageIds()
    {
        std::vector<uint32_t> out;
        for (auto& [id, png] : g_spa.images)
            out.push_back(id);
        return out;
    }
}
