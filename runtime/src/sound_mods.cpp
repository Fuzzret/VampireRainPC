// Sound replacement and recording. See sound_mods.h.
#include "sound_mods.h"
#include "kernel.h"
#include "thread.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <tuple>
#include <unordered_map>

namespace fs = std::filesystem;

namespace soundmods
{
    namespace
    {
        struct Wav
        {
            int rate = 0, channels = 0;
            std::vector<float> samples; // interleaved
        };

        std::mutex g_mutex;
        fs::path g_dir, g_dumpDir;
        std::unordered_map<uint64_t, fs::path> g_files;               // code -> file in mods\sounds
        std::map<std::tuple<uint64_t, int, int>, std::shared_ptr<const std::vector<int16_t>>> g_converted;
        std::atomic<bool> g_any{ false };
        std::atomic<bool> g_recording{ false };
        std::unordered_map<uint64_t, size_t> g_recorded; // sound -> longest recording saved this run (under g_jobMutex)

        // Recordings are written by a background thread, so the decoder never waits on the disk.
        struct Job { uint64_t hash; int rate, channels; std::vector<int16_t> samples; };
        std::mutex g_jobMutex;
        std::condition_variable g_jobCv;
        std::deque<Job> g_jobs;
        bool g_writerStarted = false;

        bool ParseCode(const std::string& name, uint64_t& code)
        {
            if (name.size() < 16)
                return false;
            for (int i = 0; i < 16; i++)
                if (!std::isxdigit((unsigned char)name[size_t(i)]))
                    return false;
            if (name.size() > 16 && std::isxdigit((unsigned char)name[16]))
                return false;
            code = std::strtoull(name.substr(0, 16).c_str(), nullptr, 16);
            return true;
        }

        std::string CodeName(uint64_t h)
        {
            char b[17];
            snprintf(b, sizeof(b), "%016llx", (unsigned long long)h);
            return b;
        }

