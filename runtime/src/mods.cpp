// Mods folder setup, data patches (mods\patches) and --list-files. See mods.h.
#include "mods.h"
#include "kernel.h"
#include "mod_patch_format.h"
#include "sound_mods.h"
#include "vfs.h"
#include "xex_loader.h"

#include <algorithm>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace
{
    std::mutex g_listMutex;
    FILE* g_listFile = nullptr;
    std::set<std::string> g_listed;

    std::string LowerPath(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return s;
    }

    std::vector<fs::path> TextFiles(const fs::path& dir)
    {
        std::vector<fs::path> out;
        std::error_code ec;
        for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
            if (it->is_regular_file(ec) && LowerPath(it->path().extension().string()) == ".txt")
                out.push_back(it->path());
        // Applied in name order, so "10_..." before "20_..." when two touch the same bytes.
        std::sort(out.begin(), out.end(), [](const fs::path& a, const fs::path& b) {
            return LowerPath(a.filename().string()) < LowerPath(b.filename().string());
        });
        return out;
    }

    // mods\patches: data changes written into the loaded executable image.
    void ApplyDataPatches(const fs::path& dir)
    {
        uint32_t imageStart = g_module.imageBase, imageEnd = g_module.imageBase + g_module.imageSize;
        uint32_t codeStart = uint32_t(PPC_CODE_BASE), codeEnd = uint32_t(PPC_CODE_BASE + PPC_CODE_SIZE);
        int applied = 0, refused = 0;
        for (auto& path : TextFiles(dir))
        {
            std::ifstream in(path, std::ios::binary);
            std::stringstream ss;
            ss << in.rdbuf();
            modpatch::File f = modpatch::Parse(ss.str());
            std::string label = path.filename().string() + (f.name.empty() ? "" : " (" + f.name + ")");
            std::string problem = f.error;
            for (auto& w : f.writes)
            {
                if (!problem.empty())
                    break;
                uint64_t end = uint64_t(w.address) + w.bytes.size();
                char where[96];
                snprintf(where, sizeof(where), "line %d (%08X): ", w.line, w.address);
                if (w.address < imageStart || end > imageEnd)
                    problem = std::string(where) + "outside the game's executable image - only its own data can be patched";
                else if (w.address < codeEnd && end > codeStart)
                    problem = std::string(where) + "this is game code, which runs as recompiled C++ and isn't read from memory - "
                                                   "put the file in mods\\code and run build.ps1 again";
                else if (!w.expect.empty() && memcmp(GuestToHost(w.address), w.expect.data(), w.expect.size()) != 0)
                {
                    std::vector<uint8_t> now(GuestToHost(w.address), GuestToHost(w.address) + w.expect.size());
                    problem = std::string(where) + "expected " + modpatch::Hex(w.expect) + " but found " + modpatch::Hex(now) +
                              " (made for another version, or another patch changed it first)";
                }
            }
            if (!problem.empty())
            {
                LOG("[mods] patch %s NOT applied: %s", label.c_str(), problem.c_str());
                refused++;
                continue;
            }
            for (auto& w : f.writes)
                memcpy(GuestToHost(w.address), w.bytes.data(), w.bytes.size());
            LOG("[mods] patch %s applied (%zu changes)", label.c_str(), f.writes.size());
            applied++;
        }
        if (applied || refused)
            LOG("[mods] %d patches applied, %d refused (mods\\patches)", applied, refused);
    }
}

namespace mods
{
    fs::path Root()
    {
#ifdef _WIN32
        wchar_t path[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        return fs::path(path).parent_path() / "mods";
#else
        std::error_code ec;
        return fs::current_path(ec) / "mods";
#endif
    }

    void Init(bool listFiles, bool recordSounds)
    {
        fs::path root = Root();
        std::error_code ec;
        for (const char* sub : { "textures", "files", "sounds", "patches", "code" })
            fs::create_directories(root / sub, ec);

        ApplyDataPatches(root / "patches");
        vfs::SetModFiles(root / "files");
        soundmods::Init(root / "sounds", root / "dump" / "sounds", recordSounds);

        if (listFiles)
        {
            std::lock_guard lock(g_listMutex);
            fs::path p = root / "opened_files.txt";
            g_listFile = fopen(p.string().c_str(), "w");
            if (g_listFile)
            {
                fprintf(g_listFile, "# Game files in the order the game first opened them this run (--list-files).\n"
                                    "# To replace one, put your version at the same path under mods\\files.\n");
                fflush(g_listFile);
                LOG("[mods] listing the game files opened in %s", p.string().c_str());
            }
        }
    }

    void NoteOpenedGameFile(const std::string& relativePath)
    {
        if (!g_listFile)
            return;
        std::lock_guard lock(g_listMutex);
        if (!g_listed.insert(LowerPath(relativePath)).second)
            return;
        fprintf(g_listFile, "%s\n", relativePath.c_str());
        fflush(g_listFile);
    }
}
