#include <cstdio>
#include <cstdlib>
#include <string>
#include <cstring>
#include "eaac_core.h"
#include "snu_container.h"
#include "mus_container.h"
#include "wav_io.h"

static void PutU32LE(std::vector<uint8_t>& v, uint32_t val) {
    v.push_back(uint8_t(val)); v.push_back(uint8_t(val >> 8));
    v.push_back(uint8_t(val >> 16)); v.push_back(uint8_t(val >> 24));
}
static void PutU16LE(std::vector<uint8_t>& v, uint16_t val) {
    v.push_back(uint8_t(val)); v.push_back(uint8_t(val >> 8));
}
static uint32_t SpeakerMaskFor(int channels) {
    switch (channels) {
        case 1: return 0x04; case 2: return 0x03; case 4: return 0x33;
        case 6: return 0x3F; default: return 0;
    }
}
static std::vector<uint8_t> WrapRawXmaAsRiff(const std::vector<uint8_t>& raw, int32_t samples, int ch, int sr) {
    std::vector<uint8_t> buf;
    uint32_t data_size = uint32_t(raw.size());
    int streams = (ch + 1) / 2;
    uint32_t speakers = SpeakerMaskFor(ch);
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
    FILE* f = fopen("/tmp/_l.xma", "wb"); fwrite(riff.data(), 1, riff.size(), f); fclose(f);
    if (system("ffmpeg -y -loglevel error -i /tmp/_l.xma /tmp/_l.wav") != 0) return false;
    auto pcm = wav::ReadFile("/tmp/_l.wav");
    if (!pcm.ok) return false;
    *out = std::move(pcm.samples);
    return true;
}

int main(int argc, char** argv) {
    if (argc < 2) { printf("usage: %s file.snu [out.wav]\n", argv[0]); return 1; }
    std::string path = argv[1];
    std::string out_wav = argc > 2 ? argv[2] : "/home/claude/out_generic.wav";

    snu::SnuFile f;
    auto r = f.Load(path);
    printf("load ok=%d err=%s\n", r.ok, r.error.c_str());
    if (!r.ok) return 1;
    const auto& h = f.header();
    printf("codec=%d ch=%d sr=%d ns=%u loop=%d body_offset=%zu\n",
           h.codec, h.channels, h.sample_rate, h.num_samples, h.loop_flag, f.body_offset());

    auto extract = f.ExtractRawLayers();
    printf("extract ok=%d err=%s layers=%zu\n", extract.ok, extract.error.c_str(), extract.layers.size());
    if (!extract.ok) return 1;

    int layers = int(extract.layers.size());
    std::vector<std::vector<int16_t>> layer_pcm(layers);
    for (int i = 0; i < layers; i++) {
        int lc = (i == layers - 1 && (h.channels % 2 == 1)) ? 1 : 2;
        bool ok = DecodeLayer(extract.layers[i], h.num_samples, lc, h.sample_rate, &layer_pcm[i]);
        printf("layer %d decode ok=%d samples=%zu\n", i, ok, layer_pcm[i].size());
        if (!ok) return 1;
    }
    size_t frames = layer_pcm[0].size() / 2;
    for (auto& lp : layer_pcm) frames = std::min(frames, lp.size() / 2);
    std::vector<int16_t> final_pcm;
    for (size_t fr = 0; fr < frames; fr++)
        for (int i = 0; i < layers; i++)
            for (int c = 0; c < 2; c++)
                final_pcm.push_back(layer_pcm[i][fr*2+c]);

    std::string werr;
    wav::WriteFile(out_wav, final_pcm, h.channels, h.sample_rate, &werr);
    printf("wrote %s (%s), %.2f sec, %d ch\n", out_wav.c_str(), werr.c_str(),
           double(frames) / h.sample_rate, h.channels);
    return 0;
}
