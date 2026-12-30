// Voice chat: the console's headset functions (XamVoice*), with the PC's
// microphone and speakers instead of a headset.
//
// The game's voice library (XHV) does the rest: it sends the recorded packets
// to the other players over its own sockets, so they go over the LAN or the
// internet tunnel like everything else, and mixes what arrives.
//
// XamVoiceSubmitPacket(handle, direction, packet*), 0 = play, 1 = record:
//   +0  status: 0x103 while we have it, then 0 (or an error)
//   +4  bytes done    +8  buffer    +12 buffer size
//   +20 format: 0 = 16-bit PCM, 1 = 4-bit ADPCM, 2 = 8-bit
// All of it is mono: 16 kHz recorded, 8 kHz played. The game encodes what it plays as ADPCM, so that
// is decoded with the game's own codec function. A record packet asks for
// ADPCM, but its buffer has room for the PCM (four times the size) because
// the game expands it in place, and it takes a packet that already is PCM.
//
// Off by default (settings: voice_chat). The microphone is only open while
// the game has a voice handle, which it creates for online play.
#include "kernel.h"
#include "memory.h"
#include "settings.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <xaudio2.h>
#define VR_HAVE_VOICE
#elif defined(VR_HAVE_SDL)
#include <SDL3/SDL.h>
#include <atomic>
#define VR_HAVE_VOICE
#endif

namespace
{
    constexpr uint32_t kStatus = 0, kDone = 4, kBuffer = 8, kSize = 12, kFormat = 20;
    constexpr uint32_t kFormatPcm = 0, kFormatAdpcm = 1;
    constexpr uint32_t kHandle = 0x564F4943;
    constexpr uint32_t E_NOT_CONNECTED = 0x8007048F; // HRESULT of ERROR_DEVICE_NOT_CONNECTED

#ifdef VR_HAVE_VOICE
    constexpr uint32_t kRate = 16000, kPlayRate = 8000;
    // The codec's initial state (54 bytes) and codec function in the game:
    // (decode, 4-bit code, int16* out, state*).
    constexpr uint32_t kCodecInit = 0x820AA064, kCodecStateSize = 54;

    std::mutex g_mutex; // everything below
    bool g_open = false;
    uint32_t g_session = 0;             // tells an old microphone thread to stop
    std::deque<uint32_t> g_recording;   // guest packets waiting for sound
    std::map<uint64_t, uint32_t> g_playing;
    uint64_t g_nextPlay = 1;
    uint32_t g_codecState = 0;          // guest memory: state, then the output sample
    std::vector<int16_t> g_mic;         // recorded, not handed to the game yet
    uint64_t g_recorded = 0, g_played = 0;

    // Gives a packet back to the game. The status goes last: the game's
    // thread may look at the packet at any moment.
    void Complete(uint32_t packet, uint32_t done, uint32_t status)
    {
        Store32(packet + kDone, done);
        std::atomic_thread_fence(std::memory_order_release);
        Store32(packet + kStatus, status);
    }

    // Loudness and pitch of a packet, for the log (--verbose).
    void LogLevel(const char* what, uint64_t count, const int16_t* s, size_t n, uint32_t rate)
    {
        if (!g_verbose || count % 250 != 1 || !n) // every 5 seconds
            return;
        int peak = 0, crossings = 0;
        for (size_t i = 0; i < n; i++)
        {
            peak = std::max(peak, std::abs(int(s[i])));
            crossings += i && (s[i] >= 0) != (s[i - 1] >= 0);
        }
        LOG("[voice] %s packet %llu: %zu samples, peak %d, about %d Hz", what, (unsigned long long)count, n, peak,
            int(crossings * uint64_t(rate) / (2 * n)));
    }

    // ---- Playback ----
    // What is being played, and the number of its packet in g_playing.
    using Sound = std::pair<uint64_t, std::vector<int16_t>>;

