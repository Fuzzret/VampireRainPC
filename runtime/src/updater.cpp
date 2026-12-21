// Updates from GitHub releases (see updater.h).
#include "updater.h"

#ifndef VR_VERSION
#define VR_VERSION ""
#endif

#ifndef _WIN32

namespace updater
{
    const char* Version() { return VR_VERSION; }
    void Start(bool) {}
    Status Get() { return {}; }
    void Check() {}
    void Download() {}
    void Cancel() {}
    bool Install() { return false; }
    void OpenReleasePage() {}
    bool TakeNotice() { return false; }
}

#else

#include "kernel.h"
#include "platform.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <winhttp.h>

namespace updater
{
    namespace
    {
        namespace fs = std::filesystem;
        constexpr const char* kLatest = "https://api.github.com/repos/Fuzzret/VampireRainPC/releases/latest";
        constexpr const char* kPage = "https://github.com/Fuzzret/VampireRainPC/releases/latest";
        constexpr const char* kDownloads = "https://github.com/Fuzzret/VampireRainPC/releases/download/";
        constexpr uint64_t kMaxDownload = 1ull << 30;

        std::mutex g_mutex; // everything below
        Status g_status;
        std::string g_url, g_sha256, g_folder; // of the newer release's setup zip
        bool g_busy = false, g_notice = false;
        std::atomic<bool> g_cancel{ false };

        // For testing against a local server instead of GitHub.
        const char* TestUrl() { return getenv("VR_UPDATE_URL"); }

        fs::path InstallDir()
        {
            std::wstring s(32768, L'\0');
            s.resize(GetModuleFileNameW(nullptr, s.data(), DWORD(s.size())));
            return fs::path(s).parent_path();
        }
        fs::path UpdateDir() { return InstallDir() / L"update"; }

        // ------------------------------------------------------------------
        // Just enough JSON for GitHub's answer.
        // ------------------------------------------------------------------
        struct Json
        {
            std::string text; // strings, numbers and words
            std::vector<Json> items;
            std::map<std::string, Json> fields;
            const Json& operator[](const char* key) const
            {
                static const Json none;
                auto it = fields.find(key);
                return it == fields.end() ? none : it->second;
            }
        };
        struct JsonReader
        {
            const std::string& s;
            size_t i = 0;
            [[noreturn]] static void Bad() { throw std::runtime_error("GitHub's answer couldn't be read"); }
            char Peek()
            {
                while (i < s.size() && strchr(" \t\r\n", s[i])) i++;
                if (i >= s.size()) Bad();
                return s[i];
            }
            bool Take(char c)
            {
                if (Peek() != c) return false;
                i++;
                return true;
            }
            std::string String()
            {
                if (!Take('"')) Bad();
                std::string out;
                for (; i < s.size(); i++)
                {
                    if (s[i] == '"') { i++; return out; }
                    if (s[i] != '\\') { out += s[i]; continue; }
                    if (++i >= s.size()) Bad();
                    // Nothing used here has other escapes in it.
                    if (s[i] == 'u') { i = std::min(i + 4, s.size() - 1); out += '?'; }
                    else out += s[i] == 'n' ? '\n' : s[i];
                }
                Bad();
            }
            Json Value(int depth = 0)
            {
                if (depth > 32) Bad();
                Json v;
                char c = Peek();
                if (c == '{')
                {
                    i++;
                    if (Take('}')) return v;
                    do
                    {
                        Peek();
                        std::string key = String();
                        if (!Take(':')) Bad();
                        v.fields[key] = Value(depth + 1);
                    } while (Take(','));
                    if (!Take('}')) Bad();
                }
                else if (c == '[')
                {
                    i++;
                    if (Take(']')) return v;
                    do v.items.push_back(Value(depth + 1)); while (Take(','));
                    if (!Take(']')) Bad();
                }
                else if (c == '"')
                    v.text = String();
                else
                {
                    while (i < s.size() && !strchr(",]} \t\r\n", s[i])) v.text += s[i++];
                    if (v.text.empty()) Bad();
                }
                return v;
            }
        };

