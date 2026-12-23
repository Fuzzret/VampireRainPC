// Problem reports (see report.h).
#include "report.h"

#ifndef _WIN32

namespace report
{
    std::string Save() { return {}; }
}

#else

#include "kernel.h"
#include "net_tunnel.h"
#include "settings.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

namespace report
{
    namespace
    {
        namespace fs = std::filesystem;

        void ReplaceAll(std::string& text, const std::string& what, const char* with)
        {
            if (what.size() < 3) // too short to blank out without wrecking the log
                return;
            auto lower = [](std::string s) {
                for (char& c : s)
                    c = char(std::tolower(uint8_t(c)));
                return s;
            };
            const std::string needle = lower(what);
            std::string hay = lower(text);
            for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + strlen(with)))
            {
                text.replace(at, what.size(), with);
                hay.replace(at, what.size(), with);
            }
        }

        // Internet addresses other than this PC's and the local network's.
        void BlankPublicAddresses(std::string& text)
        {
            auto digit = [&](size_t i) { return i < text.size() && std::isdigit(uint8_t(text[i])); };
            for (size_t i = 0; i < text.size(); i++)
            {
                if (!digit(i) || (i && (digit(i - 1) || text[i - 1] == '.')))
                    continue;
                unsigned part[4];
                size_t end = i;
                int n = 0;
                for (; n < 4 && digit(end); n++)
                {
                    unsigned v = 0;
                    for (int d = 0; d < 3 && digit(end); d++)
                        v = v * 10 + unsigned(text[end++] - '0');
                    part[n] = v;
                    if (v > 255 || digit(end) || (n < 3 && (end >= text.size() || text[end++] != '.')))
                        break;
                }
                if (n < 4 || (end + 1 < text.size() && text[end] == '.' && digit(end + 1)))
                    continue;
                bool local = part[0] == 0 || part[0] == 10 || part[0] == 127 || part[0] == 255 || (part[0] == 192 && part[1] == 168) ||
                             (part[0] == 172 && part[1] >= 16 && part[1] < 32) || (part[0] == 169 && part[1] == 254);
                if (!local)
                    text.replace(i, end - i, "x.x.x.x");
            }
        }

        std::string Blanked(std::string text)
        {
            const settings::Settings& st = settings::Get();
            if (const wchar_t* home = _wgetenv(L"USERPROFILE"))
            {
                std::u8string u = fs::path(home).u8string();
                std::string path(u.begin(), u.end());
                ReplaceAll(text, path, "%USERPROFILE%");
                for (char& c : path)
                    if (c == '\\')
                        c = '/';
                ReplaceAll(text, path, "%USERPROFILE%");
            }
            ReplaceAll(text, st.internetPassword, "(password)");
            // The log names each address in the list on its own, and a host
            // name might not look like an address.
            for (const std::string& a : tunnel::SplitAddressList(st.joinAddress))
            {
                ReplaceAll(text, a, "(join address)");
                ReplaceAll(text, a.substr(0, a.rfind(':')), "(join address)");
            }
            if (st.playerName != "Player")
                ReplaceAll(text, st.playerName, "(player name)");
            BlankPublicAddresses(text);
            return text;
        }

        bool CopyBlanked(const fs::path& from, const fs::path& to)
        {
            std::ifstream in(from, std::ios::binary);
            if (!in)
                return false;
            std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            // settings.ini holds the values themselves, even short ones.
            if (from.filename() == L"settings.ini")
                for (const char* key : { "internet_password", "join_address", "player_name" })
                {
                    size_t at = text.find(std::string("\n") + key + " = ");
                    if (at != std::string::npos)
                    {
                        at = text.find('=', at) + 2;
                        size_t end = text.find_first_of("\r\n", at);
                        if (end != at)
                            text.replace(at, (end == std::string::npos ? text.size() : end) - at, "(removed)");
                    }
                }
            std::ofstream out(to, std::ios::binary | std::ios::trunc);
            out << Blanked(std::move(text));
            return bool(out);
        }
    }

    std::string Save()
    {
        std::error_code ec;
        const fs::path dir = fs::current_path(ec), temp = dir / L"report.tmp";
        fs::remove_all(temp, ec);
        if (!fs::create_directory(temp, ec))
            return {};
        fflush(stdout);
        const fs::path log = LogFilePath();
        fs::path previous = log;
        previous.replace_extension(L".prev.log");
        std::vector<std::wstring> names;
        for (const fs::path& from : { log, previous, fs::path(settings::FilePath()) })
            if (CopyBlanked(from, temp / from.filename()))
                names.push_back(from.filename().wstring());

        char stamp[32];
        time_t now = time(nullptr);
        strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", localtime(&now));
        const std::string folder = std::string("problem-report-") + stamp, zip = folder + ".zip";
        std::string saved;
        if (!names.empty())
        {
            // Windows' own tar writes zips. Run inside the temporary folder,
            // with plain names, so any game folder works.
            wchar_t system[MAX_PATH] = {};
            GetSystemDirectoryW(system, MAX_PATH);
            std::wstring tar = std::wstring(system) + L"\\tar.exe",
                         cmd = L"\"" + tar + L"\" -a -cf " + std::wstring(zip.begin(), zip.end());
            for (const std::wstring& n : names)
                cmd += L" \"" + n + L"\"";
            STARTUPINFOW si = { sizeof(si) };
            PROCESS_INFORMATION pi = {};
            if (CreateProcessW(tar.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, temp.c_str(), &si, &pi))
            {
                DWORD code = 1;
                if (WaitForSingleObject(pi.hProcess, 20000) == WAIT_OBJECT_0)
                    GetExitCodeProcess(pi.hProcess, &code);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                if (code == 0)
                {
                    fs::rename(temp / zip, dir / zip, ec);
                    if (!ec)
                        saved = zip;
                }
            }
        }
        if (saved.empty() && !names.empty())
        {
            // No tar.exe (under Wine, say): leave the files in a folder.
            fs::remove(temp / zip, ec);
            fs::rename(temp, dir / folder, ec);
            if (!ec)
                saved = folder;
        }
        fs::remove_all(temp, ec);
        if (saved.empty())
        {
            LOG("[report] couldn't write the problem report");
            return {};
        }
        LOG("[report] saved %s", saved.c_str());
        std::wstring select = L"/select,\"" + (dir / saved).wstring() + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", select.c_str(), nullptr, SW_SHOWNORMAL);
        return saved;
    }
}

#endif