    // The output is done with it (or was cleared).
    void Played(Sound* finished)
    {
        std::unique_ptr<Sound> sound(finished);
        std::lock_guard lock(g_mutex);
        auto it = g_playing.find(sound->first);
        if (it == g_playing.end())
            return; // the voice was closed: the packet's memory may be gone
        Complete(it->second, Load32(it->second + kSize), STATUS_SUCCESS);
        g_playing.erase(it);
    }

#ifdef _WIN32
    struct PlayCallback : IXAudio2VoiceCallback
    {
        void STDMETHODCALLTYPE OnBufferEnd(void* context) noexcept override
        {
            Played(static_cast<Sound*>(context));
        }
        void STDMETHODCALLTYPE OnStreamEnd() noexcept override {}
        void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() noexcept override {}
        void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) noexcept override {}
        void STDMETHODCALLTYPE OnBufferStart(void*) noexcept override {}
        void STDMETHODCALLTYPE OnLoopEnd(void*) noexcept override {}
        void STDMETHODCALLTYPE OnVoiceError(void*, HRESULT) noexcept override {}
    };
    PlayCallback g_playCallback;
    IXAudio2SourceVoice* g_voice = nullptr;

    // Made once and kept: destroying a voice waits for its callbacks.
    void OpenOutput()
    {
        static bool tried = false;
        if (tried)
            return;
        tried = true;
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IXAudio2* audio = nullptr;
        IXAudio2MasteringVoice* master = nullptr;
        WAVEFORMATEX f = { WAVE_FORMAT_PCM, 1, kPlayRate, kPlayRate * 2, 2, 16, 0 };
        if (FAILED(XAudio2Create(&audio, 0, XAUDIO2_DEFAULT_PROCESSOR)) || FAILED(audio->CreateMasteringVoice(&master)) ||
            FAILED(audio->CreateSourceVoice(&g_voice, &f, 0, XAUDIO2_DEFAULT_FREQ_RATIO, &g_playCallback)))
        {
            g_voice = nullptr;
            LOG("[voice] no audio output: other players can't be heard");
            return;
        }
        g_voice->Start();
    }

    // Takes the sound over if it returns true. g_mutex must not be held.
    bool Play(Sound* sound)
    {
        XAUDIO2_BUFFER b = {};
        b.AudioBytes = UINT32(sound->second.size() * 2);
        b.pAudioData = reinterpret_cast<const BYTE*>(sound->second.data());
        b.pContext = sound;
        return SUCCEEDED(g_voice->SubmitSourceBuffer(&b));
    }

    void StopPlaying()
    {
        g_voice->Stop();
        g_voice->FlushSourceBuffers();
        g_voice->Start();
    }
#else
    SDL_AudioStream* g_voice = nullptr;

    void OpenOutput()
    {
        static bool tried = false;
        if (tried)
            return;
        tried = true;
        const SDL_AudioSpec spec = { SDL_AUDIO_S16LE, 1, int(kPlayRate) };
        if (SDL_InitSubSystem(SDL_INIT_AUDIO))
            g_voice = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
        if (!g_voice || !SDL_ResumeAudioStreamDevice(g_voice))
        {
            LOG("[voice] no audio output (%s): other players can't be heard", SDL_GetError());
            SDL_DestroyAudioStream(g_voice);
            g_voice = nullptr;
        }
    }

    // Takes the sound over if it returns true. g_mutex must not be held: SDL
    // calls back with its own lock taken.
    bool Play(Sound* sound)
    {
        return SDL_PutAudioStreamDataNoCopy(g_voice, sound->second.data(), int(sound->second.size() * 2),
            [](void* context, const void*, int) { Played(static_cast<Sound*>(context)); }, sound);
    }

    void StopPlaying() { SDL_ClearAudioStream(g_voice); }
#endif

    std::vector<int16_t> DecodeAdpcm(PPCContext& ctx, uint8_t* base, uint32_t buffer, uint32_t size)
    {
        std::vector<int16_t> pcm;
        pcm.reserve(size_t(size) * 2);
        // The codec runs on this (guest) thread, below the caller's stack frame.
        auto codec = std::make_unique<PPCContext>(ctx);
        codec->r1.u64 = (ctx.r1.u32 - 0x200) & ~0xFu;
        const uint32_t out = g_codecState + 64;
        for (uint32_t i = 0; i < size * 2; i++)
        {
            uint8_t both = Load8(buffer + i / 2);
            codec->r3.u64 = 1;
            codec->r4.u64 = (i & 1) ? both >> 4 : both & 0xF; // low half first
            codec->r5.u64 = out;
            codec->r6.u64 = g_codecState;
            sub_824EC360(*codec, base);
            pcm.push_back(int16_t(std::clamp(int(int16_t(Load16(out))) * 4, -32768, 32767)));
        }
        return pcm;
    }

    // ---- Microphone ----
    // Hands recorded sound to the waiting packets. Called with g_mutex held.
    void FillPackets()
    {
        size_t used = 0;
        while (!g_recording.empty())
        {
            uint32_t packet = g_recording.front();
            uint32_t bytes = Load32(packet + kSize);
            if (Load32(packet + kFormat) != kFormatPcm)
                bytes *= 4; // the room there is for PCM
            size_t samples = bytes / 2;
            if (g_mic.size() - used < samples)
                break;
            uint32_t buffer = Load32(packet + kBuffer);
            for (size_t i = 0; i < samples; i++)
                Store16(buffer + uint32_t(i) * 2, uint16_t(g_mic[used + i]));
            LogLevel("recorded", ++g_recorded, g_mic.data() + used, samples, kRate);
            used += samples;
            Store32(packet + kSize, bytes);
            Store32(packet + kFormat, kFormatPcm);
            Complete(packet, bytes, STATUS_SUCCESS);
            g_recording.pop_front();
        }
        g_mic.erase(g_mic.begin(), g_mic.begin() + std::ptrdiff_t(used));
        // The game stopped asking for a while: drop old sound, don't fall behind.
        const size_t keep = kRate / 5;
        if (g_mic.size() > keep)
            g_mic.erase(g_mic.begin(), g_mic.end() - std::ptrdiff_t(keep));
    }

