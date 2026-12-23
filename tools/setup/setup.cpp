// VampireRainSetup.exe: builds the PC version from the player's own disc image,
// with nothing else installed. make_setup.ps1 packs it with a "setup_files"
// folder: a C++ compiler, the recompiler, and this project's own code as
// libraries. No game code or data is in the download; the steps below are the
// ones of build.ps1, except that only the game's code has to be compiled.
//
//   VampireRainSetup.exe                      the setup window
//   VampireRainSetup.exe --iso <image> --dir <folder> [--shortcut]
//                                             no window; exit code 0 = installed
//
// Installing over an existing copy updates it: the extracted game files are
// kept (no disc image needed), and so are saves, settings and mods.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace
{
    // The game build this project supports (the same as in build.ps1).
    constexpr const char* kXexSha1 = "9c88712627ff06629f061ac01271d0320d336961";
    constexpr const wchar_t* kGameDir = L"Vampire Rain (USA, Europe)";
    constexpr const wchar_t* kTitle = L"Vampire Rain PC Setup";
    constexpr uint64_t kGB = 1ull << 30;

    struct Job
    {
        fs::path iso, dir;
        bool shortcut = false;
        DWORD waitFor = 0; // process to wait for first: the game that started this update
    };

    // What went wrong, in words for the player.
    struct SetupError
    {
        std::wstring text;
    };
    struct Cancelled
    {
    };

    std::atomic<bool> g_cancel{ false };
    HANDLE g_jobObject = nullptr; // child processes end with setup
    std::function<void(int percent, const std::wstring& text)> g_progress;

    std::wstring Wide(const std::string& s)
    {
        int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
        std::wstring w(size_t(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
        return w;
    }
    std::string Utf8(const std::wstring& w)
    {
        int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(size_t(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
        return s;
    }

    // ----------------------------------------------------------------------
    // Log (setup.log in the install folder)
    // ----------------------------------------------------------------------
    std::mutex g_logMutex;
    std::ofstream g_log;
    void Log(const std::string& text)
    {
        std::lock_guard lock(g_logMutex);
        if (!g_log)
            return;
        SYSTEMTIME t;
        GetLocalTime(&t);
        char stamp[16];
        snprintf(stamp, sizeof(stamp), "%02u:%02u:%02u ", t.wHour, t.wMinute, t.wSecond);
        g_log << stamp << text << std::endl;
    }

    void CheckCancel()
    {
        if (g_cancel)
            throw Cancelled{};
    }

    // ----------------------------------------------------------------------
    // Files. Errors here are reported with the file's name.
    // ----------------------------------------------------------------------
    std::string ReadText(const fs::path& p)
    {
        std::ifstream in(p, std::ios::binary);
        if (!in)
            throw SetupError{ L"Can't read " + p.wstring() };
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }
    void WriteText(const fs::path& p, const std::string& text)
    {
        std::ofstream out(p, std::ios::binary);
        out << text;
        out.close();
        if (!out)
            throw SetupError{ L"Can't write " + p.wstring() };
    }
    void Copy(const fs::path& from, const fs::path& to)
    {
        std::error_code ec;
        fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
        if (ec)
            throw SetupError{ L"Can't write " + to.wstring() + L"\n" + Wide(ec.message()) };
    }
    void MakeDir(const fs::path& p)
    {
        std::error_code ec;
        fs::create_directories(p, ec);
        if (!fs::is_directory(p, ec))
            throw SetupError{ L"Can't create the folder " + p.wstring() + L"\nChoose a folder you can write to, such as one in your user folder or on another drive." };
    }
    std::string Trim(std::string s)
    {
        while (!s.empty() && isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
        while (!s.empty() && isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
        return s;
    }

    // ----------------------------------------------------------------------
    // Child processes
    // ----------------------------------------------------------------------
    std::wstring Quote(const std::wstring& a)
    {
        if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos)
            return a;
        std::wstring out = L"\"";
        size_t slashes = 0;
        for (wchar_t c : a)
        {
            if (c == L'\\') { slashes++; continue; }
            out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
            slashes = 0;
            out += c;
        }
        out.append(slashes * 2, L'\\');
        return out + L"\"";
    }

    // Runs a program in the install folder. Its output goes to onText as it
    // comes, and is returned; the exit code is in `code`.
    std::string Run(const fs::path& exe, const std::vector<std::wstring>& args, const fs::path& cwd, DWORD& code,
                    const std::function<void(const std::string&)>& onText = {})
    {
        std::wstring cmd = Quote(exe.wstring());
        for (auto& a : args)
            cmd += L" " + Quote(a);

        SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
        HANDLE readEnd = nullptr, writeEnd = nullptr;
        if (!CreatePipe(&readEnd, &writeEnd, &sa, 0))
            throw SetupError{ L"Windows couldn't start " + exe.filename().wstring() };
        SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);

        // Only this pipe is inherited: several of these run at once, and one
        // holding another's pipe open would keep it from ending.
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<char> attributes(size);
        STARTUPINFOEXW si = {};
        si.StartupInfo.cb = sizeof(si);
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = writeEnd;
        si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
        InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size);
        UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &writeEnd, sizeof(writeEnd), nullptr, nullptr);

        PROCESS_INFORMATION pi = {};
        BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS | EXTENDED_STARTUPINFO_PRESENT,
                                 nullptr, cwd.c_str(), &si.StartupInfo, &pi);
        DWORD error = GetLastError();
        DeleteProcThreadAttributeList(si.lpAttributeList);
        CloseHandle(writeEnd);
        if (!ok)
        {
            CloseHandle(readEnd);
            Log("can't start " + Utf8(cmd) + ": error " + std::to_string(error));
            throw SetupError{ L"Windows couldn't start " + exe.wstring() + L" (error " + std::to_wstring(error) +
                              L").\nExtract the whole download again; antivirus software may also have removed the file." };
        }
        AssignProcessToJobObject(g_jobObject, pi.hProcess);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);

        std::string output;
        char buffer[4096];
        for (;;)
        {
            DWORD available = 0, got = 0;
            if (!PeekNamedPipe(readEnd, nullptr, 0, nullptr, &available, nullptr))
                break; // the program ended
            if (g_cancel)
                TerminateProcess(pi.hProcess, 1);
            if (!available)
            {
                Sleep(20);
                continue;
            }
            if (!ReadFile(readEnd, buffer, sizeof(buffer), &got, nullptr) || !got)
                break;
            output.append(buffer, got);
            if (onText)
                onText(output);
        }
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        CloseHandle(readEnd);
        CheckCancel();
        if (code != 0)
            Log(Utf8(cmd) + "\nexit code " + std::to_string(code) + "\n" + output);
        return output;
    }

    // The first "error" line of a tool's output, for the message.
    std::wstring ErrorLine(const std::string& output)
    {
        std::istringstream in(output);
        std::string line, found, last;
        while (std::getline(in, line))
        {
            line = Trim(line);
            if (line.empty()) continue;
            last = line;
            if (found.empty() && line.find("rror") != std::string::npos) found = line;
        }
        return Wide((found.empty() ? last : found).substr(0, 400));
    }

    std::string RunChecked(const wchar_t* what, const fs::path& exe, const std::vector<std::wstring>& args, const fs::path& cwd,
                           const std::function<void(const std::string&)>& onText = {})
    {
        DWORD code = 0;
        std::string out = Run(exe, args, cwd, code, onText);
        if (code != 0)
            throw SetupError{ std::wstring(what) + L" failed.\n" + ErrorLine(out) };
        return out;
    }

    // ----------------------------------------------------------------------
    // Checks
    // ----------------------------------------------------------------------
    fs::path SetupFiles()
    {
        wchar_t path[32768];
        GetModuleFileNameW(nullptr, path, 32768);
        return fs::path(path).parent_path() / L"setup_files";
    }

    const wchar_t* CpuLevel()
    {
        __builtin_cpu_init();
        if (__builtin_cpu_supports("x86-64-v3")) return L"x86-64-v3";
        if (__builtin_cpu_supports("x86-64-v2")) return L"x86-64-v2";
        return nullptr;
    }

    bool HasGame(const fs::path& dir)
    {
        std::error_code ec;
        return fs::is_regular_file(dir / kGameDir / L"default.xex", ec);
    }

    // Compilers running at once: one per CPU thread, as far as memory allows.
    unsigned CompileJobs()
    {
        MEMORYSTATUSEX m = { sizeof(m) };
        GlobalMemoryStatusEx(&m);
        uint64_t byMemory = m.ullAvailPhys / (kGB * 3 / 4);
        return unsigned(std::clamp<uint64_t>(byMemory, 1, std::max(1u, std::thread::hardware_concurrency())));
    }

    // ----------------------------------------------------------------------
    // Installing
    // ----------------------------------------------------------------------
    void MakeShortcut(const fs::path& exe)
    {
        PWSTR desktop = nullptr;
        if (FAILED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)))
            return;
        fs::path link = fs::path(desktop) / L"Vampire Rain.lnk";
        CoTaskMemFree(desktop);
        HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        IShellLinkW* shell = nullptr;
        HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void**>(&shell));
        if (SUCCEEDED(hr))
        {
            shell->SetPath(exe.c_str());
            shell->SetWorkingDirectory(exe.parent_path().c_str());
            IPersistFile* file = nullptr;
            hr = shell->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file));
            if (SUCCEEDED(hr))
            {
                hr = file->Save(link.c_str(), TRUE);
                file->Release();
            }
            shell->Release();
        }
        if (SUCCEEDED(init))
            CoUninitialize();
        Log(FAILED(hr) ? "couldn't make the desktop shortcut" : "desktop shortcut made");
    }

    void CompileAll(const std::vector<fs::path>& sources, const fs::path& temp, const fs::path& files, const std::wstring& arch)
    {
        // The same options as in runtime/CMakeLists.txt.
        const std::vector<std::wstring> options = {
            L"-std=gnu++20", L"-O2", L"-march=" + arch, L"-fno-strict-aliasing", L"-w",
            L"-include", (files / L"include" / L"guest_checks.h").wstring(),
            L"-Irecomp_out", L"-I" + (files / L"include" / L"simde").wstring()
        };
        fs::path clang = files / L"llvm-mingw" / L"bin" / L"clang++.exe";
        std::atomic<size_t> next{ 0 }, done{ 0 };
        std::atomic<bool> stop{ false };
        std::mutex errorMutex;
        std::wstring error;
        unsigned jobs = CompileJobs();
        Log("compiling " + std::to_string(sources.size()) + " files, " + std::to_string(jobs) + " at a time, for " + Utf8(arch));

        std::vector<std::thread> pool;
        for (unsigned i = 0; i < jobs; i++)
            pool.emplace_back([&] {
                for (size_t n; !stop && !g_cancel && (n = next++) < sources.size();)
                {
                    try
                    {
                        std::wstring name = sources[n].filename().wstring();
                        auto args = options;
                        args.insert(args.end(), { L"-c", L"recomp_out/" + name, L"-o", L"obj/" + name + L".o" });
                        DWORD code = 0;
                        std::string out = Run(clang, args, temp, code);
                        if (code != 0)
                        {
                            // Out of memory with many at once: try it again by itself.
                            static std::mutex alone;
                            std::lock_guard lock(alone);
                            out = Run(clang, args, temp, code);
                        }
                        if (code != 0)
                            throw SetupError{ L"Compiling " + name + L" failed.\n" + ErrorLine(out) };
                        size_t d = ++done;
                        g_progress(35 + int(55 * d / sources.size()),
                                   L"Building the game: " + std::to_wstring(d) + L" of " + std::to_wstring(sources.size()));
                    }
                    catch (const SetupError& e)
                    {
                        std::lock_guard lock(errorMutex);
                        if (error.empty()) error = e.text;
                        stop = true;
                    }
                    catch (const Cancelled&)
                    {
                        return;
                    }
                }
            });
        for (auto& t : pool)
            t.join();
        CheckCancel();
        if (!error.empty())
            throw SetupError{ error };
    }

    void Install(const Job& job)
    {
        const fs::path files = SetupFiles(), dir = job.dir, game = dir / kGameDir, work = dir / L"work", temp = dir / L"setup_temp";
        const fs::path tool = files / L"tools" / L"vr_tool.exe";
        std::error_code ec;

        // --- Checks ---
        if (!fs::is_regular_file(tool, ec) || !fs::is_directory(files / L"llvm-mingw", ec))
            throw SetupError{ L"The setup_files folder is missing or incomplete.\nExtract the whole download, then run VampireRainSetup.exe from the extracted folder." };
        const wchar_t* arch = CpuLevel();
        if (!arch)
            throw SetupError{ L"This PC's processor is too old: the game needs one with SSE4.2 (2009 or later)." };
        const bool haveGame = HasGame(dir);
        uint64_t isoSize = 0;
        if (!haveGame)
        {
            if (job.iso.empty() || !fs::is_regular_file(job.iso, ec))
                throw SetupError{ L"Choose your Vampire Rain disc image (.iso)." };
            isoSize = fs::file_size(job.iso, ec);
        }
        MakeDir(dir);
        {
            std::lock_guard lock(g_logMutex);
            g_log.close();
            g_log.clear();
            g_log.open(dir / L"setup.log", std::ios::binary | std::ios::trunc);
            if (!g_log)
                throw SetupError{ L"Can't write to " + dir.wstring() + L"\nChoose a folder you can write to, such as one in your user folder or on another drive." };
        }
        if (job.waitFor)
        {
            g_progress(0, L"Waiting for the game to close");
            if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, job.waitFor))
            {
                WaitForSingleObject(h, 30000);
                CloseHandle(h);
            }
        }
        Log("VampireRainRecomp " VR_VERSION " setup, into " + Utf8(dir.wstring()));
        Log(haveGame ? "using the game files already there" : "disc image " + Utf8(job.iso.wstring()));
        const fs::path exe = dir / L"VampireRain.exe";
        if (fs::exists(exe, ec))
        {
            HANDLE h = CreateFileW(exe.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE)
                throw SetupError{ L"VampireRain.exe is in use or protected. Close the game, then try again." };
            CloseHandle(h);
        }
        ULARGE_INTEGER space = {};
        uint64_t needed = isoSize + kGB;
        if (GetDiskFreeSpaceExW(dir.c_str(), &space, nullptr, nullptr) && space.QuadPart < needed)
            throw SetupError{ L"Not enough free space in " + dir.wstring() + L": " + std::to_wstring((needed + kGB - 1) / kGB) +
                              L" GB needed, " + std::to_wstring(space.QuadPart / kGB) + L" GB free." };

        // setup_temp is only ever this program's: a stopped setup may have left one.
        fs::remove_all(temp, ec);
        MakeDir(temp / L"recomp_out");
        MakeDir(temp / L"obj");
        MakeDir(temp / L"work");
        MakeDir(work);

        // --- Game files. Extracted next to their final place and renamed when
        // complete, so a stopped setup never leaves half a game behind. ---
        if (!haveGame)
        {
            g_progress(1, L"Copying the game files from the disc image");
            if (fs::exists(game, ec) && !fs::is_empty(game, ec))
                throw SetupError{ L"The folder " + game.wstring() + L" exists but has no default.xex in it.\nMove or delete it, or choose another install folder." };
            RunChecked(L"Reading the disc image", tool, { L"extract", job.iso.wstring(), L"setup_temp/game" }, dir,
                       [&](const std::string& out) {
                           // "  123 files, 456 MB..."
                           size_t mb = out.rfind(" MB...");
                           if (mb == std::string::npos) return;
                           size_t start = out.rfind(' ', mb - 1);
                           uint64_t done = strtoull(out.c_str() + start + 1, nullptr, 10) << 20;
                           g_progress(1 + int(std::min<uint64_t>(29, isoSize ? 29 * done / isoSize : 0)),
                                      L"Copying the game files: " + std::to_wstring(done >> 20) + L" MB");
                       });
            if (!fs::is_regular_file(temp / L"game" / L"default.xex", ec))
                throw SetupError{ L"No default.xex on this disc image. Is it a Vampire Rain disc?" };
        }
        const std::wstring xex = haveGame ? std::wstring(kGameDir) + L"/default.xex" : L"setup_temp/game/default.xex";
        g_progress(30, L"Checking the game version");
        std::string sha1 = Trim(RunChecked(L"Checking the game version", tool, { L"sha1", xex }, dir));
        if (sha1 != kXexSha1)
        {
            Log("default.xex is " + sha1);
            throw SetupError{ L"This isn't the supported version of the game. Setup needs a disc image of Vampire Rain (USA, Europe)." };
        }
        if (!haveGame)
        {
            fs::remove(game, ec); // an empty folder, if any
            // Antivirus programs look through new files, and one still open
            // keeps its folder from moving: wait for that a little.
            for (int attempt = 0;; attempt++)
            {
                fs::rename(temp / L"game", game, ec);
                if (!ec || attempt == 40)
                    break;
                CheckCancel();
                Sleep(500);
            }
            if (ec)
                throw SetupError{ L"Can't create " + game.wstring() + L"\n" + Wide(ec.message()) };
        }

        // --- Executable ---
        g_progress(31, L"Preparing the game's code");
        RunChecked(L"Decrypting default.xex", tool, { L"decrypt", std::wstring(kGameDir) + L"/default.xex", L"work/default_dec.xex" }, dir);
        DWORD iconCode = 1;
        Run(tool, { L"icon", std::wstring(kGameDir) + L"/default.xex", L"work/icon.ico" }, dir, iconCode); // optional
        // Code patches (mods\code, see the README) go into a copy, which is
        // then what gets recompiled and what the game loads. The copy stays in
        // setup_temp until the end: a stopped update must leave the old one,
        // which the old VampireRain.exe was made from.
        bool patches = false;
        for (fs::directory_iterator it(dir / L"mods" / L"code", ec), end; !ec && it != end; it.increment(ec))
            patches = patches || _wcsicmp(it->path().extension().c_str(), L".txt") == 0;
        if (patches)
        {
            Log("applying the code patches in mods\\code");
            RunChecked(L"Applying the code patches in mods\\code", tool, { L"patch", L"work/default_dec.xex", L"setup_temp/default_mod.xex", L"mods/code" }, dir);
        }
        Copy(patches ? temp / L"default_mod.xex" : work / L"default_dec.xex", temp / L"work" / L"default_dec.xex");
        Copy(files / L"config" / L"vampirerain.toml", temp / L"work" / L"vampirerain.toml");
        Copy(files / L"config" / L"switch_tables.toml", temp / L"work" / L"switch_tables.toml");

        // --- Recompile (PowerPC -> C++) ---
        g_progress(33, L"Recompiling the game's code");
        Copy(files / L"include" / L"ppc_context.h", temp / L"work" / L"ppc_context.h");
        RunChecked(L"Recompiling the game's code", files / L"tools" / L"XenonRecomp.exe", { L"work/vampirerain.toml", L"work/ppc_context.h" }, temp);
        // The libraries were compiled against these generated headers.
        for (const char* header : { "ppc_config.h", "ppc_context.h", "ppc_recomp_shared.h" })
        {
            std::string expected = Trim(ReadText(files / L"include" / (std::string(header) + ".sha1")));
            std::string actual = Trim(RunChecked(L"Checking the recompiled code", tool, { L"sha1", L"setup_temp/recomp_out/" + Wide(header) }, dir));
            if (expected != actual)
                throw SetupError{ L"The recompiled code doesn't match this setup program (" + Wide(header) +
                                  L").\nIf you use mods in mods\\code, move them out and try again. Otherwise download the setup again." };
        }

        // --- Compile and link ---
        std::vector<fs::path> sources;
        for (auto& e : fs::directory_iterator(temp / L"recomp_out"))
            if (e.path().extension() == L".cpp")
                sources.push_back(e.path());
        if (sources.empty())
            throw SetupError{ L"Recompiling the game's code produced nothing." };
        CompileAll(sources, temp, files, arch);

        g_progress(91, L"Putting the game together");
        const fs::path bin = files / L"llvm-mingw" / L"bin";
        Copy(files / L"res" / L"game.manifest", temp / L"game.manifest");
        std::string rc = "1 24 \"game.manifest\"\n";
        if (iconCode == 0 && fs::is_regular_file(work / L"icon.ico", ec))
        {
            Copy(work / L"icon.ico", temp / L"icon.ico");
            rc += "1 ICON \"icon.ico\"\n";
        }
        WriteText(temp / L"game.rc", rc);
        RunChecked(L"Adding the game's icon", bin / L"llvm-windres.exe", { L"game.rc", L"-O", L"coff", L"-o", L"obj/game.res.o" }, temp);
        std::string objects;
        for (auto& s : sources)
            objects += "\"obj/" + Utf8(s.filename().wstring()) + ".o\"\n";
        WriteText(temp / L"objects.rsp", objects + "\"obj/game.res.o\"\n");
        std::vector<std::wstring> link = { L"-static", L"-mwindows", L"-O2", L"-s", L"-Wl,--gc-sections", L"-o", L"VampireRain.exe", L"@objects.rsp" };
        fs::path lib = files / L"lib" / arch;
        for (const wchar_t* name : { L"libvr_runtime.a", L"libimgui.a", L"libffmpeg_xma.a" })
            link.push_back((lib / name).wstring());
        std::istringstream libs(ReadText(files / L"lib" / L"link.txt"));
        for (std::string l; libs >> l;)
            link.push_back(Wide(l));
        RunChecked(L"Linking the game", bin / L"clang++.exe", link, temp);

        // --- Put everything in place ---
        g_progress(97, L"Finishing");
        Copy(temp / L"VampireRain.exe", exe);
        if (patches)
            Copy(temp / L"default_mod.xex", work / L"default_mod.xex");
        else
            fs::remove(work / L"default_mod.xex", ec);
        for (const wchar_t* name : { L"dxcompiler.dll", L"dxil.dll" })
            Copy(files / L"dxc" / name, dir / name);
        // The relay may be running (hosting for friends), and Windows can't
        // replace a running program: keep the old one rather than stop here.
        fs::copy_file(files / L"tools" / L"VampireRainRelay.exe", dir / L"VampireRainRelay.exe", fs::copy_options::overwrite_existing, ec);
        if (ec)
            Log("kept the old VampireRainRelay.exe (is it running?): " + ec.message());
        Copy(files / L"README.md", dir / L"README.md");
        MakeDir(dir / L"licenses");
        for (auto& e : fs::directory_iterator(files / L"licenses"))
            Copy(e.path(), dir / L"licenses" / e.path().filename());
        fs::remove_all(temp, ec);
        if (job.shortcut)
            MakeShortcut(exe);
        Log("done");
        g_progress(100, L"Done");
    }

    // Runs Install and returns the error text, empty on success.
    std::wstring TryInstall(const Job& job)
    {
        std::wstring error;
        try
        {
            Install(job);
            return L"";
        }
        catch (const SetupError& e) { error = e.text; }
        catch (const Cancelled&) { error = L"Setup was cancelled."; }
        catch (const std::exception& e) { error = L"Setup stopped: " + Wide(e.what()); }
        Log("stopped: " + Utf8(error));
        std::error_code ec;
        fs::remove_all(job.dir / L"setup_temp", ec);
        return error;
    }

    // ----------------------------------------------------------------------
    // Window
    // ----------------------------------------------------------------------
    enum { kIso = 100, kBrowseIso, kDir, kBrowseDir, kShortcut, kInstall, kClose, kBar, kStatus };
    constexpr UINT kMsgProgress = WM_APP + 1, kMsgDone = WM_APP + 2;
    HWND g_window;
    std::thread g_worker;
    bool g_running = false, g_installed = false, g_closeWhenDone = false, g_updating = false;
    int g_dpi = 96;

    std::wstring Text(int id)
    {
        HWND h = GetDlgItem(g_window, id);
        std::wstring s(size_t(GetWindowTextLengthW(h)) + 1, L'\0');
        s.resize(size_t(GetWindowTextW(h, s.data(), int(s.size()))));
        return s;
    }
    fs::path PathFrom(int id)
    {
        std::wstring s = Wide(Trim(Utf8(Text(id))));
        std::erase(s, L'"');
        return s;
    }

    fs::path Browse(bool folder)
    {
        fs::path result;
        IFileOpenDialog* dialog = nullptr;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, reinterpret_cast<void**>(&dialog))))
            return result;
        if (folder)
        {
            DWORD options = 0;
            dialog->GetOptions(&options);
            dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
            dialog->SetTitle(L"Choose where to install");
        }
        else
        {
            const COMDLG_FILTERSPEC types[] = { { L"Disc image (*.iso)", L"*.iso" }, { L"All files", L"*.*" } };
            dialog->SetFileTypes(2, types);
            dialog->SetTitle(L"Choose your Vampire Rain disc image");
        }
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->Show(g_window)) && SUCCEEDED(dialog->GetResult(&item)))
        {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
            {
                result = path;
                CoTaskMemFree(path);
            }
            item->Release();
        }
        dialog->Release();
        return result;
    }

    void UpdateControls()
    {
        bool update = HasGame(PathFrom(kDir));
        for (int id : { kDir, kBrowseDir, kShortcut, kInstall })
            EnableWindow(GetDlgItem(g_window, id), !g_running);
        for (int id : { kIso, kBrowseIso })
            EnableWindow(GetDlgItem(g_window, id), !g_running && !update);
        if (!g_running && !g_installed)
        {
            SetDlgItemTextW(g_window, kInstall, update ? L"&Update" : L"&Install");
            SetDlgItemTextW(g_window, kStatus, update ? L"This folder already has the game. Its files, saves, settings and mods are kept."
                                                      : L"Needs about 9 GB of free space. Takes about 10 to 30 minutes.");
        }
        SetDlgItemTextW(g_window, kClose, g_running ? L"Cancel" : L"Close");
    }

    void StartInstall(DWORD waitFor = 0)
    {
        Job job;
        job.waitFor = waitFor;
        job.iso = PathFrom(kIso);
        job.dir = PathFrom(kDir);
        job.shortcut = IsDlgButtonChecked(g_window, kShortcut) == BST_CHECKED;
        if (!job.dir.is_absolute())
        {
            MessageBoxW(g_window, L"Choose a folder to install into, such as C:\\Games\\Vampire Rain.", kTitle, MB_ICONINFORMATION);
            return;
        }
        if (g_worker.joinable())
            g_worker.join();
        g_cancel = false;
        g_running = true;
        g_installed = false;
        UpdateControls();
        g_progress = [](int percent, const std::wstring& text) {
            PostMessageW(g_window, kMsgProgress, WPARAM(percent), reinterpret_cast<LPARAM>(new std::wstring(text)));
        };
        g_worker = std::thread([job] {
            // Keep the PC awake while this runs.
            SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
            std::wstring error = TryInstall(job);
            SetThreadExecutionState(ES_CONTINUOUS);
            PostMessageW(g_window, kMsgDone, 0, reinterpret_cast<LPARAM>(new std::wstring(error)));
        });
    }

    void RequestClose()
    {
        if (!g_running)
        {
            DestroyWindow(g_window);
            return;
        }
        if (MessageBoxW(g_window, L"Stop installing?", kTitle, MB_YESNO | MB_ICONQUESTION) == IDYES && g_running)
        {
            g_cancel = true;
            g_closeWhenDone = true;
            SetDlgItemTextW(g_window, kStatus, L"Stopping...");
        }
    }

    LRESULT CALLBACK WindowProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_COMMAND:
            switch (LOWORD(wp))
            {
            case kBrowseIso:
                if (fs::path p = Browse(false); !p.empty()) SetDlgItemTextW(h, kIso, p.c_str());
                return 0;
            case kBrowseDir:
                if (fs::path p = Browse(true); !p.empty())
                {
                    // A folder with other things in it gets a subfolder.
                    std::error_code ec;
                    if (!HasGame(p) && !fs::is_empty(p, ec)) p /= L"Vampire Rain";
                    SetDlgItemTextW(h, kDir, p.c_str());
                }
                return 0;
            case kDir:
                if (HIWORD(wp) == EN_CHANGE && g_window)
                {
                    g_installed = false;
                    UpdateControls();
                }
                return 0;
            case kInstall:
                if (g_installed)
                {
                    fs::path dir = PathFrom(kDir);
                    ShellExecuteW(h, L"open", (dir / L"VampireRain.exe").c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
                    DestroyWindow(h);
                }
                else
                    StartInstall();
                return 0;
            case kClose:
            case IDCANCEL:
                RequestClose();
                return 0;
            }
            break;
        case kMsgProgress:
        {
            std::unique_ptr<std::wstring> text(reinterpret_cast<std::wstring*>(lp));
            if (!g_cancel)
            {
                SendDlgItemMessageW(h, kBar, PBM_SETPOS, wp, 0);
                SetDlgItemTextW(h, kStatus, text->c_str());
            }
            return 0;
        }
        case kMsgDone:
        {
            std::unique_ptr<std::wstring> error(reinterpret_cast<std::wstring*>(lp));
            g_running = false;
            g_installed = error->empty();
            if (g_closeWhenDone)
            {
                DestroyWindow(h);
                return 0;
            }
            UpdateControls();
            if (g_installed)
            {
                SetDlgItemTextW(h, kStatus, g_updating ? L"Updated." : L"Installed. You can delete the setup folder and keep the disc image as a backup.");
                SetDlgItemTextW(h, kInstall, L"&Play");
            }
            else
            {
                SendDlgItemMessageW(h, kBar, PBM_SETPOS, 0, 0);
                MessageBoxW(h, (*error + L"\n\nDetails are in setup.log in the install folder.").c_str(), kTitle, MB_ICONERROR);
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        case WM_CLOSE:
            RequestClose();
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

    // `update` (the game's updater): starts on the given install at once.
    int RunWindow(const Job* update)
    {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES };
        InitCommonControlsEx(&icc);
        g_dpi = int(GetDpiForSystem());
        auto px = [](int v) { return MulDiv(v, g_dpi, 96); };

        WNDCLASSW wc = {};
        wc.lpfnWndProc = WindowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        wc.lpszClassName = L"VampireRainSetup";
        RegisterClassW(&wc);
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        RECT rc = { 0, 0, px(560), px(292) };
        AdjustWindowRectExForDpi(&rc, style, FALSE, 0, UINT(g_dpi));
        HWND window = CreateWindowExW(WS_EX_CONTROLPARENT, wc.lpszClassName, kTitle, style, CW_USEDEFAULT, CW_USEDEFAULT,
                                      rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, wc.hInstance, nullptr);
        if (!window)
            return 1;

        NONCLIENTMETRICSW metrics = { sizeof(metrics) };
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, UINT(g_dpi));
        HFONT font = CreateFontIndirectW(&metrics.lfMessageFont);
        auto add = [&](const wchar_t* cls, const wchar_t* text, DWORD s, int id, int x, int y, int w, int hgt, DWORD ex = 0) {
            HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | s, px(x), px(y), px(w), px(hgt), window,
                                     reinterpret_cast<HMENU>(INT_PTR(id)), wc.hInstance, nullptr);
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            return c;
        };
        add(L"STATIC", L"Builds the PC version of Vampire Rain from your own disc image. Nothing is downloaded.", 0, 0, 20, 16, 520, 20);
        add(L"STATIC", L"&Disc image of Vampire Rain (USA, Europe):", 0, 0, 20, 48, 520, 18);
        add(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, kIso, 20, 68, 420, 24, WS_EX_CLIENTEDGE);
        add(L"BUTTON", L"&Browse...", WS_TABSTOP, kBrowseIso, 450, 67, 90, 26);
        add(L"STATIC", L"Install &folder:", 0, 0, 20, 104, 520, 18);
        add(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, kDir, 20, 124, 420, 24, WS_EX_CLIENTEDGE);
        add(L"BUTTON", L"B&rowse...", WS_TABSTOP, kBrowseDir, 450, 123, 90, 26);
        add(L"BUTTON", L"Make a desktop &shortcut", WS_TABSTOP | BS_AUTOCHECKBOX, kShortcut, 20, 160, 300, 20);
        add(PROGRESS_CLASSW, L"", 0, kBar, 20, 192, 520, 16);
        add(L"STATIC", L"", SS_NOPREFIX, kStatus, 20, 216, 520, 20);
        add(L"BUTTON", L"&Install", WS_TABSTOP | BS_DEFPUSHBUTTON, kInstall, 350, 250, 90, 28);
        add(L"BUTTON", L"Close", WS_TABSTOP, kClose, 450, 250, 90, 28);
        CheckDlgButton(window, kShortcut, BST_CHECKED);
        g_window = window;

        // Defaults: a disc image next to setup, and a folder in the user's own.
        std::error_code ec;
        std::vector<fs::path> images;
        for (fs::directory_iterator it(SetupFiles().parent_path(), ec), end; !ec && it != end; it.increment(ec))
            if (_wcsicmp(it->path().extension().c_str(), L".iso") == 0)
                images.push_back(it->path());
        if (images.size() == 1)
            SetDlgItemTextW(window, kIso, images[0].c_str());
        PWSTR home = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &home)))
        {
            SetDlgItemTextW(window, kDir, (fs::path(home) / L"Games" / L"Vampire Rain").c_str());
            CoTaskMemFree(home);
        }
        if (update)
        {
            SetDlgItemTextW(window, kDir, update->dir.c_str());
            CheckDlgButton(window, kShortcut, BST_UNCHECKED);
        }
        UpdateControls();
        ShowWindow(window, SW_SHOWNORMAL);
        SetFocus(GetDlgItem(window, kIso));
        if (update)
        {
            g_updating = true;
            SetForegroundWindow(window);
            StartInstall(update->waitFor);
        }

        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0)
            if (!IsDialogMessageW(window, &msg))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        if (g_worker.joinable())
            g_worker.join();
        return g_installed ? 0 : 1;
    }

    // Without a window (--dir): progress and errors go to the console it was
    // started from, if any.
    int RunCommandLine(const Job& job)
    {
        bool redirected = GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) != FILE_TYPE_UNKNOWN;
        if (!redirected && AttachConsole(ATTACH_PARENT_PROCESS))
            freopen("CONOUT$", "w", stdout);
        static std::mutex mutex;
        g_progress = [](int percent, const std::wstring& text) {
            std::lock_guard lock(mutex);
            printf("[%3d%%] %s\n", percent, Utf8(text).c_str());
            fflush(stdout);
        };
        std::wstring error = TryInstall(job);
        if (!error.empty())
            printf("ERROR: %s\n", Utf8(error).c_str());
        fflush(stdout);
        return error.empty() ? 0 : 1;
    }
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    g_jobObject = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(g_jobObject, JobObjectExtendedLimitInformation, &limits, sizeof(limits));

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    Job job;
    bool update = false;
    std::error_code ec;
    for (int i = 1; i < argc; i++)
    {
        std::wstring a = argv[i];
        if (a == L"--iso" && i + 1 < argc) job.iso = fs::absolute(argv[++i], ec);
        else if (a == L"--dir" && i + 1 < argc) job.dir = fs::absolute(argv[++i], ec);
        else if (a == L"--shortcut") job.shortcut = true;
        else if (a == L"--update") update = true; // from the game: updates --dir, in the window
        else if (a == L"--wait" && i + 1 < argc) job.waitFor = wcstoul(argv[++i], nullptr, 10);
        else
        {
            MessageBoxW(nullptr, L"Options: --iso <disc image> --dir <install folder> [--shortcut]", kTitle, MB_ICONINFORMATION);
            return 2;
        }
    }
    if (job.dir.empty())
        return RunWindow(nullptr);
    return update ? RunWindow(&job) : RunCommandLine(job);
}
