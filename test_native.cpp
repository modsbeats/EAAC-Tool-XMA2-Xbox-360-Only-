// test_native.cpp - Linux-native test harness (NOT part of the Windows
// build) that exercises the real eaac_core / snu_container / mus_container
// C++ code against the two sample files, to validate the actual shipped
// parser logic end-to-end (not just the earlier Python prototype).
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "eaac_core.h"
#include "snu_container.h"
#include "mus_container.h"
#include "wav_io.h"

// Local copy of the RIFF/XMA2 wrapper (xma2_bridge.cpp itself pulls in
// windows.h via process_util.h, so we can't link it on Linux - this
// mirrors WrapRawXmaAsRiff exactly for test purposes only).
static void PutU32LE(std::vector<uint8_t>& v, uint32_t val) {
    v.push_back(uint8_t(val)); v.push_back(uint8_t(val >> 8));
    v.push_back(uint8_t(val >> 16)); v.push_back(uint8_t(val >> 24));
}
static void PutU16LE(std::vector<uint8_t>& v, uint16_t val) {
    v.push_back(uint8_t(val)); v.push_back(uint8_t(val >> 8));
}
static uint32_t SpeakerMaskFor(int channels) {
    switch (channels) {
        case 1: return 0x04;
        case 2: return 0x01 | 0x02;
        case 6: return 0x01 | 0x02 | 0x04 | 0x08 | 0x10 | 0x20;
        default: return 0;
    }
}
static std::vector<uint8_t> WrapRawXmaAsRiff(const std::vector<uint8_t>& raw_xma,
                                              int32_t sample_count, int channels,
                                              int sample_rate) {
    std::vector<uint8_t> buf;
    uint32_t data_size = uint32_t(raw_xma.size());
    int streams = (channels + 1) / 2;
    uint32_t speakers = SpeakerMaskFor(channels);
    uint32_t bytecount = uint32_t(sample_count) * uint32_t(channels) * 2;
    int block_size = 0x8000;
    int block_count = int(data_size / block_size) + (data_size % block_size ? 1 : 0);

    buf.insert(buf.end(), {'R','I','F','F'}); PutU32LE(buf, 0); buf.insert(buf.end(), {'W','A','V','E'});
    buf.insert(buf.end(), {'f','m','t',' '}); PutU32LE(buf, 0x34);
    PutU16LE(buf, 0x0166); PutU16LE(buf, uint16_t(channels));
    PutU32LE(buf, uint32_t(sample_rate));
    PutU32LE(buf, uint32_t(sample_rate) * uint32_t(channels) / 2);
    PutU16LE(buf, uint16_t(channels * 2)); PutU16LE(buf, 16);
    PutU16LE(buf, 0x22); PutU16LE(buf, uint16_t(streams)); PutU32LE(buf, speakers);
    PutU32LE(buf, bytecount); PutU32LE(buf, uint32_t(block_size));
    PutU32LE(buf, 0); PutU32LE(buf, 0); PutU32LE(buf, 0); PutU32LE(buf, 0);
    buf.push_back(0); buf.push_back(4); PutU16LE(buf, uint16_t(block_count));
    buf.insert(buf.end(), {'d','a','t','a'}); PutU32LE(buf, data_size);
    uint32_t riff_size = uint32_t(buf.size()) - 8 + data_size;
    buf[4]=uint8_t(riff_size); buf[5]=uint8_t(riff_size>>8); buf[6]=uint8_t(riff_size>>16); buf[7]=uint8_t(riff_size>>24);
    buf.insert(buf.end(), raw_xma.begin(), raw_xma.end());
    return buf;
}

static bool DecodeLayer(const std::vector<uint8_t>& raw, int32_t samples, int ch, int sr,
                         std::vector<int16_t>* out_pcm) {
    auto riff = WrapRawXmaAsRiff(raw, samples, ch, sr);
    FILE* f = fopen("/tmp/_layer.xma", "wb");
    fwrite(riff.data(), 1, riff.size(), f);
    fclose(f);
    int rc = system("ffmpeg -y -loglevel error -i /tmp/_layer.xma /tmp/_layer.wav");
    if (rc != 0) return false;
    auto pcm = wav::ReadFile("/tmp/_layer.wav");
    if (!pcm.ok) return false;
    *out_pcm = std::move(pcm.samples);
    return true;
}

