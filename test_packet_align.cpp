#include <cstdio>
#include <vector>
#include <cstdint>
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
static bool DecodeAndReport(const std::vector<uint8_t>& raw, int samples, int ch, int sr, const char* label) {
    auto riff = WrapRawXmaAsRiff(raw, samples, ch, sr);
    FILE* f = fopen("/tmp/_pktalign.xma", "wb");
    fwrite(riff.data(), 1, riff.size(), f);
    fclose(f);
    int rc = system("ffmpeg -y -loglevel error -i /tmp/_pktalign.xma /tmp/_pktalign.wav 2>/tmp/_pktalign.err");
    auto pcm = wav::ReadFile("/tmp/_pktalign.wav");
    printf("%s: ffmpeg_rc=%d decode_ok=%d samples=%zu (expected %d)\n",
           label, rc, pcm.ok, pcm.samples.size(), samples);
    FILE* errf = fopen("/tmp/_pktalign.err", "r");
    char line[512]; int err_lines = 0;
    while (fgets(line, sizeof(line), errf) && err_lines < 5) { printf("    %s", line); err_lines++; }
    fclose(errf);
    return pcm.ok && int(pcm.samples.size()) == samples;
}

int main() {
    FILE* f = fopen("/home/claude/raw_xma_from_real_encoder.bin", "rb");
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> raw(sz);
    size_t got = fread(raw.data(), 1, raw.size(), f);
    fclose(f);
    printf("loaded %zu bytes (%zu packets of 2048)\n\n", raw.size(), raw.size() / 2048);

    // Baseline: single block (known good, already validated).
    {
        std::vector<std::vector<uint8_t>> layers = {raw};
        auto blocks = eaac::BuildEaXmaBlocks(layers, 57600);
        eaac::Header h; h.channels = 1;
        auto extract = eaac::ExtractEaXmaLayers(blocks.data(), blocks.size(), 0, blocks.size(), 1);
        printf("[baseline: 1 block] extract ok=%d\n", extract.ok);
        DecodeAndReport(extract.layers[0], 57600, 1, 48000, "  baseline (1 block)");
    }

    printf("\n");

    // Test: manually split raw bytes into 2 chunks at an EXACT 2048-byte
    // packet boundary (3 packets + 3 packets = 6144 + 6144 bytes), build
    // as 2 separate EA blocks, then extract + decode.
    {
        size_t split = 3 * 2048; // exact packet boundary
        std::vector<uint8_t> chunk1(raw.begin(), raw.begin() + split);
        std::vector<uint8_t> chunk2(raw.begin() + split, raw.end());
        printf("[test: manual 2-block split at exact packet boundary %zu bytes]\n", split);

        // Build the 2-block chain by hand (bypassing BuildEaXmaBlocks, which
        // currently only emits 1 block per layer) to isolate exactly one
        // variable: does a clean packet-aligned split corrupt decode or not?
        auto put_block = [](std::vector<uint8_t>& out, const std::vector<uint8_t>& payload,
                             uint32_t num_samples, bool is_last) {
            std::vector<uint8_t> body;
            auto put32be = [&](uint32_t v){ body.push_back(uint8_t(v>>24));body.push_back(uint8_t(v>>16));
                                             body.push_back(uint8_t(v>>8));body.push_back(uint8_t(v)); };
            put32be(num_samples);
            uint32_t mini = uint32_t((payload.size()+4)*4);
            put32be(mini);
            body.insert(body.end(), payload.begin(), payload.end());
            uint32_t block_size = uint32_t(4 + body.size());
            uint8_t flag = is_last ? 0x80 : 0x00;
            uint32_t flagged = (uint32_t(flag)<<24) | (block_size & 0xFFFFFF);
            out.push_back(uint8_t(flagged>>24));out.push_back(uint8_t(flagged>>16));
            out.push_back(uint8_t(flagged>>8));out.push_back(uint8_t(flagged));
            out.insert(out.end(), body.begin(), body.end());
        };
        std::vector<uint8_t> blocks;
        put_block(blocks, chunk1, 28800, false); // half the samples in block 1 (approx)
        put_block(blocks, chunk2, 28800, true);

        auto extract = eaac::ExtractEaXmaLayers(blocks.data(), blocks.size(), 0, blocks.size(), 1);
        printf("extract ok=%d err=%s layers=%zu\n", extract.ok, extract.error.c_str(), extract.layers.size());
        if (extract.ok) {
            bool clean = DecodeAndReport(extract.layers[0], 57600, 1, 48000, "  packet-aligned 2-block split");
            printf("\n=== RESULT: packet-aligned split is %s ===\n", clean ? "SAFE (clean decode)" : "STILL CORRUPTS");
        }
    }

    printf("\n");

    // Test 2: split into MANY small blocks (matching real files' block
    // count, not just 2), still packet-aligned, to prove this generalizes.
    {
        printf("[test: many small packet-aligned blocks]\n");
        std::vector<std::pair<size_t,size_t>> chunks; // (start, len) in packets of 2048
        size_t total_packets = raw.size() / 2048;
        size_t pos = 0;
        // roughly mimic real files' block count (12 blocks for this file)
        size_t per_block_packets = std::max<size_t>(1, total_packets / 12);
        while (pos < total_packets) {
            size_t take = std::min(per_block_packets, total_packets - pos);
            chunks.push_back({pos * 2048, take * 2048});
            pos += take;
        }
        printf("  split into %zu blocks\n", chunks.size());

        auto put_block = [](std::vector<uint8_t>& out, const uint8_t* data, size_t len,
                             uint32_t num_samples, bool is_last) {
            std::vector<uint8_t> body;
            auto put32be = [&](uint32_t v){ body.push_back(uint8_t(v>>24));body.push_back(uint8_t(v>>16));
                                             body.push_back(uint8_t(v>>8));body.push_back(uint8_t(v)); };
            put32be(num_samples);
            uint32_t mini = uint32_t((len+4)*4);
            put32be(mini);
            body.insert(body.end(), data, data + len);
            uint32_t block_size = uint32_t(4 + body.size());
            uint8_t flag = is_last ? 0x80 : 0x00;
            uint32_t flagged = (uint32_t(flag)<<24) | (block_size & 0xFFFFFF);
            out.push_back(uint8_t(flagged>>24));out.push_back(uint8_t(flagged>>16));
            out.push_back(uint8_t(flagged>>8));out.push_back(uint8_t(flagged));
            out.insert(out.end(), body.begin(), body.end());
        };

        std::vector<uint8_t> blocks;
        for (size_t i = 0; i < chunks.size(); i++) {
            bool last = (i + 1 == chunks.size());
            uint32_t ns = (i == 0) ? 4736 : 5120; // matches real per-block convention
            put_block(blocks, raw.data() + chunks[i].first, chunks[i].second, ns, last);
        }
        auto extract = eaac::ExtractEaXmaLayers(blocks.data(), blocks.size(), 0, blocks.size(), 1);
        printf("  extract ok=%d err=%s\n", extract.ok, extract.error.c_str());
        if (extract.ok) {
            bool clean = DecodeAndReport(extract.layers[0], 57600, 1, 48000, "  many-block packet-aligned split");
            printf("\n=== RESULT: many-block packet-aligned split is %s ===\n", clean ? "SAFE" : "STILL CORRUPTS");
        }
    }

    return 0;
}
