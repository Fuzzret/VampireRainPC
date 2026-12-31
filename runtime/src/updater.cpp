// Updates from GitHub releases (see updater.h).
#include "updater.h"

#ifndef VR_VERSION
#define VR_VERSION ""
#endif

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
#include <type_traits>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <winhttp.h>
#else
#include <csignal>
#include <dlfcn.h>
#include <exception>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef VR_HAVE_SDL
#include <SDL3/SDL_misc.h>
#endif
#endif

namespace updater
{
    namespace
    {
        namespace fs = std::filesystem;
#ifdef _WIN32
        constexpr const char* kLatest = "https://api.github.com/repos/Fuzzret/VampireRainPC/releases/latest";
        constexpr const char* kPage = "https://github.com/Fuzzret/VampireRainPC/releases/latest";
        constexpr const char* kSetupProgram = "VampireRainSetup.exe";
#else
        // All of them, newest first: "latest" is the newest Windows version,
        // and a release doesn't always have a Linux download.
        constexpr const char* kLatest = "https://api.github.com/repos/Fuzzret/VampireRainPC/releases?per_page=50";
        constexpr const char* kPage = "https://github.com/Fuzzret/VampireRainPC/releases";
        constexpr const char* kSetupProgram = "VampireRainSetup";
#endif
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
#ifdef _WIN32
            std::wstring s(32768, L'\0');
            s.resize(GetModuleFileNameW(nullptr, s.data(), DWORD(s.size())));
            return fs::path(s).parent_path();
#else
            std::error_code ec;
            return fs::read_symlink("/proc/self/exe", ec).parent_path();
#endif
        }
        fs::path UpdateDir() { return InstallDir() / "update"; }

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

        // "0.3.0" or "0.3.0-beta2" -> numbers; the last is the beta's, and
        // higher than any for a finished version. False for anything else.
        constexpr unsigned kFinished = ~0u;
        bool ParseVersion(const std::string& s, unsigned (&v)[4])
        {
            int used = 0, beta = 0;
            if (sscanf(s.c_str(), "%5u.%5u.%5u%n", &v[0], &v[1], &v[2], &used) != 3)
                return false;
            v[3] = kFinished;
            if (size_t(used) == s.size())
                return true;
            return sscanf(s.c_str() + used, "-beta%5u%n", &v[3], &beta) == 1 && size_t(used + beta) == s.size();
        }
        bool Newer(const std::string& a, const std::string& b)
        {
            unsigned x[4], y[4];
            return ParseVersion(a, x) && ParseVersion(b, y) && std::lexicographical_compare(y, y + 4, x, x + 4);
        }

        // ------------------------------------------------------------------
        // HTTPS
        // ------------------------------------------------------------------
#ifdef _WIN32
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

        // Unpacks the download in `dir`.
        bool Unpack(const fs::path& dir)
        {
            // Windows' own tar reads zips. Relative names: it takes them in
            // the system's code page, and the game's folder can be anything.
            wchar_t system[MAX_PATH] = {};
            GetSystemDirectoryW(system, MAX_PATH);
            std::wstring tar = std::wstring(system) + L"\\tar.exe", cmd = L"\"" + tar + L"\" -xf setup.zip";
            STARTUPINFOW si = { sizeof(si) };
            PROCESS_INFORMATION pi = {};
            if (!CreateProcessW(tar.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi))
                return false;
            WaitForSingleObject(pi.hProcess, INFINITE);
            DWORD code = 1;
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return code == 0;
        }

        bool StartSetup(const fs::path& setup)
        {
            std::wstring cmd = L"\"" + setup.wstring() + L"\" --update --wait " + std::to_wstring(GetCurrentProcessId()) +
                               L" --dir \"" + InstallDir().wstring() + L"\"";
            STARTUPINFOW si = { sizeof(si) };
            PROCESS_INFORMATION pi = {};
            if (!CreateProcessW(setup.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, setup.parent_path().c_str(), &si, &pi))
            {
                LOG("[update] couldn't start setup (error %lu)", GetLastError());
                return false;
            }
            AllowSetForegroundWindow(pi.dwProcessId);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return true;
        }