        // "0.3.0" -> numbers. False for anything else.
        bool ParseVersion(const std::string& s, unsigned (&v)[3])
        {
            int used = 0;
            return sscanf(s.c_str(), "%5u.%5u.%5u%n", &v[0], &v[1], &v[2], &used) == 3 && size_t(used) == s.size();
        }
        bool Newer(const std::string& a, const std::string& b)
        {
            unsigned x[3], y[3];
            return ParseVersion(a, x) && ParseVersion(b, y) && std::lexicographical_compare(y, y + 3, x, x + 3);
        }

        // ------------------------------------------------------------------
        // HTTPS
        // ------------------------------------------------------------------
        struct CloseInternet { void operator()(void* h) const { WinHttpCloseHandle(h); } };
        using Internet = std::unique_ptr<void, CloseInternet>;

        // Passes the response to `write` in pieces. Follows redirects (never
        // from https to http) and checks certificates: WinHTTP's defaults.
        void Fetch(const std::string& url, const std::function<void(const char*, size_t)>& write)
        {
            auto fail = [](const char* what) {
                throw std::runtime_error(std::string(what) + " (error " + std::to_string(GetLastError()) + ")");
            };
            std::wstring wide(url.begin(), url.end()), host(256, L'\0');
            URL_COMPONENTS parts = { sizeof(parts) };
            parts.lpszHostName = host.data();
            parts.dwHostNameLength = DWORD(host.size());
            parts.dwUrlPathLength = DWORD(-1);
            if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts))
                fail("bad address");
            if (parts.nScheme != INTERNET_SCHEME_HTTPS && !TestUrl())
                throw std::runtime_error("the address isn't secure");
            // GitHub wants a program name; it gets nothing about the player.
            Internet session(WinHttpOpen(L"VampireRainPC-updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0));
            if (!session) fail("no internet access");
            WinHttpSetTimeouts(session.get(), 10000, 10000, 15000, 30000);
            Internet connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
            if (!connection) fail("couldn't connect");
            Internet request(WinHttpOpenRequest(connection.get(), L"GET", parts.lpszUrlPath, nullptr, nullptr, nullptr,
                                                parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0));
            if (!request) fail("couldn't connect");
            if (!WinHttpSendRequest(request.get(), L"Accept: application/vnd.github+json, application/octet-stream", DWORD(-1), nullptr, 0, 0, 0) ||
                !WinHttpReceiveResponse(request.get(), nullptr))
                fail("couldn't reach GitHub");
            DWORD status = 0, size = sizeof(status);
            WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
            if (status != 200)
                throw std::runtime_error("GitHub answered with error " + std::to_string(status));
            std::vector<char> buffer(1 << 16);
            for (;;)
            {
                if (g_cancel) throw std::runtime_error("cancelled");
                DWORD got = 0;
                if (!WinHttpReadData(request.get(), buffer.data(), DWORD(buffer.size()), &got))
                    fail("the connection was lost");
                if (!got) return;
                write(buffer.data(), got);
            }
        }

        struct Sha256
        {
            BCRYPT_ALG_HANDLE alg = nullptr;
            BCRYPT_HASH_HANDLE hash = nullptr;
            Sha256()
            {
                if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0 ||
                    BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) < 0)
                    throw std::runtime_error("can't check downloads on this PC");
            }
            ~Sha256()
            {
                if (hash) BCryptDestroyHash(hash);
                if (alg) BCryptCloseAlgorithmProvider(alg, 0);
            }
            void Add(const char* data, size_t n)
            {
                if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(data)), ULONG(n), 0) < 0)
                    throw std::runtime_error("can't check downloads on this PC");
            }
            std::string Finish()
            {
                unsigned char out[32] = {};
                if (BCryptFinishHash(hash, out, sizeof(out), 0) < 0)
                    throw std::runtime_error("can't check downloads on this PC");
                std::string hex;
                char b[3];
                for (unsigned char c : out) { snprintf(b, sizeof(b), "%02x", c); hex += b; }
                return hex;
            }
        };

        // ------------------------------------------------------------------
        void DoCheck()
        {
            std::string answer;
            Fetch(TestUrl() ? TestUrl() : kLatest, [&](const char* d, size_t n) {
                answer.append(d, n);
                if (answer.size() > 4u << 20) JsonReader::Bad();
            });
            JsonReader reader{ answer };
            Json release = reader.Value();
            std::string version = release["tag_name"].text;
            if (!version.empty() && version[0] == 'v') version.erase(0, 1);
            unsigned numbers[3];
            if (!ParseVersion(version, numbers)) JsonReader::Bad();
            LOG("[update] this is %s, the newest release is %s", VR_VERSION, version.c_str());
            std::lock_guard lock(g_mutex);
            g_url.clear();
            if (!Newer(version, VR_VERSION))
            {
                g_status.state = State::UpToDate;
                return;
            }
            std::string folder = "VampireRainRecomp-Setup-" + version;
            for (const Json& a : release["assets"].items)
            {
                std::string url = a["browser_download_url"].text, digest = a["digest"].text;
                uint64_t size = strtoull(a["size"].text.c_str(), nullptr, 10);
                if (a["name"].text != folder + ".zip" || digest.size() != 71 || digest.rfind("sha256:", 0) != 0 || !size || size > kMaxDownload)
                    continue;
                if (url.rfind(kDownloads, 0) != 0 && !TestUrl())
                    continue;
                g_url = url;
                g_sha256 = digest.substr(7);
                g_folder = folder;
                g_status.total = size;
            }
            g_status.version = version;
            // Without a setup download in it (or under Wine, which has no
            // tar.exe), the release page is still worth offering.
            g_status.canInstall = !g_url.empty() && !platform::UnderWine();
            g_status.state = State::Available;
            g_notice = true;
        }

        void DoDownload()
        {
            std::string url, sha256, folder;
            uint64_t total;
            {
                std::lock_guard lock(g_mutex);
                url = g_url, sha256 = g_sha256, folder = g_folder, total = g_status.total;
            }
            const fs::path dir = UpdateDir(), zip = dir / L"setup.zip";
            std::error_code ec;
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);
            std::ofstream file(zip, std::ios::binary | std::ios::trunc);
            if (!file)
                throw std::runtime_error("can't write to the game's folder");
            Sha256 hash;
            uint64_t done = 0;
            Fetch(url, [&](const char* d, size_t n) {
                done += n;
                if (done > total) throw std::runtime_error("the download is damaged");
                hash.Add(d, n);
                if (!file.write(d, std::streamsize(n))) throw std::runtime_error("the disk is full or can't be written to");
                std::lock_guard lock(g_mutex);
                g_status.done = done;
            });
            file.close();
            if (!file)
                throw std::runtime_error("the disk is full or can't be written to");
            if (done != total || hash.Finish() != sha256)
                throw std::runtime_error("the download is damaged");
            LOG("[update] downloaded %s, checksum is right", folder.c_str());
            {
                std::lock_guard lock(g_mutex);
                g_status.state = State::Unpacking;
            }
            // Windows' own tar reads zips. Relative names: it takes them in
            // the system's code page, and the game's folder can be anything.
            wchar_t system[MAX_PATH] = {};
            GetSystemDirectoryW(system, MAX_PATH);
            std::wstring tar = std::wstring(system) + L"\\tar.exe", cmd = L"\"" + tar + L"\" -xf setup.zip";
            STARTUPINFOW si = { sizeof(si) };
            PROCESS_INFORMATION pi = {};
            if (!CreateProcessW(tar.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi))
                throw std::runtime_error("couldn't unpack the download");
            WaitForSingleObject(pi.hProcess, INFINITE);
            DWORD code = 1;
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            fs::remove(zip, ec);
            if (code != 0 || !fs::is_regular_file(dir / folder / "VampireRainSetup.exe", ec))
                throw std::runtime_error("couldn't unpack the download (is the disk full?)");
            std::lock_guard lock(g_mutex);
            g_status.state = State::Ready;
        }

        // Runs `work` on a thread of its own, one at a time.
        void Run(State state, void (*work)())
        {
            {
                std::lock_guard lock(g_mutex);
                if (g_busy || !g_status.enabled) return;
                g_busy = true;
                g_cancel = false;
                g_status.state = state;
                g_status.done = 0;
                g_status.error.clear();
            }
            std::thread([state, work] {
                std::string error;
                try { work(); }
                catch (const std::exception& e) { error = e.what(); }
                std::error_code ec;
                if (!error.empty() && state == State::Downloading)
                    fs::remove_all(UpdateDir(), ec);
                std::lock_guard lock(g_mutex);
                g_busy = false;
                if (error.empty()) return;
                LOG("[update] failed: %s", error.c_str());
                g_status.error = error;
                g_status.state = g_cancel ? State::Available : State::Failed;
            }).detach();
        }
    }

    const char* Version() { return VR_VERSION; }

    void Start(bool check)
    {
        unsigned v[3];
        if (!ParseVersion(VR_VERSION, v))
            return;
        {
            std::lock_guard lock(g_mutex);
            g_status.enabled = true;
        }
        std::thread([check] {
            // The setup program may have just started this game and still be
            // closing. While it runs, its file can't be deleted: leave it all.
            const fs::path dir = UpdateDir();
            std::error_code ec;
            if (fs::is_directory(dir, ec))
            {
                std::this_thread::sleep_for(std::chrono::seconds(5));
                bool running = false;
                for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
                {
                    std::error_code removeError;
                    fs::remove(it->path() / L"VampireRainSetup.exe", removeError);
                    running |= fs::exists(it->path() / L"VampireRainSetup.exe", removeError);
                }
                if (!running)
                    fs::remove_all(dir, ec);
            }
            if (check)
                Check();
        }).detach();
    }

    Status Get()
    {
        std::lock_guard lock(g_mutex);
        return g_status;
    }
    void Check() { Run(State::Checking, DoCheck); }
    void Download()
    {
        {
            std::lock_guard lock(g_mutex);
            if (g_url.empty() || !g_status.canInstall) return;
        }
        Run(State::Downloading, DoDownload);
    }
    void Cancel() { g_cancel = true; }

    bool Install()
    {
        std::lock_guard lock(g_mutex);
        if (g_status.state != State::Ready)
            return false;
        const fs::path folder = UpdateDir() / g_folder, setup = folder / L"VampireRainSetup.exe";
        std::wstring cmd = L"\"" + setup.wstring() + L"\" --update --wait " + std::to_wstring(GetCurrentProcessId()) +
                           L" --dir \"" + InstallDir().wstring() + L"\"";
        STARTUPINFOW si = { sizeof(si) };
        PROCESS_INFORMATION pi = {};
        if (!CreateProcessW(setup.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, folder.c_str(), &si, &pi))
        {
            LOG("[update] couldn't start setup (error %lu)", GetLastError());
            g_status.error = "couldn't start the setup program";
            g_status.state = State::Failed;
            return false;
        }
        AllowSetForegroundWindow(pi.dwProcessId);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        LOG("[update] started setup %s", g_status.version.c_str());
        return true;
    }

    void OpenReleasePage() { ShellExecuteA(nullptr, "open", kPage, nullptr, nullptr, SW_SHOWNORMAL); }

    bool TakeNotice()
    {
        std::lock_guard lock(g_mutex);
        return std::exchange(g_notice, false);
    }
}

#endif
