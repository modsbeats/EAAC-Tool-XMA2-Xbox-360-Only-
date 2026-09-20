#include "xma2_bridge.h"
#include "process_util.h"
#include "wav_io.h"
#include <cstring>
#include <cstdio>

namespace xma2 {

namespace {
void PutU32LE(std::vector<uint8_t>& v, uint32_t val) {
    v.push_back(uint8_t(val)); v.push_back(uint8_t(val >> 8));
    v.push_back(uint8_t(val >> 16)); v.push_back(uint8_t(val >> 24));
}
void PutU16LE(std::vector<uint8_t>& v, uint16_t val) {
    v.push_back(uint8_t(val)); v.push_back(uint8_t(val >> 8));
}
void PutU8(std::vector<uint8_t>& v, uint8_t val) { v.push_back(val); }

// Speaker position masks, from xma2defs.h / audiodefs.h (public DirectX
// headers - not proprietary, just channel-mask constants).
uint32_t SpeakerMaskFor(int channels) {
    switch (channels) {
        case 1: return 0x04;                                  // FC
        case 2: return 0x01 | 0x02;                            // FL FR
        case 3: return 0x01 | 0x02 | 0x08;                     // FL FR LFE
        case 4: return 0x01 | 0x02 | 0x10 | 0x20;               // FL FR BL BR
        case 5: return 0x01 | 0x02 | 0x08 | 0x10 | 0x20;        // FL FR LFE BL BR
        case 6: return 0x01 | 0x02 | 0x04 | 0x08 | 0x10 | 0x20; // 5.1
        default: return 0;
    }
}
} // namespace

std::vector<uint8_t> WrapRawXmaAsRiff(const std::vector<uint8_t>& raw_xma,
                                       int32_t sample_count, int channels,
                                       int sample_rate, int block_size,
                                       int block_count) {
    std::vector<uint8_t> buf;
    uint32_t data_size = uint32_t(raw_xma.size());
    int streams = (channels + 1) / 2;
    uint32_t speakers = SpeakerMaskFor(channels);
    uint32_t bytecount = uint32_t(sample_count) * uint32_t(channels) * 2;

    if (block_size <= 0) block_size = 0x8000;
    if (block_count <= 0) {
        block_count = int(data_size / uint32_t(block_size));
        if (data_size % uint32_t(block_size)) block_count++;
    }

    buf.insert(buf.end(), {'R','I','F','F'});
    PutU32LE(buf, 0); // patched below
    buf.insert(buf.end(), {'W','A','V','E'});

    buf.insert(buf.end(), {'f','m','t',' '});
    PutU32LE(buf, 0x34);
    PutU16LE(buf, 0x0166); // WAVE_FORMAT_XMA2
    PutU16LE(buf, uint16_t(channels));
    PutU32LE(buf, uint32_t(sample_rate));
    PutU32LE(buf, uint32_t(sample_rate) * uint32_t(channels) / 2);
    PutU16LE(buf, uint16_t(channels * 2));
    PutU16LE(buf, 16);
    PutU16LE(buf, 0x22);
    PutU16LE(buf, uint16_t(streams));
    PutU32LE(buf, speakers);
    PutU32LE(buf, bytecount);
    PutU32LE(buf, uint32_t(block_size));
    PutU32LE(buf, 0); // play begin
    PutU32LE(buf, 0); // play length
    PutU32LE(buf, 0); // loop begin
    PutU32LE(buf, 0); // loop length
    PutU8(buf, 0);    // loop count
    PutU8(buf, 4);    // encoder version
    PutU16LE(buf, uint16_t(block_count));

    buf.insert(buf.end(), {'d','a','t','a'});
    PutU32LE(buf, data_size);

    uint32_t riff_size = uint32_t(buf.size()) - 8 + data_size;
    buf[4] = uint8_t(riff_size); buf[5] = uint8_t(riff_size >> 8);
    buf[6] = uint8_t(riff_size >> 16); buf[7] = uint8_t(riff_size >> 24);

    buf.insert(buf.end(), raw_xma.begin(), raw_xma.end());
    return buf;
}

DecodeResult DecodeLayerViaFfmpeg(const std::string& ffmpeg_path,
                                   const std::vector<uint8_t>& raw_xma,
                                   int32_t sample_count, int layer_channels,
                                   int sample_rate) {
    DecodeResult result;
    if (!putil::FileExists(ffmpeg_path)) {
        result.error = "ffmpeg.exe not found at: " + ffmpeg_path +
                        " (set the path in Tools > Settings)";
        return result;
    }

    auto riff = WrapRawXmaAsRiff(raw_xma, sample_count, layer_channels, sample_rate);

    std::string in_path = putil::MakeTempFilePath(".xma");
    std::string out_path = putil::MakeTempFilePath(".wav");

    FILE* f = fopen(in_path.c_str(), "wb");
    if (!f) { result.error = "could not create temp file"; return result; }
    fwrite(riff.data(), 1, riff.size(), f);
    fclose(f);

    std::string args = "-y -loglevel error -i \"" + in_path + "\" \"" + out_path + "\"";
    int rc = putil::RunHidden(ffmpeg_path, args);

    if (rc != 0) {
        result.error = "ffmpeg exited with code " + std::to_string(rc);
        remove(in_path.c_str());
        remove(out_path.c_str());
        return result;
    }

    auto pcm = wav::ReadFile(out_path);
    remove(in_path.c_str());
    remove(out_path.c_str());

    if (!pcm.ok) {
        result.error = "ffmpeg produced no usable output: " + pcm.error;
        return result;
    }

    result.ok = true;
    result.samples = std::move(pcm.samples);
    result.channels = pcm.channels;
    result.sample_rate = pcm.sample_rate;
    return result;
}

ChannelConvertResult ConvertAudioViaFfmpeg(const std::string& ffmpeg_path,
                                            const std::vector<int16_t>& pcm,
                                            int channels, int sample_rate,
                                            int target_channels, int target_sample_rate) {
    ChannelConvertResult result;
    if (!putil::FileExists(ffmpeg_path)) {
        result.error = "ffmpeg.exe not found at: " + ffmpeg_path +
                        " (set the path in Tools > Settings)";
        return result;
    }

    std::string in_path = putil::MakeTempFilePath(".wav");
    std::string out_path = putil::MakeTempFilePath(".wav");

    std::string werr;
    if (!wav::WriteFile(in_path, pcm, channels, sample_rate, &werr)) {
        result.error = "could not write temp WAV: " + werr;
        return result;
    }

    std::string args = "-y -loglevel error -i \"" + in_path + "\"";
    if (target_channels > 0) args += " -ac " + std::to_string(target_channels);
    if (target_sample_rate > 0) args += " -ar " + std::to_string(target_sample_rate);
    args += " \"" + out_path + "\"";

    int rc = putil::RunHidden(ffmpeg_path, args);
    remove(in_path.c_str());

    if (rc != 0) {
        result.error = "ffmpeg conversion exited with code " + std::to_string(rc);
        remove(out_path.c_str());
        return result;
    }

    auto converted = wav::ReadFile(out_path);
    remove(out_path.c_str());

    if (!converted.ok) {
        result.error = "ffmpeg produced no usable output: " + converted.error;
        return result;
    }

    result.ok = true;
    result.samples = std::move(converted.samples);
    result.channels = converted.channels;
    result.sample_rate = converted.sample_rate;
    return result;
}

EncodeResult EncodeLayerViaExternalTool(const std::string& encoder_path,
                                         const std::string& encoder_args_template,
                                         const std::vector<int16_t>& pcm,
                                         int channels, int sample_rate) {
    EncodeResult result;
    if (encoder_path.empty()) {
        result.error =
            "No external XMA2 encoder is configured. This app cannot generate real "
            "XMA2 audio itself (no such open-source encoder exists - Microsoft never "
            "released one outside the Xbox 360 XDK). Configure a path to a real XMA2 "
            "encoder binary you legitimately have access to in Tools > Settings, or "
            "use the PCM16BE import option instead, which needs no external tool.";
        return result;
    }
    if (!putil::FileExists(encoder_path)) {
        result.error = "Configured encoder not found at: " + encoder_path;
        return result;
    }

    std::string in_path = putil::MakeTempFilePath(".wav");
    std::string out_path = putil::MakeTempFilePath(".xma");
    std::string werr;
    if (!wav::WriteFile(in_path, pcm, channels, sample_rate, &werr)) {
        result.error = "could not write temp WAV: " + werr;
        return result;
    }

    std::string args = encoder_args_template;
    auto replace_all = [](std::string& s, const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            s.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    replace_all(args, "{in}", "\"" + in_path + "\"");
    replace_all(args, "{out}", "\"" + out_path + "\"");

    int rc = putil::RunHidden(encoder_path, args);
    remove(in_path.c_str());

    if (rc != 0) {
        result.error = "external encoder exited with code " + std::to_string(rc);
        remove(out_path.c_str());
        return result;
    }

    FILE* f = fopen(out_path.c_str(), "rb");
    if (!f) {
        result.error = "external encoder did not produce an output file";
        return result;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> raw_output;
    raw_output.resize(size_t(sz));
    fread(raw_output.data(), 1, raw_output.size(), f);
    fclose(f);
    remove(out_path.c_str());

    // Microsoft's own xma2encode.exe (and most real XMA2 encoders) write a
    // full RIFF/WAVE file with an XMA2WAVEFORMATEX "fmt " chunk, not raw
    // elementary XMA2 bytes - strip it down to just the "data" chunk here,
    // since that's what eaac::BuildEaXmaBlocks() expects. If the output
    // isn't RIFF-wrapped (already elementary), pass it through unchanged.
    if (raw_output.size() >= 12 &&
        memcmp(raw_output.data(), "RIFF", 4) == 0 &&
        memcmp(raw_output.data() + 8, "WAVE", 4) == 0) {
        size_t pos = 12;
        bool found_data = false;
        while (pos + 8 <= raw_output.size()) {
            char id[4];
            memcpy(id, raw_output.data() + pos, 4);
            uint32_t chunk_size = uint32_t(raw_output[pos+4]) | (uint32_t(raw_output[pos+5]) << 8) |
                                   (uint32_t(raw_output[pos+6]) << 16) | (uint32_t(raw_output[pos+7]) << 24);
            size_t body = pos + 8;
            if (body + chunk_size > raw_output.size()) chunk_size = uint32_t(raw_output.size() - body);
            if (memcmp(id, "data", 4) == 0) {
                result.raw_xma.assign(raw_output.begin() + body, raw_output.begin() + body + chunk_size);
                found_data = true;
                break;
            }
            pos = body + chunk_size + (chunk_size & 1);
        }
        if (!found_data) {
            result.error = "external encoder produced a RIFF file with no 'data' chunk "
                            "(unexpected output format - check the encoder's actual output "
                            "manually and adjust xma2_bridge.cpp if needed)";
            return result;
        }
    } else {
        result.raw_xma = std::move(raw_output);
    }

    result.ok = true;
    return result;
}

} // namespace xma2