        // Is a setup program in the update folder still running? Then its
        // file can't be deleted.
        bool SetupRunning(const fs::path& dir)
        {
            bool running = false;
            std::error_code ec;
            for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            {
                std::error_code removeError;
                fs::remove(it->path() / kSetupProgram, removeError);
                running |= fs::exists(it->path() / kSetupProgram, removeError);
            }
            return running;
        }
#else
        // The system's libcurl, loaded when needed: every desktop has one, but
        // not always under the same name, and the game runs without it.
        struct Curl
        {
            void* (*init)() = nullptr;
            int (*setopt)(void*, int, ...) = nullptr;
            int (*perform)(void*) = nullptr;
            int (*getinfo)(void*, int, ...) = nullptr;
            void (*cleanup)(void*) = nullptr;
            const char* (*strerror)(int) = nullptr;
            void* (*appendHeader)(void*, const char*) = nullptr;
            void (*freeHeaders)(void*) = nullptr;
            bool ok = false;
            Curl()
            {
                void* lib = nullptr;
                for (const char* name : { "libcurl.so.4", "libcurl-gnutls.so.4", "libcurl-nss.so.4" })
                    if (!lib) lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
                if (!lib) return;
                auto get = [&](auto& fn, const char* name) {
                    fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(lib, name));
                    return fn != nullptr;
                };
                int (*globalInit)(long) = nullptr;
                ok = get(init, "curl_easy_init") && get(setopt, "curl_easy_setopt") && get(perform, "curl_easy_perform") &&
                     get(getinfo, "curl_easy_getinfo") && get(cleanup, "curl_easy_cleanup") && get(strerror, "curl_easy_strerror") &&
                     get(appendHeader, "curl_slist_append") && get(freeHeaders, "curl_slist_free_all") &&
                     get(globalInit, "curl_global_init") && globalInit(3 /* CURL_GLOBAL_ALL */) == 0;
            }
        };

        struct Transfer
        {
            const Curl& curl;
            void* handle;
            const std::function<void(const char*, size_t)>& write;
            std::exception_ptr error;
            long Status() const
            {
                long status = 0;
                curl.getinfo(handle, 0x200002 /* CURLINFO_RESPONSE_CODE */, &status);
                return status;
            }
            static size_t Write(char* data, size_t size, size_t n, void* self)
            {
                auto& t = *static_cast<Transfer*>(self);
                if (g_cancel) return 0;
                if (t.Status() != 200) return size * n; // an error page
                try { t.write(data, size * n); }
                catch (...) { t.error = std::current_exception(); return 0; }
                return size * n;
            }
            static int Progress(void*, int64_t, int64_t, int64_t, int64_t) { return g_cancel ? 1 : 0; }
        };

        // Passes the response to `write` in pieces. Follows redirects (never
        // from https to http) and checks certificates: libcurl's default.
        void Fetch(const std::string& url, const std::function<void(const char*, size_t)>& write)
        {
            static const Curl curl;
            if (!curl.ok)
                throw std::runtime_error("libcurl isn't installed");
            if (url.rfind("https://", 0) != 0 && !TestUrl())
                throw std::runtime_error("the address isn't secure");
            void* handle = curl.init();
            if (!handle)
                throw std::runtime_error("no internet access");
            Transfer t{ curl, handle, write, nullptr };
            void* headers = curl.appendHeader(nullptr, "Accept: application/vnd.github+json, application/octet-stream");
            const long protocols = TestUrl() ? 3 : 2; // CURLPROTO_HTTPS, and _HTTP for tests
            curl.setopt(handle, 10002 /* URL */, url.c_str());
            curl.setopt(handle, 181 /* PROTOCOLS */, protocols);
            curl.setopt(handle, 182 /* REDIR_PROTOCOLS */, protocols);
            curl.setopt(handle, 52 /* FOLLOWLOCATION */, 1L);
            curl.setopt(handle, 68 /* MAXREDIRS */, 10L);
            curl.setopt(handle, 99 /* NOSIGNAL */, 1L);
            curl.setopt(handle, 78 /* CONNECTTIMEOUT */, 15L);
            curl.setopt(handle, 19 /* LOW_SPEED_LIMIT */, 1L);
            curl.setopt(handle, 20 /* LOW_SPEED_TIME */, 30L);
            // GitHub wants a program name; it gets nothing about the player.
            curl.setopt(handle, 10018 /* USERAGENT */, "VampireRainPC-updater");
            curl.setopt(handle, 10023 /* HTTPHEADER */, headers);
            curl.setopt(handle, 20011 /* WRITEFUNCTION */, &Transfer::Write);
            curl.setopt(handle, 10001 /* WRITEDATA */, &t);
            curl.setopt(handle, 20219 /* XFERINFOFUNCTION */, &Transfer::Progress);
            curl.setopt(handle, 43 /* NOPROGRESS */, 0L);
            const int result = curl.perform(handle);
            const long status = t.Status();
            curl.cleanup(handle);
            curl.freeHeaders(headers);
            if (g_cancel)
                throw std::runtime_error("cancelled");
            if (t.error)
                std::rethrow_exception(t.error);
            if (result != 0)
                throw std::runtime_error(std::string("couldn't reach GitHub (") + curl.strerror(result) + ")");
            if (status != 200)
                throw std::runtime_error("GitHub answered with error " + std::to_string(status));
        }

        struct Sha256
        {
            uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
            uint8_t block[64];
            uint64_t length = 0;
            void Block()
            {
                static constexpr uint32_t k[64] = {
                    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
                    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
                    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
                    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
                    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
                    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
                    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
                    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
                };
                auto rotr = [](uint32_t x, int n) { return x >> n | x << (32 - n); };
                uint32_t w[64], s[8];
                for (int i = 0; i < 16; i++)
                    w[i] = uint32_t(block[i * 4]) << 24 | uint32_t(block[i * 4 + 1]) << 16 | uint32_t(block[i * 4 + 2]) << 8 | block[i * 4 + 3];
                for (int i = 16; i < 64; i++)
                    w[i] = w[i - 16] + (rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] +
                           (rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ w[i - 2] >> 10);
                std::copy(h, h + 8, s);
                for (int i = 0; i < 64; i++)
                {
                    uint32_t a = s[7] + (rotr(s[4], 6) ^ rotr(s[4], 11) ^ rotr(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + k[i] + w[i];
                    uint32_t b = (rotr(s[0], 2) ^ rotr(s[0], 13) ^ rotr(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
                    std::copy_backward(s, s + 7, s + 8);
                    s[4] += a;
                    s[0] = a + b;
                }
                for (int i = 0; i < 8; i++) h[i] += s[i];
            }
            void Add(const char* data, size_t n)
            {
                while (n)
                {
                    const size_t used = length % 64, part = std::min(n, 64 - used);
                    memcpy(block + used, data, part);
                    data += part, n -= part, length += part;
                    if (length % 64 == 0) Block();
                }
            }
            std::string Finish()
            {
                const uint64_t bits = length * 8;
                const char one = char(0x80), zero = 0;
                Add(&one, 1);
                while (length % 64 != 56) Add(&zero, 1);
                for (int i = 7; i >= 0; i--)
                {
                    const char c = char(bits >> (8 * i));
                    Add(&c, 1);
                }
                std::string hex;
                char b[9];
                for (uint32_t x : h) { snprintf(b, sizeof(b), "%08x", x); hex += b; }
                return hex;
            }
        };

        bool Unpack(const fs::path& dir)
        {
            const std::string to = dir.string(), from = (dir / "setup.tar.gz").string();
            const char* argv[] = { "tar", "-xzf", from.c_str(), "-C", to.c_str(), nullptr };
            pid_t pid;
            int status = 1;
            return posix_spawnp(&pid, "tar", nullptr, nullptr, const_cast<char**>(argv), environ) == 0 &&
                   waitpid(pid, &status, 0) == pid && status == 0;
        }

        bool StartSetup(const fs::path& setup)
        {
            const std::string program = setup.string(), dir = InstallDir().string(), pid = std::to_string(getpid());
            const char* argv[] = { program.c_str(), "--update", "--wait", pid.c_str(), "--dir", dir.c_str(), nullptr };
            // A session of its own, so that it goes on when the terminal the
            // game was started from closes with the game.
            posix_spawnattr_t attributes;
            posix_spawnattr_init(&attributes);
            posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSID);
            pid_t child;
            const int error = posix_spawn(&child, program.c_str(), nullptr, &attributes, const_cast<char**>(argv), environ);
            posix_spawnattr_destroy(&attributes);
            if (error)
                LOG("[update] couldn't start setup (%s)", strerror(error));
            return error == 0;
        }

        // Is a setup program in the update folder still running? It needs the
        // files next to it.
        bool SetupRunning(const fs::path& dir)
        {
            std::error_code ec, linkError;
            const std::string prefix = dir.string() + "/";
            for (fs::directory_iterator it("/proc", ec), end; !ec && it != end; it.increment(ec))
                if (isdigit(static_cast<unsigned char>(it->path().filename().string()[0])) &&
                    fs::read_symlink(it->path() / "exe", linkError).string().rfind(prefix, 0) == 0)
                    return true;
            return false;
        }
#endif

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
            unsigned numbers[4];
#ifdef _WIN32
            std::string version = release["tag_name"].text;
            if (!version.empty() && version[0] == 'v') version.erase(0, 1);
            if (!ParseVersion(version, numbers)) JsonReader::Bad();
            const std::string prefix = "VampireRainRecomp-Setup-", suffix = ".zip";
#else
            // The newest release with a Linux download, whose file name has
            // the version. Betas are only for those who already play one.
            const std::string prefix = "VampireRainRecomp-Linux-Setup-", suffix = ".tar.gz";
            if (release.items.empty()) JsonReader::Bad();
            const bool betas = ParseVersion(VR_VERSION, numbers) && numbers[3] != kFinished;
            std::string version = VR_VERSION;
            Json newest;
            for (const Json& r : release.items)
                for (const Json& a : r["assets"].items)
                {
                    const std::string& name = a["name"].text;
                    if (name.size() <= prefix.size() + suffix.size() || name.rfind(prefix, 0) != 0 ||
                        name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0)
                        continue;
                    std::string v = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
                    if (!ParseVersion(v, numbers) || (numbers[3] != kFinished && !betas) || !Newer(v, version))
                        continue;
                    version = v;
                    newest = r;
                }
            release = newest;
#endif
            LOG("[update] this is %s, the newest release is %s", VR_VERSION, version.c_str());
            std::lock_guard lock(g_mutex);
            g_url.clear();
            if (!Newer(version, VR_VERSION))
            {
                g_status.state = State::UpToDate;
                return;
            }
            std::string folder = prefix + version;
            for (const Json& a : release["assets"].items)
            {
                std::string url = a["browser_download_url"].text, digest = a["digest"].text;
                uint64_t size = strtoull(a["size"].text.c_str(), nullptr, 10);
                if (a["name"].text != folder + suffix || digest.size() != 71 || digest.rfind("sha256:", 0) != 0 || !size || size > kMaxDownload)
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
            const fs::path dir = UpdateDir();
#ifdef _WIN32
            const fs::path zip = dir / "setup.zip";
#else
            const fs::path zip = dir / "setup.tar.gz";
#endif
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
            const bool unpacked = Unpack(dir);
            fs::remove(zip, ec);
            if (!unpacked || !fs::is_regular_file(dir / folder / kSetupProgram, ec))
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
        unsigned v[4];
        if (!ParseVersion(VR_VERSION, v))
            return;
        {
            std::lock_guard lock(g_mutex);
            g_status.enabled = true;
        }
        std::thread([check] {
            // The setup program may have just started this game and still be
            // closing. While it runs, leave it all.
            const fs::path dir = UpdateDir();
            std::error_code ec;
            if (fs::is_directory(dir, ec))
            {
                std::this_thread::sleep_for(std::chrono::seconds(5));
                if (!SetupRunning(dir))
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
        if (!StartSetup(UpdateDir() / g_folder / kSetupProgram))
        {
            g_status.error = "couldn't start the setup program";
            g_status.state = State::Failed;
            return false;
        }
        LOG("[update] started setup %s", g_status.version.c_str());
        return true;
    }

    void OpenReleasePage()
    {
#ifdef _WIN32
        ShellExecuteA(nullptr, "open", kPage, nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(VR_HAVE_SDL)
        SDL_OpenURL(kPage);
#endif
    }

    bool TakeNotice()
    {
        std::lock_guard lock(g_mutex);
        return std::exchange(g_notice, false);
    }
}
