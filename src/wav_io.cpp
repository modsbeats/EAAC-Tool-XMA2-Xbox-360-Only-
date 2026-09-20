#include "wav_io.h"
#include <cstdio>
#include <cstring>

namespace wav {

namespace {
uint32_t ReadU32LE(const uint8_t* d) {
    return uint32_t(d[0]) | (uint32_t(d[1]) << 8) | (uint32_t(d[2]) << 16) | (uint32_t(d[3]) << 24);
}
uint16_t ReadU16LE(const uint8_t* d) {
    return uint16_t(d[0]) | (uint16_t(d[1]) << 8);
}
void PutU32LE(std::vector<uint8_t>& v, uint32_t val) {
    v.push_back(uint8_t(val)); v.push_back(uint8_t(val >> 8));
    v.push_back(uint8_t(val >> 16)); v.push_back(uint8_t(val >> 24));
}
void PutU16LE(std::vector<uint8_t>& v, uint16_t val) {
    v.push_back(uint8_t(val)); v.push_back(uint8_t(val >> 8));
}
} // namespace

PcmData ReadFile(const std::string& path) {
    PcmData out;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) { out.error = "could not open file: " + path; return out; }

    std::vector<uint8_t> buf;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 44) { fclose(f); out.error = "file too small to be a WAV"; return out; }
    buf.resize(size_t(sz));
    if (fread(buf.data(), 1, buf.size(), f) != buf.size()) {
        fclose(f); out.error = "read error"; return out;
    }
    fclose(f);

    if (memcmp(buf.data(), "RIFF", 4) != 0 || memcmp(buf.data() + 8, "WAVE", 4) != 0) {
        out.error = "not a RIFF/WAVE file";
        return out;
    }

    size_t pos = 12;
    int channels = 0, sample_rate = 0, bits_per_sample = 0, format_tag = 0;
    const uint8_t* data_ptr = nullptr;
    size_t data_size = 0;

    while (pos + 8 <= buf.size()) {
        char id[5] = {0};
        memcpy(id, buf.data() + pos, 4);
        uint32_t chunk_size = ReadU32LE(buf.data() + pos + 4);
        size_t body = pos + 8;
        if (body + chunk_size > buf.size()) chunk_size = uint32_t(buf.size() - body);

        if (memcmp(id, "fmt ", 4) == 0 && chunk_size >= 16) {
            format_tag = ReadU16LE(buf.data() + body + 0);
            channels = ReadU16LE(buf.data() + body + 2);
            sample_rate = ReadU32LE(buf.data() + body + 4);
            bits_per_sample = ReadU16LE(buf.data() + body + 14);
        } else if (memcmp(id, "data", 4) == 0) {
            data_ptr = buf.data() + body;
            data_size = chunk_size;
        }
        pos = body + chunk_size + (chunk_size & 1); // chunks are word-aligned
    }

    // Accept both plain PCM (format tag 1) and WAVEFORMATEXTENSIBLE
    // (format tag 0xFFFE, used for >2 channel files - including ones this
    // app itself now writes, see wav_io.cpp's WriteFile). We don't
    // validate the sub-format GUID inside the extensible chunk; any
    // 16-bit-per-sample extensible file is treated as PCM, which is true
    // for every file this app produces and virtually everything else in
    // practice.
    if ((format_tag != 1 && format_tag != 0xFFFE) || bits_per_sample != 16) {
        out.error = "only 16-bit PCM WAV is supported for import";
        return out;
    }
    if (!data_ptr || channels <= 0 || sample_rate <= 0) {
        out.error = "missing fmt/data chunk";
        return out;
    }

    out.channels = channels;
    out.sample_rate = sample_rate;
    size_t sample_count = data_size / 2;
    out.samples.resize(sample_count);
    for (size_t i = 0; i < sample_count; i++) {
        out.samples[i] = int16_t(ReadU16LE(data_ptr + i * 2));
    }
    out.ok = true;
    return out;
}

