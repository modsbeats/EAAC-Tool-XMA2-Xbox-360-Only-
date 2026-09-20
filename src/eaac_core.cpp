#include "eaac_core.h"
#include <cstring>
#include <algorithm>

namespace eaac {

namespace {

uint32_t ReadU32BE(const uint8_t* d, size_t size, size_t off) {
    if (off + 4 > size) return 0;
    return (uint32_t(d[off]) << 24) | (uint32_t(d[off + 1]) << 16) |
           (uint32_t(d[off + 2]) << 8) | uint32_t(d[off + 3]);
}
uint8_t ReadU8(const uint8_t* d, size_t size, size_t off) {
    if (off >= size) return 0;
    return d[off];
}
void PutU32BE(std::vector<uint8_t>& v, uint32_t val) {
    v.push_back(uint8_t(val >> 24));
    v.push_back(uint8_t(val >> 16));
    v.push_back(uint8_t(val >> 8));
    v.push_back(uint8_t(val));
}
void PutU8(std::vector<uint8_t>& v, uint8_t val) { v.push_back(val); }

} // namespace

Header ParseHeader(const uint8_t* data, size_t size, size_t offset) {
    Header h;
    if (offset + 8 > size) return h;

    uint32_t header1 = ReadU32BE(data, size, offset + 0x00);
    uint32_t header2 = ReadU32BE(data, size, offset + 0x04);

    h.version = (header1 >> 28) & 0x0F;
    h.codec = (header1 >> 24) & 0x0F;
    int channel_config = (header1 >> 18) & 0x3F;
    h.sample_rate = header1 & 0x3FFFF;
    h.type = (header2 >> 30) & 0x03;
    h.loop_flag = ((header2 >> 29) & 0x01) != 0;
    h.num_samples = header2 & 0x1FFFFFFF;
    h.channels = channel_config + 1;

    if (h.version != 0 && h.version != 1) return h;
    if (h.sample_rate < 8000 || h.sample_rate > 200000) return h;
    if (h.type != TYPE_RAM && h.type != TYPE_STREAM && h.type != TYPE_GIGASAMPLE) return h;

    h.header_size = 8;
    if (h.loop_flag) {
        h.header_size += 4;
        h.loop_start = int32_t(ReadU32BE(data, size, offset + 0x08));
        h.loop_end = int32_t(h.num_samples);
        if (h.type == TYPE_STREAM) {
            h.header_size += 4; // loop_offset field, unused by us
        }
    }
    if (h.type == TYPE_GIGASAMPLE) {
        h.header_size += 4; // prefetch_samples, unused by us
        if (h.loop_flag) h.header_size += 4;
    }

    h.valid = true;
    return h;
}

std::vector<uint8_t> SerializeHeader(const Header& h) {
    std::vector<uint8_t> out;
    uint32_t header1 = (uint32_t(h.version & 0xF) << 28) |
                        (uint32_t(h.codec & 0xF) << 24) |
                        (uint32_t((h.channels - 1) & 0x3F) << 18) |
                        (uint32_t(h.sample_rate) & 0x3FFFF);
    uint32_t header2 = (uint32_t(h.loop_flag ? 1 : 0) << 29) |
                        (uint32_t(h.type & 0x3) << 30) |
                        (h.num_samples & 0x1FFFFFFF);
    PutU32BE(out, header1);
    PutU32BE(out, header2);
    if (h.loop_flag) {
        // loop_start: sample offset the loop returns to. Default 0 (loop
        // the entire clip from the beginning) is the safe choice for
        // re-imported content, since we generally don't have a meaningful
        // way to recompute the original's loop point for different audio.
        PutU32BE(out, uint32_t(h.loop_start));
        if (h.type == TYPE_STREAM) {
            // loop_offset: byte offset (relative to the block chain start)
            // where a pre-loop lead-in segment would begin, if the
            // original had one (see eaac_core.h / README for how this was
            // reverse-engineered - a real looping .snu was found to store
            // a tiny lead-in segment before its main loop body, with this
            // field pointing at where the main body starts). For
            // re-imported content we don't attempt to replicate that
            // structure - write 0, meaning "no separate lead-in, loop the
            // whole chain from its start", which is what loop_start=0
            // combined with loop_offset=0 naturally means.
            PutU32BE(out, 0);
        }
    }
    return out;
}

ExtractResult ExtractEaXmaLayers(const uint8_t* data, size_t data_size,
                                  size_t stream_offset, size_t max_len,
                                  int channels) {
    ExtractResult result;
    if (channels <= 0) {
        result.error = "invalid channel count";
        return result;
    }
    int layers = (channels + 1) / 2;
    result.layers.resize(layers);

    size_t physical = stream_offset;
    size_t limit = stream_offset + max_len;
    if (limit > data_size) limit = data_size;

    // IMPORTANT: the 0x80 block flag does NOT mean "this is the end of the
    // audio" - it's a per-segment marker. Looping content in particular is
    // often stored as multiple independently-0x80-terminated segments
    // concatenated back to back (e.g. a short intro/loop-setup segment
    // immediately followed by the main loop body, each with their own
    // terminator flag). Confirmed against a real looping .snu sample:
    // walking blindly through every 0x00/0x80 block until the physical
    // read region is exhausted lands EXACTLY on the true end of that
    // region; stopping at the first 0x80 (the earlier, buggy behavior)
    // truncated extraction to just a 64-byte opening segment out of a
    // ~5MB stream. So: keep consuming blocks until `limit` is reached (or
    // the block chain becomes structurally invalid), never on flag alone.
    while (physical < limit) {
        uint8_t flag = ReadU8(data, data_size, physical);
        uint32_t block_size = ReadU32BE(data, data_size, physical) & 0x00FFFFFF;

        if (block_size == 0) break;
        if (flag != BLOCKID0_DATA && flag != BLOCKID0_END) {
            result.error = "unexpected block flag (container corrupt or wrong offset)";
            break;
        }
        if (physical + block_size > limit) {
            result.error = "block runs past declared stream length";
            break;
        }

        // EA-XMA mini-header inside the block:
        //   [0x00]: block flag+size (4 bytes, already consumed above)
        //   [0x04]: num_samples for this block (4 bytes, unused here)
        //   for each layer i in [0, layers):
        //       [4-byte size field, value == byte_size*4][byte_size bytes of XMA]
        //
        // CRITICAL: each layer's data within a block represents a logical
        // XMA2 stream that must be padded (with 0xFF filler) up to a
        // multiple of XMA_FRAME_SIZE (0x800) before the NEXT block's data
        // for that same layer continues. XMA2 packets are fixed-size
        // (2048 bytes) and bit-packed internally; without this per-block
        // re-alignment, concatenating raw block payloads directly desyncs
        // the decoder partway through. Confirmed against EA's own
        // block-reading logic (eaac_io_read in ea_eaac_streamfile.h).
        size_t skip = 0x04 + 0x04;
        bool bad = false;
        for (int i = 0; i < layers; i++) {
            if (physical + skip + 4 > limit) { bad = true; break; }
            uint32_t size_field = ReadU32BE(data, data_size, physical + skip);
            uint32_t layer_data_size = size_field / 4;
            skip += 4; // past this layer's mini size header
            if (layer_data_size < 4) { bad = true; break; }
            layer_data_size -= 4; // mini-header quirk observed in EA's own code/data
            if (physical + skip + layer_data_size > limit) { bad = true; break; }

            auto& out = result.layers[i];
            out.insert(out.end(), data + physical + skip, data + physical + skip + layer_data_size);
            skip += layer_data_size;

            // pad this layer's logical stream up to the next XMA frame boundary
            size_t rem = out.size() % XMA_FRAME_SIZE;
            if (rem != 0) {
                out.insert(out.end(), XMA_FRAME_SIZE - rem, 0xFF);
            }
        }
        if (bad) {
            result.error = "malformed EA-XMA mini-header inside block";
            break;
        }

        physical += block_size;
    }

    result.total_physical_bytes = uint32_t(physical - stream_offset);
    result.ok = (result.error.empty() && physical >= limit);
    if (!result.ok && result.error.empty())
        result.error = "stream ended before reaching the declared region boundary";
    return result;
}

ExtractPcmResult ExtractPcm16Be(const uint8_t* data, size_t data_size,
                                 size_t stream_offset, size_t max_len,
                                 int channels) {
    ExtractPcmResult result;
    size_t physical = stream_offset;
    size_t limit = stream_offset + max_len;
    if (limit > data_size) limit = data_size;

    while (physical < limit) {
        uint8_t flag = ReadU8(data, data_size, physical);
        uint32_t block_size = ReadU32BE(data, data_size, physical) & 0x00FFFFFF;
        if (block_size == 0) break;
        if (flag != BLOCKID0_DATA && flag != BLOCKID0_END) {
            result.error = "unexpected block flag";
            break;
        }
        if (physical + block_size > limit) {
            result.error = "block runs past declared stream length";
            break;
        }
        size_t payload_off = physical + 4;
        size_t payload_size = block_size - 4;
        for (size_t i = 0; i + 1 < payload_size; i += 2) {
            uint16_t s = (uint16_t(data[payload_off + i]) << 8) | data[payload_off + i + 1];
            result.samples.push_back(int16_t(s));
        }
        physical += block_size;
    }
    result.ok = (result.error.empty() && physical >= limit);
    if (!result.ok && result.error.empty())
        result.error = "stream ended before reaching the declared region boundary";
    return result;
}

std::vector<uint8_t> BuildPcm16BeBlocks(const std::vector<int16_t>& pcm, int channels,
                                         size_t max_block_payload) {
    std::vector<uint8_t> out;
    size_t total_bytes = pcm.size() * 2;
    size_t off = 0;
    // keep payloads on a sample-aligned (2-byte) boundary
    max_block_payload &= ~size_t(1);

    while (off < total_bytes || out.empty()) {
        size_t remaining = total_bytes - off;
        size_t this_payload = remaining < max_block_payload ? remaining : max_block_payload;
        bool is_last = (off + this_payload >= total_bytes);

        uint32_t block_size = uint32_t(4 + this_payload);
        uint8_t flag = is_last ? BLOCKID0_END : BLOCKID0_DATA;
        uint32_t flagged_size = (uint32_t(flag) << 24) | (block_size & 0x00FFFFFF);
        PutU32BE(out, flagged_size);

        for (size_t i = 0; i < this_payload; i += 2) {
            size_t sample_index = (off + i) / 2;
            uint16_t s = uint16_t(pcm[sample_index]);
            PutU8(out, uint8_t(s >> 8));
            PutU8(out, uint8_t(s & 0xFF));
        }

        off += this_payload;
        if (is_last) break;
    }
    // degenerate case: zero samples still needs a valid empty end block
    if (out.empty()) {
        uint32_t flagged_size = (uint32_t(BLOCKID0_END) << 24) | 4;
        PutU32BE(out, flagged_size);
    }
    return out;
}

std::vector<uint8_t> BuildEaXmaBlocks(const std::vector<std::vector<uint8_t>>& layers,
                                       uint32_t total_num_samples,
                                       size_t max_block_payload) {
    std::vector<uint8_t> out;
    if (layers.empty()) return out;

    // REVERTED from an intermediate multi-block version. Chronology, since
    // this function's history matters for anyone continuing this project:
    //
    // v1 (single giant block, num_samples=0): the first version proven to
    //   decode correctly via this app's own FFmpeg-based pipeline, and the
    //   only version actually round-trip tested against real
    //   xma2encode.exe output before shipping.
    //
    // v2 (proportional multi-block split, NOT packet-aligned): tried to
    //   match real files' many-small-blocks structure by splitting at
    //   arbitrary proportional byte offsets. Tested against real encoder
    //   output and badly corrupted the audio (57600 clean samples dropped
    //   to 4226 with decoder errors) - traced to ExtractEaXmaLayers()'s
    //   frame-padding logic inserting real filler bytes into a stream that
    //   was split mid-packet. Reverted.
    //
    // v3 (proportional multi-block split, packet-aligned to exact 2048-
    //   byte multiples): fixed the v2 corruption by only ever splitting on
    //   real XMA2 packet boundaries (verified safe via a dedicated
    //   isolated test, test_packet_align.cpp - clean decode via FFmpeg
    //   both before and after). Per-block sample counts were still only
    //   *proportional estimates* though (byte-share of the target 4736/
    //   5120 real-file convention), not exact. This shipped, and the
    //   in-game result was: total silence on a real Xenia Canary emulator
    //   run (which faithfully emulates real Xbox 360 hardware XMA2
    //   decode, unlike FFmpeg's more lenient general-purpose decoder) -
    //   no crash, no corruption, just silence. That's consistent with a
    //   hardware-accurate decode path being strict about per-block sample
    //   counts actually matching what's really encoded in that block's
    //   bytes, where FFmpeg only trusts the header's total and tolerates
    //   per-block inaccuracy. Since v3's per-block counts were only
    //   approximate, this is a real, unproven risk - not something I can
    //   rule out without either (a) real XMA2 bitstream parsing to get
    //   exact per-block counts, which isn't implemented, or (b) testing
    //   in-game directly, which came back negative.
    //
    // Back to v1's approach here (single block per layer), since it's the
    // only version with an actual positive signal behind it (this app's
    // own decode pipeline; the container round-trip tests). The one
    // difference from the original v1: the block's num_samples field now
    // correctly holds the real total (previously hardcoded 0), and
    // loop_flag is now preserved on import (see SerializeHeader and
    // main.cpp's DoImport) - both real, low-risk fixes independent of the
    // single-vs-multi-block question. If real XMA2 import still doesn't
    // play in-game after this, the single-block-vs-many-small-blocks
    // structural difference from real files remains the most likely
    // explanation, and resolving it for real needs actual XMA2 bitstream
    // parsing to compute exact (not approximate) per-block sample counts.
    constexpr size_t kMaxBlockSize = 0x00FFFFFF; // 24-bit block_size field
    size_t overhead = 8 + layers.size() * 4;
    size_t max_layer_payload = (kMaxBlockSize > overhead) ? (kMaxBlockSize - overhead) : max_block_payload;
    max_layer_payload -= max_layer_payload % XMA_FRAME_SIZE;
    if (max_layer_payload == 0) max_layer_payload = XMA_FRAME_SIZE;

    std::vector<size_t> offs(layers.size(), 0);
    bool first_block = true;
    while (true) {
        bool any_left = false;
        for (size_t i = 0; i < layers.size(); i++)
            if (offs[i] < layers[i].size()) any_left = true;
        if (!any_left) break;

        std::vector<uint8_t> block_body;
        PutU32BE(block_body, first_block ? total_num_samples : 0);
        first_block = false;

        bool is_last = true;
        for (size_t i = 0; i < layers.size(); i++) {
            size_t remaining = layers[i].size() - offs[i];
            size_t take = remaining < max_layer_payload ? remaining : max_layer_payload;
            if (offs[i] + take < layers[i].size()) is_last = false;

            uint32_t mini_size_field = uint32_t((take + 4) * 4); // inverse of size_field/4 - 4
            PutU32BE(block_body, mini_size_field);
            block_body.insert(block_body.end(), layers[i].begin() + offs[i],
                               layers[i].begin() + offs[i] + take);
            offs[i] += take;
        }

        uint8_t flag = is_last ? BLOCKID0_END : BLOCKID0_DATA;
        uint32_t block_size = uint32_t(4 + block_body.size());
        uint32_t flagged_size = (uint32_t(flag) << 24) | (block_size & 0x00FFFFFF);
        PutU32BE(out, flagged_size);
        out.insert(out.end(), block_body.begin(), block_body.end());
    }
    return out;
}

} // namespace eaac
