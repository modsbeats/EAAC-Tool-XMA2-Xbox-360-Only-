#include <cstdio>
#include <cstdlib>
#include <vector>
#include <cstring>
#include "eaac_core.h"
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

int main(int argc, char** argv) {
    if (argc < 5) { printf("usage: %s channels sample_rate num_samples raw1.bin [raw2.bin ...]\n", argv[0]); return 1; }
    int channels = atoi(argv[1]);
    int sample_rate = atoi(argv[2]);
    int num_samples = atoi(argv[3]);
    int layer_count = argc - 4;

    std::vector<std::vector<uint8_t>> layers(layer_count);
    for (int i = 0; i < layer_count; i++) {
        std::string raw_path = argv[4 + i];
        FILE* f = fopen(raw_path.c_str(), "rb");
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        layers[i].resize(size_t(sz));
        size_t got = fread(layers[i].data(), 1, layers[i].size(), f);
        fclose(f);
        printf("loaded layer %d: %zu bytes (read %zu)\n", i, layers[i].size(), got);
    }

    // Step 1: repack ALL layers into ONE EA block-chain (exactly what
    // WriteReplacedTo() does on import in the real app, for real
    // multi-layer/multi-channel content).
    auto blocks = eaac::BuildEaXmaBlocks(layers, uint32_t(num_samples));
    printf("repacked into EA block chain: %zu bytes\n", blocks.size());

    // Step 2: extract it back out, exactly like the real app does when
    // opening a file.
    auto extract = eaac::ExtractEaXmaLayers(blocks.data(), blocks.size(), 0, blocks.size(), channels);
    printf("re-extracted: ok=%d err=%s layers=%zu\n", extract.ok, extract.error.c_str(), extract.layers.size());
    if (!extract.ok) return 1;

    // Step 3: decode EACH re-extracted layer via ffmpeg separately (same as
    // Export/Preview in the real app), then interleave back to final
    // N-channel PCM - this is exactly DecodeSelectedTrack()'s logic.
    std::vector<std::vector<int16_t>> layer_pcm(layer_count);
    for (int i = 0; i < layer_count; i++) {
        int lc = (i == layer_count - 1 && (channels % 2 == 1)) ? 1 : 2;
        auto riff = WrapRawXmaAsRiff(extract.layers[i], num_samples, lc, sample_rate);
        std::string xp = "/tmp/_rt_layer" + std::to_string(i) + ".xma";
        std::string wp = "/tmp/_rt_layer" + std::to_string(i) + ".wav";
        FILE* wf = fopen(xp.c_str(), "wb");
        fwrite(riff.data(), 1, riff.size(), wf);
        fclose(wf);
        std::string cmd = "ffmpeg -y -loglevel error -i " + xp + " " + wp;
        int rc = system(cmd.c_str());
        auto pcm = wav::ReadFile(wp);
        printf("layer %d decode: rc=%d ok=%d samples=%zu\n", i, rc, pcm.ok, pcm.samples.size());
        if (rc != 0 || !pcm.ok) return 1;
        layer_pcm[i] = std::move(pcm.samples);
    }

    size_t frames = layer_pcm[0].size() / 2;
    for (auto& lp : layer_pcm) frames = std::min(frames, lp.size() / 2);
    std::vector<int16_t> final_pcm;
    for (size_t f = 0; f < frames; f++)
        for (int i = 0; i < layer_count; i++)
            for (int c = 0; c < 2; c++)
                final_pcm.push_back(layer_pcm[i][f*2+c]);

    printf("final combined: %zu samples, %.2f sec, %d ch\n", final_pcm.size(),
           double(frames) / sample_rate, channels);
    std::string err;
    wav::WriteFile("/home/claude/roundtrip_multichannel_final.wav", final_pcm, channels, sample_rate, &err);
    printf("wrote /home/claude/roundtrip_multichannel_final.wav (%s)\n", err.c_str());
    return 0;
}