int main() {
    printf("=== SNU test ===\n");
    {
        snu::SnuFile f;
        auto r = f.Load("/mnt/user-data/uploads/d_lwyr_xxx_0005af7_exa.snu");
        printf("load ok=%d err=%s\n", r.ok, r.error.c_str());
        if (r.ok) {
            const auto& h = f.header();
            printf("codec=%d channels=%d sample_rate=%d num_samples=%u body_offset=%zu\n",
                   h.codec, h.channels, h.sample_rate, h.num_samples, f.body_offset());
            auto extract = f.ExtractRawLayers();
            printf("extract ok=%d err=%s layers=%zu\n", extract.ok, extract.error.c_str(), extract.layers.size());
            if (extract.ok) {
                std::vector<int16_t> pcm;
                bool dec_ok = DecodeLayer(extract.layers[0], h.num_samples, h.channels, h.sample_rate, &pcm);
                printf("decode ok=%d samples=%zu\n", dec_ok, pcm.size());
                if (dec_ok) {
                    std::string err;
                    wav::WriteFile("/home/claude/out_snu.wav", pcm, h.channels, h.sample_rate, &err);
                    printf("wrote /home/claude/out_snu.wav (%s)\n", err.c_str());
                }
            }
        }
    }

    printf("\n=== MUS test ===\n");
    {
        mus::MusFile f;
        auto r = f.Load("/mnt/user-data/uploads/hub_mus.mus");
        printf("load ok=%d err=%s warnings=%zu\n", r.ok, r.error.c_str(), r.warnings.size());
        for (auto& w : r.warnings) printf("  warning: %s\n", w.c_str());

        for (auto& t : f.tracks()) {
            printf("track %d located=%d note=\"%s\"", t.index, t.located, t.locate_note.c_str());
            if (t.located) {
                printf(" codec=%d ch=%d sr=%d ns=%u chain_off=%zu chain_len=%zu",
                       t.primary.codec, t.primary.channels, t.primary.sample_rate,
                       t.primary.num_samples, t.chain_offset, t.chain_length);
            }
            printf("\n");
        }

        if (!f.tracks().empty() && f.tracks()[0].located) {
            auto extract = f.ExtractRawLayers(0);
            printf("track0 extract ok=%d err=%s layers=%zu\n", extract.ok, extract.error.c_str(), extract.layers.size());
            if (extract.ok) {
                const auto& h = f.tracks()[0].primary;
                int layers = int(extract.layers.size());
                std::vector<std::vector<int16_t>> layer_pcm(layers);
                bool all_ok = true;
                for (int i = 0; i < layers; i++) {
                    bool ok = DecodeLayer(extract.layers[i], h.num_samples, 2, h.sample_rate, &layer_pcm[i]);
                    printf("  layer %d decode ok=%d samples=%zu\n", i, ok, layer_pcm[i].size());
                    all_ok = all_ok && ok;
                }
                if (all_ok) {
                    size_t frames = layer_pcm[0].size() / 2;
                    for (auto& lp : layer_pcm) frames = std::min(frames, lp.size() / 2);
                    std::vector<int16_t> final_pcm;
                    for (size_t fr = 0; fr < frames; fr++)
                        for (int i = 0; i < layers; i++)
                            for (int c = 0; c < 2; c++)
                                final_pcm.push_back(layer_pcm[i][fr*2+c]);
                    std::string err;
                    wav::WriteFile("/home/claude/out_mus_track0.wav", final_pcm, h.channels, h.sample_rate, &err);
                    printf("wrote /home/claude/out_mus_track0.wav (%s), %.2f sec\n", err.c_str(),
                           double(frames) / h.sample_rate);
                }
            }
        }
    }
    return 0;
}
