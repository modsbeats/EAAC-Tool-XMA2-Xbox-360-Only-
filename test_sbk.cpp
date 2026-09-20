#include <cstdio>
#include "eaac_core.h"
#include "sbk_container.h"
#include "wav_io.h"

static void PutU32LE(std::vector<uint8_t>& v, uint32_t val) {
    v.push_back(uint8_t(val)); v.push_back(uint8_t(val >> 8));
    v.push_back(uint8_t(val >> 16)); v.push_back(uint8_t(val >> 24));
}
static void PutU16LE(std::vector<uint8_t>& v, uint16_t val) {
    v.push_back(uint8_t(val)); v.push_back(uint8_t(val >> 8));
}
static std::vector<uint8_t> WrapRawXmaAsRiff(const std::vector<uint8_t>& raw, int32_t samples, int ch, int sr) {
    std::vector<uint8_t> buf;
    uint32_t data_size = uint32_t(raw.size());
    int streams = (ch + 1) / 2;
    uint32_t speakers = (ch==1)?0x04:(ch==2)?0x03:0;
    uint32_t bytecount = uint32_t(samples) * uint32_t(ch) * 2;
    int block_size = 0x8000;
    int block_count = int(data_size / block_size) + (data_size % block_size ? 1 : 0);
    buf.insert(buf.end(), {'R','I','F','F'}); PutU32LE(buf, 0); buf.insert(buf.end(), {'W','A','V','E'});
    buf.insert(buf.end(), {'f','m','t',' '}); PutU32LE(buf, 0x34);
    PutU16LE(buf, 0x0166); PutU16LE(buf, uint16_t(ch));
    PutU32LE(buf, uint32_t(sr)); PutU32LE(buf, uint32_t(sr) * uint32_t(ch) / 2);
    PutU16LE(buf, uint16_t(ch * 2)); PutU16LE(buf, 16);
    PutU16LE(buf, 0x22); PutU16LE(buf, uint16_t(streams)); PutU32LE(buf, speakers);
    PutU32LE(buf, bytecount); PutU32LE(buf, uint32_t(block_size));
    PutU32LE(buf, 0); PutU32LE(buf, 0); PutU32LE(buf, 0); PutU32LE(buf, 0);
    buf.push_back(0); buf.push_back(4); PutU16LE(buf, uint16_t(block_count));
    buf.insert(buf.end(), {'d','a','t','a'}); PutU32LE(buf, data_size);
    uint32_t rs = uint32_t(buf.size()) - 8 + data_size;
    buf[4]=uint8_t(rs); buf[5]=uint8_t(rs>>8); buf[6]=uint8_t(rs>>16); buf[7]=uint8_t(rs>>24);
    buf.insert(buf.end(), raw.begin(), raw.end());
    return buf;
}
static bool DecodeLayer(const std::vector<uint8_t>& raw, int32_t samples, int ch, int sr, std::vector<int16_t>* out) {
    auto riff = WrapRawXmaAsRiff(raw, samples, ch, sr);
    FILE* f = fopen("/tmp/_sbk.xma", "wb");
    fwrite(riff.data(), 1, riff.size(), f);
    fclose(f);
    if (system("ffmpeg -y -loglevel error -i /tmp/_sbk.xma /tmp/_sbk.wav") != 0) return false;
    auto pcm = wav::ReadFile("/tmp/_sbk.wav");
    if (!pcm.ok) return false;
    *out = std::move(pcm.samples);
    return true;
}

int main() {
    sbk::SbkFile f;
    auto r = f.Load("/mnt/user-data/uploads/homer.sbk");
    printf("load ok=%d err=%s warnings=%zu\n", r.ok, r.error.c_str(), r.warnings.size());
    for (auto& w : r.warnings) printf("  warning: %s\n", w.c_str());
    if (!r.ok) return 1;

    printf("total streams: %zu\n", f.streams().size());

    int located = 0;
    for (auto& s : f.streams()) if (s.located) located++;
    printf("located: %d / %zu\n", located, f.streams().size());

    // Spot-check decode on first, middle, and last streams.
    for (int idx : {0, 1, 116, 232}) {
        if (idx >= int(f.streams().size())) continue;
        const auto& s = f.streams()[idx];
        if (!s.located) { printf("stream %d: not located\n", idx); continue; }
        auto extract = f.ExtractRawLayers(idx);
        printf("stream %d: ch=%d sr=%d ns=%u region=%zu extract_ok=%d err=%s\n",
               idx, s.primary.channels, s.primary.sample_rate, s.primary.num_samples,
               s.region_size, extract.ok, extract.error.c_str());
        if (extract.ok) {
            std::vector<int16_t> pcm;
            bool dec_ok = DecodeLayer(extract.layers[0], s.primary.num_samples,
                                       s.primary.channels, s.primary.sample_rate, &pcm);
            double expected_dur = double(s.primary.num_samples) / s.primary.sample_rate;
            double actual_dur = s.primary.channels > 0
                ? double(pcm.size()) / s.primary.channels / s.primary.sample_rate : 0;
            printf("  decode ok=%d samples=%zu expected_dur=%.3fs actual_dur=%.3fs\n",
                   dec_ok, pcm.size(), expected_dur, actual_dur);
            if (dec_ok && idx == 0) {
                std::string werr;
                wav::WriteFile("/home/claude/sbk_stream0.wav", pcm, s.primary.channels,
                                s.primary.sample_rate, &werr);
                printf("  wrote /home/claude/sbk_stream0.wav\n");
            }
        }
    }
    return 0;
}