#ifdef _WIN32
    template <class T> struct Com
    {
        T* p = nullptr;
        ~Com() { if (p) p->Release(); }
        T* operator->() const { return p; }
    };

    // The default communications microphone, converted to 16 kHz mono by
    // Windows. Adds what it recorded since the last call to `out`.
    struct Microphone
    {
        Com<IMMDeviceEnumerator> devices;
        Com<IMMDevice> device;
        Com<IAudioClient> client;
        Com<IAudioCaptureClient> capture;

        HRESULT Open()
        {
            WAVEFORMATEX f = { WAVE_FORMAT_PCM, 1, kRate, kRate * 2, 2, 16, 0 };
            HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices.p));
            if (SUCCEEDED(hr)) hr = devices->GetDefaultAudioEndpoint(eCapture, eCommunications, &device.p);
            if (SUCCEEDED(hr)) hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client.p));
            if (SUCCEEDED(hr))
                hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                        1000000 /* 100 ms */, 0, &f, nullptr);
            if (SUCCEEDED(hr)) hr = client->GetService(IID_PPV_ARGS(&capture.p));
            if (SUCCEEDED(hr)) hr = client->Start();
            return hr;
        }

        HRESULT Read(std::vector<int16_t>& out)
        {
            for (;;)
            {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                HRESULT hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if (FAILED(hr) || hr == AUDCLNT_S_BUFFER_EMPTY)
                    return hr;
                const int16_t* s = reinterpret_cast<const int16_t*>(data);
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
                    out.insert(out.end(), frames, 0);
                else
                    out.insert(out.end(), s, s + frames);
                capture->ReleaseBuffer(frames);
            }
        }
    };
#else
    using HRESULT = int;
    constexpr HRESULT S_OK = 0, E_FAIL = -1;
    constexpr bool SUCCEEDED(HRESULT hr) { return hr >= 0; }
    constexpr bool FAILED(HRESULT hr) { return hr < 0; }

    // The default microphone; SDL converts, and follows the default device.
    struct Microphone
    {
        SDL_AudioStream* stream = nullptr;
        ~Microphone() { SDL_DestroyAudioStream(stream); }

        HRESULT Open()
        {
            const SDL_AudioSpec spec = { SDL_AUDIO_S16LE, 1, int(kRate) };
            if (SDL_InitSubSystem(SDL_INIT_AUDIO))
                stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &spec, nullptr, nullptr);
            return stream && SDL_ResumeAudioStreamDevice(stream) ? S_OK : E_FAIL;
        }

        HRESULT Read(std::vector<int16_t>& out)
        {
            int16_t part[1024];
            int bytes;
            while ((bytes = SDL_GetAudioStreamData(stream, part, sizeof(part))) > 0)
                out.insert(out.end(), part, part + bytes / 2);
            return bytes < 0 ? E_FAIL : S_OK;
        }
    };