namespace {
// Standard speaker position masks (from the public DirectX audio headers -
// not proprietary, just channel layout constants) for the channel counts
// this format actually produces.
uint32_t SpeakerMaskFor(int channels) {
    switch (channels) {
        case 1: return 0x00000004;                                     // C
        case 2: return 0x00000001 | 0x00000002;                        // FL FR
        case 4: return 0x00000001 | 0x00000002 | 0x00000010 | 0x00000020; // FL FR BL BR
        case 6: return 0x00000001 | 0x00000002 | 0x00000004 | 0x00000008 |
                        0x00000010 | 0x00000020;                        // 5.1
        default: return 0;
    }
}
} // namespace

bool WriteFile(const std::string& path, const std::vector<int16_t>& samples,
               int channels, int sample_rate, std::string* error) {
    if (channels <= 0 || sample_rate <= 0) {
        if (error) *error = "invalid channels/sample_rate";
        return false;
    }
    std::vector<uint8_t> out;
    uint32_t data_size = uint32_t(samples.size() * 2);
    uint16_t block_align = uint16_t(channels * 2);
    uint32_t byte_rate = uint32_t(sample_rate) * block_align;

    // Plain WAVEFORMATEX (format tag 1/PCM) only properly defines mono and
    // stereo - it has no field to say which physical speaker each channel
    // maps to. For more than 2 channels, write a WAVEFORMATEXTENSIBLE
    // "fmt " chunk instead (format tag 0xFFFE + a channel mask + the real
    // PCM sub-format GUID), so real media players know how to route a 4ch
    // or 6ch file instead of guessing or refusing it.
    bool extensible = channels > 2;

    out.insert(out.end(), {'R','I','F','F'});
    PutU32LE(out, 36 + (extensible ? 22 : 0) + data_size);
    out.insert(out.end(), {'W','A','V','E'});
    out.insert(out.end(), {'f','m','t',' '});

    if (!extensible) {
        PutU32LE(out, 16);
        PutU16LE(out, 1); // PCM
        PutU16LE(out, uint16_t(channels));
        PutU32LE(out, uint32_t(sample_rate));
        PutU32LE(out, byte_rate);
        PutU16LE(out, block_align);
        PutU16LE(out, 16);
    } else {
        PutU32LE(out, 40); // WAVEFORMATEXTENSIBLE fmt chunk size
        PutU16LE(out, 0xFFFE); // WAVE_FORMAT_EXTENSIBLE
        PutU16LE(out, uint16_t(channels));
        PutU32LE(out, uint32_t(sample_rate));
        PutU32LE(out, byte_rate);
        PutU16LE(out, block_align);
        PutU16LE(out, 16);
        PutU16LE(out, 22);      // cbSize (extra bytes after this point)
        PutU16LE(out, 16);      // wValidBitsPerSample
        PutU32LE(out, SpeakerMaskFor(channels));
        // SubFormat GUID for PCM: 00000001-0000-0010-8000-00AA00389B71
        static const uint8_t kPcmSubFormat[16] = {
            0x01,0x00,0x00,0x00, 0x00,0x00, 0x10,0x00,
            0x80,0x00, 0x00,0xAA,0x00,0x38,0x9B,0x71
        };
        out.insert(out.end(), kPcmSubFormat, kPcmSubFormat + 16);
    }

    out.insert(out.end(), {'d','a','t','a'});
    PutU32LE(out, data_size);

    size_t header_end = out.size();
    out.resize(header_end + data_size);
    for (size_t i = 0; i < samples.size(); i++) {
        uint16_t s = uint16_t(samples[i]);
        out[header_end + i * 2 + 0] = uint8_t(s);
        out[header_end + i * 2 + 1] = uint8_t(s >> 8);
    }

    FILE* f = fopen(path.c_str(), "wb");
    if (!f) { if (error) *error = "could not create file: " + path; return false; }
    bool okw = fwrite(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    if (!okw && error) *error = "write error";
    return okw;
}

} // namespace wav
