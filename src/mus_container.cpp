#include "mus_container.h"
#include <cstdio>
#include <cstring>
#include <algorithm>

namespace mus {

namespace {
uint32_t ReadU32BE(const std::vector<uint8_t>& d, size_t off) {
    if (off + 4 > d.size()) return 0;
    return (uint32_t(d[off]) << 24) | (uint32_t(d[off + 1]) << 16) |
           (uint32_t(d[off + 2]) << 8) | uint32_t(d[off + 3]);
}
uint16_t ReadU16BE(const std::vector<uint8_t>& d, size_t off) {
    if (off + 2 > d.size()) return 0;
    return uint16_t((d[off] << 8) | d[off + 1]);
}

constexpr size_t kTableStart = 0x2C;
constexpr size_t kRecordStride = 0x1C;     // 28 bytes/record, shared by both layouts
constexpr size_t kMarkerSlotStride = 0x10; // 16 bytes/slot, shared by both layouts
constexpr int kLayoutASlotCount = 6;       // Layout A: 6 marker slots per track
constexpr size_t kLayoutALocalHeaderSize = 0x80; // Layout A: 6 slots (0x60) padded to 0x80
} // namespace

// ---- shared low-level helpers ----

bool MusFile::ReadEaacHeaderWithLeadIn(size_t offset, int lead_in, eaac::Header* out) const {
    if (offset + size_t(lead_in) + 8 > data_.size()) return false;
    eaac::Header h = eaac::ParseHeader(data_.data(), data_.size(), offset + lead_in);
    if (!h.valid) return false;
    // IMPORTANT: do NOT gate on a specific codec here. This function reads
    // ONE track's header out of the consolidated table shared by every
    // track in the bank (see LoadLayoutB) - if even one track has been
    // re-imported with a different codec (e.g. PCM16BE, the always-works
    // fallback with no external encoder needed), requiring EA-XMA here
    // would fail this ONE header read, which previously caused
    // LoadLayoutB() to bail out and fail loading the ENTIRE bank, not just
    // that track. Whether a given codec can actually be decoded/played is
    // a separate concern, checked later in ExtractRawLayers().
    if (out) *out = h;
    return true;
}

bool MusFile::StrongTripleSignature(size_t offset, size_t stride, int lead_in) const {
    if (offset + stride * 2 + size_t(lead_in) + 4 > data_.size()) return false;
    // Each of the 3 slots must independently look like a plausible EAAC
    // header. We deliberately do NOT require them to be byte-identical
    // (an earlier version did) - that broke if track 0/1/2 specifically
    // had been re-imported with a different codec/channel count than
    // their siblings, which is a completely normal thing to happen after
    // using this app's own import feature. This is still a safe check:
    // false positives here get caught by the mandatory exact-length chain
    // validation that follows for every track before anything is trusted.
    auto plausible = [&](size_t off) {
        uint32_t h1 = ReadU32BE(data_, off + lead_in);
        if (h1 == 0) return false;
        int version = (h1 >> 28) & 0xF;
        int codec = (h1 >> 24) & 0xF;
        int sr = h1 & 0x3FFFF;
        return (version == 0 || version == 1) && codec <= 0x0c && sr >= 8000 && sr <= 192000;
    };
    return plausible(offset) && plausible(offset + stride) && plausible(offset + stride * 2);
}

long MusFile::ValidateExactChain(size_t offset, size_t declared_size) const {
    size_t physical = offset;
    size_t limit = offset + declared_size;
    if (limit > data_.size()) return -1;
    long n = 0;
    while (physical < limit) {
        if (physical + 4 > data_.size()) return -1;
        uint8_t flag = data_[physical];
        uint32_t size = ReadU32BE(data_, physical) & 0x00FFFFFF;
        if (size == 0) return -1;
        if (flag != eaac::BLOCKID0_DATA && flag != eaac::BLOCKID0_END) return -1;
        physical += size;
        n++;
        if (physical > limit) return -1;
    }
    return (physical == limit) ? n : -1;
}

// ---- top-level Load: parse the shared bank table, then try each layout ----

LoadResult MusFile::Load(const std::string& path) {
    LoadResult result;

    FILE* f = fopen(path.c_str(), "rb");
    if (!f) { result.error = "could not open file: " + path; return result; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0x100) { fclose(f); result.error = "file too small to be this .mus format"; return result; }
    data_.resize(size_t(sz));
    if (fread(data_.data(), 1, data_.size(), f) != data_.size()) {
        fclose(f); result.error = "read error"; return result;
    }
    fclose(f);

    // Shared: read the bank table (consecutive 0,1,2... index records @ 0x2C).
    size_t n = 0;
    while (true) {
        size_t off = kTableStart + n * kRecordStride;
        if (off + kRecordStride > data_.size()) break;
        uint16_t idx = ReadU16BE(data_, off);
        if (idx != n) break;
        n++;
    }
    if (n == 0) {
        result.error = "no track table found at 0x2C (not this bank format, or corrupt)";
        return result;
    }

    tracks_.clear();
    tracks_.resize(n);
    for (size_t i = 0; i < n; i++) {
        size_t off = kTableStart + i * kRecordStride;
        TrackInfo& t = tracks_[i];
        t.index = int(i);
        t.table_size = ReadU32BE(data_, off + 16);
        t.table_asset_hash = ReadU32BE(data_, off + 24);
    }
    size_t table_end = kTableStart + n * kRecordStride;

    // Try Layout B first: look for a consolidated header table of exactly
    // `n` entries right after the bank table (small gap allowed). This is
    // checked FIRST because it's cheap to rule out (a wrong guess here just
    // fails a bounds/signature check), and because attempting Layout A's
    // per-track search on a Layout B file would misinterpret the
    // consolidated table as track 0's local header and produce a
    // plausible-looking but wrong result rather than a clean failure.
    for (size_t scan = table_end; scan < std::min(table_end + 0x200, data_.size()); scan += 4) {
        if (StrongTripleSignature(scan, kMarkerSlotStride, 4)) {
            if (LoadLayoutB(result, scan)) {
                layout_ = Layout::ConsolidatedTable;
                result.layout = layout_;
                result.ok = true;
                return result;
            }
            break; // found the signature but layout B parsing failed structurally; don't keep scanning blindly
        }
    }

    // Fall back to Layout A (per-track interleaved marker slots).
    size_t data_start = ((table_end + 0xFF) / 0x100) * 0x100;
    if (LoadLayoutA(result, data_start)) {
        layout_ = Layout::InterleavedPerTrack;
        result.layout = layout_;
        result.ok = true;
        return result;
    }

    result.error = "recognized the bank table but could not confirm either known internal "
                    "layout (checked: consolidated header table, interleaved per-track slots)";
    return result;
}

// ---- Layout B: consolidated header table + concatenated chains ----

bool MusFile::LoadLayoutB(LoadResult& result, size_t table_offset) {
    size_t n = tracks_.size();
    consolidated_table_offset_ = table_offset;

    // Read every track's header from the consolidated table first (cheap,
    // and gives us channel counts needed before any chain search).
    for (size_t i = 0; i < n; i++) {
        size_t off = table_offset + i * kMarkerSlotStride;
        eaac::Header h;
        if (!ReadEaacHeaderWithLeadIn(off, 4, &h)) {
            return false; // not actually a clean N-entry table; not layout B
        }
        tracks_[i].primary = h;
    }

    size_t header_table_end = table_offset + n * kMarkerSlotStride;

    // Small gap, then the first chain. Scan forward for the first position
    // where track 0's declared-size chain validates exactly (same bounded
    // search used for every subsequent track - track 0 just happens to
    // need it too here, unlike Layout A where track 0's offset is exact).
    size_t cursor = header_table_end;
    constexpr size_t kSearchWindow = 0x1000;

    for (size_t i = 0; i < n; i++) {
        TrackInfo& t = tracks_[i];
        long best_n = -1;
        size_t best_delta = 0;
        for (size_t delta = 0; delta < kSearchWindow; delta++) {
            long r = ValidateExactChain(cursor + delta, t.table_size);
            if (r >= 0) { best_n = r; best_delta = delta; break; }
        }
        if (best_n < 0) {
            t.located = false;
            t.locate_note = "could not find a byte offset within " + std::to_string(kSearchWindow) +
                             " bytes of the expected position where a " + std::to_string(t.table_size) +
                             "-byte chain validates exactly";
            result.warnings.push_back("track " + std::to_string(i) + ": " + t.locate_note);
            return i > 0; // if we got at least track 0, still report Layout B with a partial track list
        }
        t.chain_offset = cursor + best_delta;
        t.gap_before_chain = best_delta;
        t.chain_length = size_t(t.table_size);
        t.located = true;
        t.locate_note = best_delta == 0 ? "validated (exact, no gap)"
                                         : "validated (" + std::to_string(best_delta) + "-byte gap before this track's chain)";
        cursor = t.chain_offset + t.chain_length;
    }

    // Strongest possible sanity check: does the fully-chained walk across
    // every track land exactly on the true end of the file?
    if (cursor != data_.size()) {
        result.warnings.push_back(
            "note: after locating all tracks, cursor (" + std::to_string(cursor) +
            ") does not exactly match file size (" + std::to_string(data_.size()) +
            ") - " + std::to_string(long(data_.size()) - long(cursor)) + " trailing bytes unaccounted for");
    }

    return true;
}

// ---- Layout A: per-track interleaved marker slots (hub_mus.mus-style) ----

bool MusFile::LocateTrackA(TrackInfo& t, size_t search_start, size_t search_window) {
    if (t.index == 0) {
        eaac::Header h;
        if (!ReadEaacHeaderWithLeadIn(search_start, 0, &h)) {
            t.locate_note = "expected track 0 header not found at computed data start";
            return false;
        }
        if (!StrongTripleSignature(search_start, kMarkerSlotStride, 0)) {
            t.locate_note = "header at data start didn't repeat across 3 marker slots as expected";
            return false;
        }
        t.local_header_offset = search_start;
        t.chain_offset = search_start + kLayoutALocalHeaderSize;
        t.primary = h;
        t.located = true;
        t.locate_note = "validated";
        return true;
    }

    for (size_t off = search_start; off < search_start + search_window && off < data_.size(); off += 4) {
        eaac::Header h;
        if (ReadEaacHeaderWithLeadIn(off, 0, &h) && StrongTripleSignature(off, kMarkerSlotStride, 0)) {
            t.local_header_offset = off;
            t.chain_offset = off + kLayoutALocalHeaderSize;
            t.primary = h;
            t.located = true;
            t.locate_note = "found via forward scan";
            return true;
        }
    }
    t.locate_note = "could not find this track's header within the scan window";
    return false;
}

bool MusFile::LoadLayoutA(LoadResult& result, size_t data_start) {
    size_t n = tracks_.size();
    size_t cursor = data_start;
    bool any_located = false;

    for (size_t i = 0; i < n; i++) {
        TrackInfo& t = tracks_[i];
        size_t search_start = cursor;
        size_t search_window = 0x1000;

        if (!LocateTrackA(t, search_start, search_window)) {
            result.warnings.push_back("track " + std::to_string(i) + ": " + t.locate_note);
            break;
        }
        any_located = true;

        long chain_blocks = ValidateExactChain(t.chain_offset, t.table_size);
        if (chain_blocks < 0) {
            t.locate_note += " (header found, but block chain did not fill the table-declared "
                              "size cleanly)";
            result.warnings.push_back("track " + std::to_string(i) + ": chain validation failed");
            break;
        }
        t.chain_length = size_t(t.table_size);
        cursor = t.chain_offset + t.chain_length;
    }
    return any_located;
}

// ---- shared: extraction & import ----

eaac::ExtractResult MusFile::ExtractRawLayers(int track_index) const {
    eaac::ExtractResult r;
    if (track_index < 0 || size_t(track_index) >= tracks_.size()) {
        r.error = "invalid track index";
        return r;
    }
    const TrackInfo& t = tracks_[track_index];
    if (!t.located) {
        r.error = "track could not be located: " + t.locate_note;
        return r;
    }
    if (t.primary.codec != eaac::CODEC_EAXMA) {
        r.error = "unsupported codec for this track";
        return r;
    }
    size_t max_len = size_t(t.table_size) > 0 ? size_t(t.table_size) : (data_.size() - t.chain_offset);
    return eaac::ExtractEaXmaLayers(data_.data(), data_.size(), t.chain_offset, max_len,
                                     t.primary.channels);
}

eaac::ExtractPcmResult MusFile::ExtractPcmSamples(int track_index) const {
    eaac::ExtractPcmResult r;
    if (track_index < 0 || size_t(track_index) >= tracks_.size()) {
        r.error = "invalid track index";
        return r;
    }
    const TrackInfo& t = tracks_[track_index];
    if (!t.located) {
        r.error = "track could not be located: " + t.locate_note;
        return r;
    }
    if (t.primary.codec != eaac::CODEC_PCM16BE) {
        r.error = "this track isn't PCM16BE (codec 0x" + std::to_string(t.primary.codec) + ")";
        return r;
    }
    size_t max_len = size_t(t.table_size) > 0 ? size_t(t.table_size) : (data_.size() - t.chain_offset);
    return eaac::ExtractPcm16Be(data_.data(), data_.size(), t.chain_offset, max_len, t.primary.channels);
}

bool MusFile::WriteReplacedTo(const std::string& out_path, int track_index,
                               const eaac::Header& new_header,
                               const std::vector<uint8_t>& new_blocks,
                               std::string* error) const {
    if (track_index < 0 || size_t(track_index) >= tracks_.size() || !tracks_[track_index].located) {
        if (error) *error = "track not located; cannot import";
        return false;
    }
    const TrackInfo& t = tracks_[track_index];

    if (layout_ == Layout::InterleavedPerTrack) {
        if (track_index != 0) {
            if (error) *error = "only track 0 is supported for import in Layout A banks "
                                 "(its boundaries are the only ones fully validated)";
            return false;
        }
        std::vector<uint8_t> out;
        out.assign(data_.begin(), data_.begin() + t.local_header_offset);

        std::vector<uint8_t> local_header(data_.begin() + t.local_header_offset,
                                           data_.begin() + t.chain_offset);
        auto new_header_bytes = eaac::SerializeHeader(new_header);
        if (new_header_bytes.size() > kMarkerSlotStride) {
            if (error) *error = "internal error: serialized header (" +
                                 std::to_string(new_header_bytes.size()) +
                                 " bytes) doesn't fit in a single 16-byte marker slot";
            return false;
        }
        memcpy(local_header.data(), new_header_bytes.data(), new_header_bytes.size());

        out.insert(out.end(), local_header.begin(), local_header.end());
        out.insert(out.end(), new_blocks.begin(), new_blocks.end());

        size_t old_chain_end = t.chain_offset + t.chain_length;
        out.insert(out.end(), data_.begin() + old_chain_end, data_.end());

        size_t new_track0_size = new_blocks.size();
        size_t size_field_off = kTableStart + 0 * kRecordStride + 16;
        if (size_field_off + 4 <= out.size()) {
            uint32_t v = uint32_t(new_track0_size);
            out[size_field_off + 0] = uint8_t(v >> 24);
            out[size_field_off + 1] = uint8_t(v >> 16);
            out[size_field_off + 2] = uint8_t(v >> 8);
            out[size_field_off + 3] = uint8_t(v);
        }

        FILE* f = fopen(out_path.c_str(), "wb");
        if (!f) { if (error) *error = "could not create output file: " + out_path; return false; }
        bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
        fclose(f);
        if (!ok && error) *error = "write error";
        return ok;

    } else if (layout_ == Layout::ConsolidatedTable) {
        // Replace this track's chain region in place. Everything after it
        // (subsequent tracks' chains) shifts by the size delta, which is
        // fine since Layout B locates every OTHER track via the same
        // bounded search rather than fixed offsets - but to keep this
        // import self-contained and not require re-locating the whole
        // file, only the LAST track in physical order is safely
        // replaceable with a different-sized chain without needing to
        // rewrite everything after it. For any other track, we splice and
        // shift, which is still correct - just note it explicitly here so
        // this isn't a silent assumption.
        std::vector<uint8_t> out;
        out.assign(data_.begin(), data_.begin() + t.chain_offset);

        // Update this track's consolidated header table entry (h1/h2) in place.
        size_t header_off = consolidated_table_offset_ + size_t(track_index) * kMarkerSlotStride + 4;
        auto new_header_bytes = eaac::SerializeHeader(new_header);
        if (new_header_bytes.size() != 8) {
            if (error) *error = "this bank's per-track header table only has 8 bytes of space "
                                 "per track (no room for loop_start/loop_offset) - looping "
                                 "imports aren't structurally possible for this bank layout. "
                                 "Every real .mus track observed uses loop_flag=0 already, so "
                                 "this shouldn't come up in normal use; if it did, something "
                                 "upstream set loop_flag on a .mus import unexpectedly.";
            return false;
        }
        if (header_off + 8 <= out.size()) {
            memcpy(out.data() + header_off, new_header_bytes.data(), 8);
        }

        out.insert(out.end(), new_blocks.begin(), new_blocks.end());

        size_t old_chain_end = t.chain_offset + t.chain_length;
        out.insert(out.end(), data_.begin() + old_chain_end, data_.end());

        // Update this track's bank-table SIZE field.
        size_t size_field_off = kTableStart + size_t(track_index) * kRecordStride + 16;
        if (size_field_off + 4 <= out.size()) {
            uint32_t v = uint32_t(new_blocks.size());
            out[size_field_off + 0] = uint8_t(v >> 24);
            out[size_field_off + 1] = uint8_t(v >> 16);
            out[size_field_off + 2] = uint8_t(v >> 8);
            out[size_field_off + 3] = uint8_t(v);
        }

        FILE* f = fopen(out_path.c_str(), "wb");
        if (!f) { if (error) *error = "could not create output file: " + out_path; return false; }
        bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
        fclose(f);
        if (!ok && error) *error = "write error";
        return ok;
    }

    if (error) *error = "unknown bank layout; cannot import";
    return false;
}

} // namespace mus