#endif

    void MicrophoneThread(uint32_t session)
    {
        using clock = std::chrono::steady_clock;
#ifdef _WIN32
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
        // For testing without a microphone: a tone of this many Hz.
        const char* toneText = getenv("VR_VOICE_TONE");
        const double tone = toneText ? atof(toneText) : 0;
        uint64_t made = 0; // samples made up here (tone, or silence without a microphone)
        auto start = clock::now(), retry = start;
        std::unique_ptr<Microphone> mic;
        HRESULT lastError = S_OK;
        std::vector<int16_t> sound;
        for (;;)
        {
            sound.clear();
            if (!tone && !mic && clock::now() >= retry)
            {
                mic = std::make_unique<Microphone>();
                HRESULT hr = mic->Open();
                if (SUCCEEDED(hr))
                    LOG("[voice] microphone on");
                else
                {
                    mic.reset();
                    if (hr != lastError)
#ifdef _WIN32
                        LOG("[voice] no microphone (%08X)%s; you can still hear others", unsigned(hr),
                            hr == E_ACCESSDENIED ? ": Windows' privacy settings don't let desktop apps use it" : "");
#else
                        LOG("[voice] no microphone (%s); you can still hear others", SDL_GetError());
#endif
                    retry = clock::now() + std::chrono::seconds(3);
                    start = clock::now();
                    made = 0;
                }
                lastError = hr;
            }
            if (mic)
            {
                if (FAILED(mic->Read(sound)))
                {
                    mic.reset(); // unplugged, or the default device changed
                    start = retry = clock::now();
                    made = 0;
                }
            }
            else
            {
                uint64_t due = uint64_t(std::chrono::duration<double>(clock::now() - start).count() * kRate);
                for (; made < due; made++)
                    sound.push_back(int16_t(tone ? 8000.0 * std::sin(2 * 3.14159265358979 * tone * double(made) / kRate) : 0.0));
            }
            {
                std::lock_guard lock(g_mutex);
                if (!g_open || g_session != session)
                    break;
                g_mic.insert(g_mic.end(), sound.begin(), sound.end());
                FillPackets();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (mic)
            LOG("[voice] microphone off");
        mic.reset();
#ifdef _WIN32
        CoUninitialize();
#endif
    }
#endif
}

GUEST_IMPORT(XamVoiceCreate)
{
    // (user, max packets, handle*). Without a handle the game goes on
    // without voice, as it does when there is no headset.
    uint32_t user = ARG32(0), handle = ARG32(2);
    if (handle)
        Store32(handle, 0);
#ifdef VR_HAVE_VOICE
    if (user == 0 && handle && settings::Get().voiceChat)
    {
        OpenOutput();
        uint32_t session;
        {
            std::lock_guard lock(g_mutex);
            if (!g_codecState)
                g_codecState = mem::g_systemHeap.Alloc(80);
            if (!g_codecState)
                RETURN(STATUS_NO_MEMORY);
            memcpy(GuestToHost(g_codecState), GuestToHost(kCodecInit), kCodecStateSize);
            g_mic.clear();
            g_recorded = g_played = 0;
            g_open = true;
            session = ++g_session;
        }
        std::thread(MicrophoneThread, session).detach();
        Store32(handle, kHandle);
        LOG("[voice] voice chat started");
    }
#else
    (void)user;
#endif
    RETURN(0);
}

GUEST_IMPORT(XamVoiceClose)
{
#ifdef VR_HAVE_VOICE
    {
        // The game frees the packets after this, so give them all back now.
        std::lock_guard lock(g_mutex);
        if (g_open)
            LOG("[voice] voice chat stopped (%llu packets recorded, %llu played)", (unsigned long long)g_recorded, (unsigned long long)g_played);
        g_open = false;
        for (uint32_t packet : g_recording)
            Complete(packet, 0, 0xC0000120); // STATUS_CANCELLED
        for (auto& p : g_playing)
            Complete(p.second, 0, 0xC0000120);
        g_recording.clear();
        g_playing.clear();
    }
    if (g_voice)
        StopPlaying();
#endif
    RETURN(0);
}

GUEST_IMPORT(XamVoiceHeadsetPresent)
{
#ifdef VR_HAVE_VOICE
    std::lock_guard lock(g_mutex);
    RETURN(ARG32(0) == kHandle && g_open ? 1 : 0);
#else
    RETURN(0);
#endif
}

GUEST_IMPORT(XamVoiceSubmitPacket)
{
    uint32_t direction = ARG32(1), packet = ARG32(2);
    if (ARG32(0) != kHandle || !packet)
        RETURN(E_NOT_CONNECTED);
#ifdef VR_HAVE_VOICE
    if (direction == 1)
    {
        std::lock_guard lock(g_mutex);
        if (!g_open)
            RETURN(E_NOT_CONNECTED);
        Store32(packet + kDone, 0);
        Store32(packet + kStatus, STATUS_PENDING);
        g_recording.push_back(packet);
        RETURN(0);
    }
    uint32_t buffer = Load32(packet + kBuffer), size = Load32(packet + kSize);
    auto* sound = new Sound();
    std::unique_lock lock(g_mutex);
    if (!g_open || !g_voice)
    {
        delete sound;
        RETURN(E_NOT_CONNECTED);
    }
    if (Load32(packet + kFormat) == kFormatAdpcm)
        sound->second = DecodeAdpcm(ctx, base, buffer, size);
    else
        for (uint32_t i = 0; i + 1 < size; i += 2)
            sound->second.push_back(int16_t(Load16(buffer + i)));
    LogLevel("played", ++g_played, sound->second.data(), sound->second.size(), kPlayRate);
    const uint64_t number = sound->first = g_nextPlay++;
    Store32(packet + kDone, 0);
    Store32(packet + kStatus, STATUS_PENDING);
    g_playing[sound->first] = packet;
    lock.unlock();
    if (sound->second.empty() || !Play(sound))
    {
        delete sound;
        lock.lock();
        if (g_playing.erase(number)) // not if the voice was closed meanwhile
            Complete(packet, size, STATUS_SUCCESS);
    }
    RETURN(0);
#else
    (void)direction;
    RETURN(E_NOT_CONNECTED);
#endif
}
