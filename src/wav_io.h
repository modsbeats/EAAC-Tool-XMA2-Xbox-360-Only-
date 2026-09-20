// wav_io.h - minimal RIFF/WAVE 16-bit PCM read & write. No external deps.
#pragma once
#include <cstdint>
#include <vector>
#include <string>

namespace wav {

struct PcmData {
    bool ok = false;
    std::string error;
    int channels = 0;
    int sample_rate = 0;
    std::vector<int16_t> samples; // interleaved
};

// Reads a canonical 16-bit PCM WAV file from disk.
PcmData ReadFile(const std::string& path);

// Writes interleaved 16-bit PCM samples to a canonical WAV file.
bool WriteFile(const std::string& path, const std::vector<int16_t>& samples,
               int channels, int sample_rate, std::string* error = nullptr);

} // namespace wav