        void Scan()
        {
            std::lock_guard lock(g_mutex);
            g_files.clear();
            g_converted.clear();
            std::error_code ec;
            for (auto it = fs::recursive_directory_iterator(g_dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            {
                if (!it->is_regular_file(ec))
                    continue;
                std::string ext = it->path().extension().string();
                std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                uint64_t code;
                if (ext == ".wav" && ParseCode(it->path().filename().string(), code))
                    g_files.emplace(code, it->path()); // (the first one found wins)
            }
            g_any = !g_files.empty();
            LOG("[mods] %zu replacement sounds in %s", g_files.size(), g_dir.string().c_str());
        }

        uint16_t Le16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
        uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }

        // RIFF WAVE: 8/16/24/32-bit integer PCM or 32/64-bit float, any rate, any channel count.
        bool LoadWav(const fs::path& path, Wav& out, std::string& error)
        {
            std::ifstream in(path, std::ios::binary);
            std::vector<uint8_t> d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (d.size() < 12 || memcmp(d.data(), "RIFF", 4) || memcmp(d.data() + 8, "WAVE", 4))
            {
                error = "not a WAV file";
                return false;
            }
            int format = 0, channels = 0, bits = 0;
            uint32_t rate = 0;
            const uint8_t* data = nullptr;
            size_t dataSize = 0;
            for (size_t p = 12; p + 8 <= d.size();)
            {
                uint32_t size = Le32(&d[p + 4]);
                size_t body = p + 8, avail = std::min<size_t>(size, d.size() - body);
                if (!memcmp(&d[p], "fmt ", 4) && avail >= 16)
                {
                    format = Le16(&d[body]);
                    channels = Le16(&d[body + 2]);
                    rate = Le32(&d[body + 4]);
                    bits = Le16(&d[body + 14]);
                    if (format == 0xFFFE && avail >= 26)
                        format = Le16(&d[body + 24]); // WAVE_FORMAT_EXTENSIBLE: the sub-format's first two bytes
                }
                else if (!memcmp(&d[p], "data", 4))
                {
                    data = &d[body];
                    dataSize = avail;
                }
                p = body + size + (size & 1);
            }
            if (!data || channels < 1 || !rate)
            {
                error = "no audio data in the file";
                return false;
            }
            bool isFloat = format == 3;
            if (!((format == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) || (isFloat && (bits == 32 || bits == 64))))
            {
                error = "unsupported sample format (use 16-bit PCM or 32-bit float)";
                return false;
            }
            size_t bytes = size_t(bits / 8), frames = dataSize / (bytes * size_t(channels));
            out.rate = int(rate);
            out.channels = channels;
            out.samples.resize(frames * size_t(channels));
            for (size_t i = 0; i < out.samples.size(); i++)
            {
                const uint8_t* s = data + i * bytes;
                float v;
                if (isFloat && bits == 32) { memcpy(&v, s, 4); }
                else if (isFloat) { double x; memcpy(&x, s, 8); v = float(x); }
                else if (bits == 8) v = (float(s[0]) - 128.0f) / 128.0f;
                else if (bits == 16) v = float(int16_t(Le16(s))) / 32768.0f;
                else if (bits == 24) v = float(int32_t(uint32_t(s[0] << 8) | uint32_t(s[1] << 16) | uint32_t(s[2]) << 24) >> 8) / 8388608.0f;
                else v = float(double(int32_t(Le32(s))) / 2147483648.0);
                out.samples[i] = std::isfinite(v) ? v : 0.0f;
            }
            return true;
        }

        // To the decoder's rate and channel count (linear interpolation; mono
        // is copied to both sides, more than two channels are folded into two).
        std::vector<int16_t> Convert(const Wav& w, int rate, int channels)
        {
            size_t inFrames = w.samples.size() / size_t(w.channels);
            auto at = [&](size_t frame, int ch) -> float {
                frame = std::min(frame, inFrames ? inFrames - 1 : 0);
                const float* f = &w.samples[frame * size_t(w.channels)];
                if (w.channels == 1)
                    return f[0];
                if (channels == 1)
                {
                    float sum = 0;
                    for (int c = 0; c < w.channels; c++)
                        sum += f[c];
                    return sum / float(w.channels);
                }
                if (w.channels == 2)
                    return f[ch];
                float sum = 0;
                int n = 0;
                for (int c = ch; c < w.channels; c += 2, n++)
                    sum += f[c];
                return sum / float(n);
            };
            double step = double(w.rate) / double(rate);
            size_t outFrames = inFrames ? size_t(double(inFrames) / step) : 0;
            std::vector<int16_t> out(outFrames * size_t(channels));
            for (size_t i = 0; i < outFrames; i++)
            {
                double pos = double(i) * step;
                size_t i0 = size_t(pos);
                float t = float(pos - double(i0));
                for (int c = 0; c < channels; c++)
                {
                    float v = at(i0, c) * (1.0f - t) + at(i0 + 1, c) * t;
                    out[i * size_t(channels) + size_t(c)] = int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
                }
            }
            return out;
        }

        void WriteWav(const fs::path& path, int rate, int channels, const std::vector<int16_t>& s)
        {
            std::ofstream o(path, std::ios::binary);
            auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; i++) o.put(char(v >> (8 * i))); };
            auto u16 = [&](uint16_t v) { o.put(char(v)); o.put(char(v >> 8)); };
            uint32_t bytes = uint32_t(s.size() * 2);
            o.write("RIFF", 4); u32(36 + bytes); o.write("WAVE", 4);
            o.write("fmt ", 4); u32(16); u16(1); u16(uint16_t(channels)); u32(uint32_t(rate));
            u32(uint32_t(rate * channels * 2)); u16(uint16_t(channels * 2)); u16(16);
            o.write("data", 4); u32(bytes);
            for (int16_t v : s)
                u16(uint16_t(v));
        }

