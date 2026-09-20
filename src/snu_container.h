// snu_container.h
//
// EA Redwood Shores/Visceral .SNU format (Dead Space, Dante's Inferno,
// The Godfather series). Layout, validated byte-exact against a real
// sample file:
//
//   0x00: 1 byte, sample-rate-related flag byte (meaning not fully pinned
//         down; preserved as-is on import)
//   0x01..0x07: various small fields, not needed for audio extraction
//   0x08: 4 bytes, big-endian, "body_offset" - absolute file offset where
//         the EA block chain begins
//   0x10: EAAC header (8-16 bytes, see eaac_core.h) - version/codec/
//         channels/sample_rate/type/loop/num_samples
//   [gap of unknown purpose between end of header and body_offset]
//   body_offset: EA block chain (see eaac_core.h), terminated by a
//         0x80-flagged block
#pragma once
#include <cstdint>
#include <vector>
#include <string>
#include "eaac_core.h"

namespace snu {

struct LoadResult {
    bool ok = false;
    std::string error;
};

class SnuFile {
public:
    LoadResult Load(const std::string& path);

    const eaac::Header& header() const { return header_; }
    size_t body_offset() const { return body_offset_; }

    // Decodes to interleaved PCM16 (still needs an XMA2 decode step for
    // EA-XMA - see xma2_bridge.h; this just extracts the raw layers).
    eaac::ExtractResult ExtractRawLayers() const;

    // For codec 0x02 (PCM16BE): extracts already-decoded interleaved PCM16
    // samples directly, no XMA2 decode step needed. Used by tracks that
    // were previously imported via the PCM16BE fallback path.
    eaac::ExtractPcmResult ExtractPcmSamples() const;

    // Rewrites the file with the block chain (from body_offset_ onward)
    // replaced by `new_header` + `new_blocks`. Everything before
    // body_offset_ is preserved byte-for-byte except the 8-16 header bytes
    // at offset 0x10, which are overwritten with SerializeHeader(new_header).
    bool WriteReplacedTo(const std::string& out_path,
                          const eaac::Header& new_header,
                          const std::vector<uint8_t>& new_blocks,
                          std::string* error = nullptr) const;

private:
    std::vector<uint8_t> data_;
    eaac::Header header_;
    size_t body_offset_ = 0;
};

} // namespace snu
