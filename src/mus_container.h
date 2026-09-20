// mus_container.h
//
// A multi-track EA "music bank" format. Two distinct internal layouts have
// now been observed and reverse-engineered, both sharing the same outer
// bank table:
//
// SHARED, VALIDATED (both files):
//   - File starts with a small bank header, then a track table at 0x2C,
//     28 bytes/record: [u16be index][u32be reserved][u16be running_id]
//     [u32be opaque][u16be reserved][u16be opaque-const][u32be SIZE]
//     [u32be reserved][u32be asset hash]. The SIZE field is each track's
//     block-chain length in bytes (validated exactly, not just "close to
//     right" - see below).
//
// LAYOUT A - "InterleavedPerTrack" (hub_mus.mus, 6 tracks):
//   Each track's data is stored as its own self-contained blob: 6
//   consecutive 16-byte "marker" slots (96 bytes, padded to 0x80), then
//   that track's own EA block chain, then the NEXT track's 6 marker slots
//   immediately (or after a small gap - see mus_container.cpp for the
//   boundary-search logic shared with Layout B).
//
// LAYOUT B - "ConsolidatedTable" (cheater.mus, 72 tracks - fully validated
// against the real file this time, not just one track):
//   ALL tracks' headers are stored together in one table immediately after
//   the bank table: N consecutive 16-byte records, each
//   [4 bytes reserved][EAAC h1][EAAC h2][4 bytes reserved] (note the 4-byte
//   lead-in before h1, unlike Layout A's slots which start with h1
//   directly). After this table (small gap), ALL tracks' EA block chains
//   are concatenated back to back, in table order, each exactly
//   `table_size` bytes long BUT with a small, per-track-varying gap
//   (observed 0 or 64 bytes in the reference file - not a fixed alignment
//   rule, doesn't correlate with any modulus tried) sometimes inserted
//   before a track's chain actually resumes. Rather than guess a formula,
//   each track boundary is found by a bounded exhaustive search: starting
//   right after the previous track's validated chain end, try every byte
//   offset until a block chain of EXACTLY that track's declared `SIZE`
//   validates end-to-end (self-consistent flag/size fields, landing
//   exactly on the expected boundary). This was verified against the real
//   72-track file: all 72 tracks locate this way, and the final cursor
//   position lands EXACTLY on the file's true end with zero trailing
//   bytes - about as strong a correctness signal as is achievable without
//   the original encoder's source.
#pragma once
#include <cstdint>
#include <vector>
#include <string>
#include "eaac_core.h"

namespace mus {

enum class Layout {
    Unknown,
    InterleavedPerTrack, // Layout A
    ConsolidatedTable,   // Layout B
};

struct TrackInfo {
    int index = 0;
    uint64_t table_asset_hash = 0; // preserve verbatim on import - this is
                                    // almost certainly how the game looks
                                    // the track up, must not change
    uint32_t table_size = 0;       // as declared in the bank table (block
                                    // chain length only, not counting any
                                    // per-track header/gap)

    bool located = false;          // false if the track couldn't be confidently located
    std::string locate_note;       // explains confidence / any issue found

    size_t local_header_offset = 0; // Layout A only: file offset of this track's 6 marker slots
    size_t chain_offset = 0;        // absolute file offset of the EA block chain
    size_t chain_length = 0;        // bytes consumed by the chain (0 if unknown)
    size_t gap_before_chain = 0;    // Layout B: bytes skipped between the previous track's
                                     // chain end and this one's real start

    eaac::Header primary; // the real, playable stream header for this track
};

struct LoadResult {
    bool ok = false;
    std::string error;
    std::vector<std::string> warnings; // e.g. per-track locate issues
    Layout layout = Layout::Unknown;
};

class MusFile {
public:
    LoadResult Load(const std::string& path);

    const std::vector<TrackInfo>& tracks() const { return tracks_; }
    Layout layout() const { return layout_; }

    // Extracts raw EA-XMA layers for a located track.
    eaac::ExtractResult ExtractRawLayers(int track_index) const;

    // For codec 0x02 (PCM16BE): extracts already-decoded interleaved PCM16
    // samples directly, no XMA2 decode step needed.
    eaac::ExtractPcmResult ExtractPcmSamples(int track_index) const;

    // Rewrites the whole bank file with `track_index`'s blob replaced.
    // Layout A: the 6 marker slots are preserved except slot 0's
    // num_samples, updated to match `new_header`.
    // Layout B: the consolidated header table entry for this track is
    // updated in place (h1/h2 only), and the block chain region is
    // replaced.
    bool WriteReplacedTo(const std::string& out_path, int track_index,
                          const eaac::Header& new_header,
                          const std::vector<uint8_t>& new_blocks,
                          std::string* error = nullptr) const;

private:
    std::vector<uint8_t> data_;
    std::vector<TrackInfo> tracks_;
    Layout layout_ = Layout::Unknown;
    size_t consolidated_table_offset_ = 0; // Layout B only

    bool ReadEaacHeaderWithLeadIn(size_t offset, int lead_in, eaac::Header* out) const;
    bool StrongTripleSignature(size_t offset, size_t stride, int lead_in) const;
    long ValidateExactChain(size_t offset, size_t declared_size) const;

    bool LoadLayoutA(LoadResult& result, size_t data_start);
    bool LocateTrackA(TrackInfo& t, size_t search_start, size_t search_window);

    bool LoadLayoutB(LoadResult& result, size_t table_end);
};

} // namespace mus
