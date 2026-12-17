// Sound replacement (mods\sounds) and recording (mods\dump\sounds).
//
// The game plays its sounds through the XMA decoder (xma.cpp): it points a
// decoder context at a buffer of XMA data and the decoder writes PCM. Each
// buffer is identified by a 64-bit hash of its XMA data, written as 16 hex
// digits - the same idea as texture mods. While recording (F9), the decoder
// saves what each new buffer decodes to as <code>.wav; a .wav in mods\sounds
// whose name starts with that code is played in its place. The game still
// decides when a sound starts, loops and stops, so a replacement plays for
// as long as the original (cut if longer, silence after it if shorter).
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace soundmods
{
    void Init(const std::filesystem::path& soundsDir, const std::filesystem::path& dumpDir, bool record);
    // Rescans mods\sounds (F10).
    void Reload();

    // True when there are replacement sounds or recording is on (so the
    // decoder only hashes its buffers when that's needed).
    bool Active();
    bool Recording();
    void SetRecording(bool on);

    uint64_t Hash(const uint8_t* data, size_t size);

    // The replacement for a sound, as 16-bit samples (interleaved when
    // `channels` is 2) at `rate`, or null if there is none.
    std::shared_ptr<const std::vector<int16_t>> Find(uint64_t hash, int rate, int channels);

    // Saves a decoded sound as mods\dump\sounds\<code>.wav (in the
    // background). A sound that was cut short is saved again when it plays
    // for longer; a file that was there before this run is kept.
    void SaveRecording(uint64_t hash, int rate, int channels, std::vector<int16_t> samples);
}