        void WriterThread()
        {
            for (;;)
            {
                Job job;
                {
                    std::unique_lock lock(g_jobMutex);
                    g_jobCv.wait(lock, [] { return !g_jobs.empty(); });
                    job = std::move(g_jobs.front());
                    g_jobs.pop_front();
                }
                fs::path p = g_dumpDir / (CodeName(job.hash) + ".wav");
                std::error_code ec;
                fs::create_directories(g_dumpDir, ec);
                WriteWav(p, job.rate, job.channels, job.samples);
                LOG("[mods] recorded sound %s (%.2f s, %d Hz, %s)", p.filename().string().c_str(),
                    double(job.samples.size()) / job.channels / job.rate, job.rate, job.channels == 2 ? "stereo" : "mono");
            }
        }
    }

    void Init(const fs::path& soundsDir, const fs::path& dumpDir, bool record)
    {
        g_dir = soundsDir;
        g_dumpDir = dumpDir;
        Scan();
        SetRecording(record);
    }

    void Reload() { Scan(); }

    bool Active() { return g_any.load(std::memory_order_relaxed) || g_recording.load(std::memory_order_relaxed); }
    bool Recording() { return g_recording.load(std::memory_order_relaxed); }

    void SetRecording(bool on)
    {
        g_recording = on;
        if (on)
            LOG("[mods] recording sounds to %s (F9 stops)", g_dumpDir.string().c_str());
        else
            LOG("[mods] sound recording off");
    }

    uint64_t Hash(const uint8_t* data, size_t size)
    {
        // 64-bit FNV-1a over 8-byte words, then a final mix. Only has to be
        // stable and spread well; the inputs are whole XMA buffers.
        uint64_t h = 0xCBF29CE484222325ull ^ (uint64_t(size) * 0x9E3779B97F4A7C15ull);
        size_t i = 0;
        for (; i + 8 <= size; i += 8)
        {
            uint64_t w;
            memcpy(&w, data + i, 8);
            h = (h ^ w) * 0x100000001B3ull;
            h ^= h >> 29;
        }
        for (; i < size; i++)
            h = (h ^ data[i]) * 0x100000001B3ull;
        h ^= h >> 33;
        h *= 0xFF51AFD7ED558CCDull;
        h ^= h >> 33;
        return h;
    }

    std::shared_ptr<const std::vector<int16_t>> Find(uint64_t hash, int rate, int channels)
    {
        if (!g_any.load(std::memory_order_relaxed))
            return nullptr;
        fs::path path;
        {
            std::lock_guard lock(g_mutex);
            auto c = g_converted.find({ hash, rate, channels });
            if (c != g_converted.end())
                return c->second;
            auto f = g_files.find(hash);
            if (f == g_files.end())
                return nullptr;
            path = f->second;
        }
        Wav wav;
        std::string error;
        std::shared_ptr<const std::vector<int16_t>> result;
        if (LoadWav(path, wav, error))
        {
            result = std::make_shared<const std::vector<int16_t>>(Convert(wav, rate, channels));
            LOG("[mods] using %s for sound %s (%.2f s)", path.filename().string().c_str(), CodeName(hash).c_str(),
                double(wav.samples.size()) / wav.channels / wav.rate);
        }
        else
            LOG("[mods] can't use %s: %s", path.filename().string().c_str(), error.c_str());
        std::lock_guard lock(g_mutex);
        if (!result)
            g_files.erase(hash); // don't try again until F10
        else
            g_converted[{ hash, rate, channels }] = result;
        return result;
    }

    void SaveRecording(uint64_t hash, int rate, int channels, std::vector<int16_t> samples)
    {
        if (samples.empty() || rate <= 0 || channels <= 0)
            return;
        std::lock_guard lock(g_jobMutex);
        auto best = g_recorded.find(hash);
        if (best == g_recorded.end())
        {
            // Keep files from earlier runs (they may have been edited).
            std::error_code ec;
            if (fs::exists(g_dumpDir / (CodeName(hash) + ".wav"), ec))
            {
                g_recorded[hash] = SIZE_MAX;
                return;
            }
        }
        else if (best->second >= samples.size())
            return;
        g_recorded[hash] = samples.size();
        if (!g_writerStarted)
        {
            g_writerStarted = true;
            StartHostThread(WriterThread, 1 << 20);
        }
        if (g_jobs.size() < 256)
            g_jobs.push_back({ hash, rate, channels, std::move(samples) });
        g_jobCv.notify_one();
    }
}
