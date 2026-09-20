// sbk_container.h
//
// EA "SBK" soundbank format (Redwood Shores/Visceral Games: The Simpsons
// Game, The Godfather II, Dead Space). Structurally much simpler than the
// .mus bank format: every stream's location is stored explicitly and
// reliably in a table, so no boundary-search heuristics are needed the
// way .mus's ConsolidatedTable layout requires.
//
// VALIDATED byte-exact against a real 233-stream sample file:
//
//   0x00: 4-byte magic. Stored as "sbnk" (read big-endian) OR as the
//         byte-swapped "knbs" (meaning fields should be read big-endian -
//         this project's samples use this variant, consistent with every
//         other EA format already reverse-engineered here).
//   0x0C: u32 sdat_size  - size of the sound-data sub-chunk
//   0x10: u32 sdat_offset - absolute file offset of the sound-data sub-chunk
//         (validated: sdat_offset + sdat_size == exact file size)
//   [lots of other bank metadata between here and sdat_offset - sound
//    definitions, RPCs, mixer routing, etc. - not needed for audio
//    extraction, left untouched on import]
//
//   at sdat_offset: sub-chunk magic, either:
//     - "BNKl"/"BNKb": older variant (007: From Russia with Love, The
//       Godfather) - NOT implemented here, not seen in any sample so far.
//     - "sdat" (or byte-swapped "tads", which is what this project's
//       sample uses): the variant used by The Simpsons Game and others.
//       +0x04: u32 total_streams
//       +0x08: stream table, 16 bytes/entry:
//         +0x00: u32 stream index (0-based, sequential - sanity check)
//         +0x04: u32 placeholder (observed constant, meaning unclear)
//         +0x08: u32 stream_offset, RELATIVE to sdat_offset
//         +0x0C: u32 placeholder (observed constant, meaning unclear)
//
// Each stream's actual audio data, at sdat_offset + stream_offset, is a
// standard EAAC header (see eaac_core.h) immediately followed by ONE
// EA block (not a multi-block chain - RAM-type samples, loaded fully
// upfront rather than streamed progressively from disk, don't need
// block segmentation the way streaming content does). That one block's
// own declared size lands EXACTLY on the next stream's offset (or file/
// sdat-chunk end for the last stream) - validated across streams 0, 1,
// 50, 100, and 232 (the last) in the reference file.
#pragma once
#include <cstdint>
#include <vector>
#include <string>
#include "eaac_core.h"

namespace sbk {

struct StreamInfo {
    int index = 0;
    size_t stream_offset = 0;  // absolute file offset of this stream's EAAC header
    size_t region_size = 0;    // bytes available for this stream's header+block
                                // (next stream's offset minus this one's, or
                                // end-of-sdat-chunk for the last stream)
    bool located = true;       // always true here - offsets are explicit, not searched
    eaac::Header primary;
};

struct LoadResult {
    bool ok = false;
    std::string error;
    std::vector<std::string> warnings;
};

class SbkFile {
public:
    LoadResult Load(const std::string& path);

    const std::vector<StreamInfo>& streams() const { return streams_; }

    eaac::ExtractResult ExtractRawLayers(int stream_index) const;

    // Rewrites the whole bank with `stream_index`'s audio replaced. Only
    // EA-XMA (re-encoded) or PCM16BE new content is supported, matching
    // the rest of this app. Every later stream's table entry offset is
    // updated to account for the size change (unlike .mus's
    // ConsolidatedTable layout, offsets here are stored explicitly, so
    // they must be kept correct rather than re-derived by search).
    bool WriteReplacedTo(const std::string& out_path, int stream_index,
                          const eaac::Header& new_header,
                          const std::vector<uint8_t>& new_blocks,
                          std::string* error = nullptr) const;

private:
    std::vector<uint8_t> data_;
    std::vector<StreamInfo> streams_;
    size_t sdat_offset_ = 0;
    size_t sdat_size_ = 0;
    size_t table_offset_ = 0; // absolute offset of the stream table (sdat_offset_ + 0x08)
};

} // namespace sbk
