#include "sbk_container.h"
#include <cstdio>
#include <cstring>

namespace sbk {

namespace {
uint32_t ReadU32BE(const std::vector<uint8_t>& d, size_t off) {
    if (off + 4 > d.size()) return 0;
    return (uint32_t(d[off]) << 24) | (uint32_t(d[off + 1]) << 16) |
           (uint32_t(d[off + 2]) << 8) | uint32_t(d[off + 3]);
}
void PutU32BE(std::vector<uint8_t>& v, size_t off, uint32_t val) {
    v[off + 0] = uint8_t(val >> 24);
    v[off + 1] = uint8_t(val >> 16);
    v[off + 2] = uint8_t(val >> 8);
    v[off + 3] = uint8_t(val);
}
} // namespace

LoadResult SbkFile::Load(const std::string& path) {
    LoadResult result;

    FILE* f = fopen(path.c_str(), "rb");
    if (!f) { result.error = "could not open file: " + path; return result; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0x20) { fclose(f); result.error = "file too small to be this .sbk format"; return result; }
    data_.resize(size_t(sz));
    if (fread(data_.data(), 1, data_.size(), f) != data_.size()) {
        fclose(f); result.error = "read error"; return result;
    }
    fclose(f);

    // Magic check: accept "sbnk" directly, or the byte-swapped "knbs"
    // (this project's sample uses this form; fields are then big-endian,
    // consistent with every other EA format handled by this app).
    bool magic_sbnk = memcmp(data_.data(), "sbnk", 4) == 0;
    bool magic_knbs = memcmp(data_.data(), "knbs", 4) == 0;
    if (!magic_sbnk && !magic_knbs) {
        result.error = "not an EA .sbk file (missing sbnk/knbs magic)";
        return result;
    }

    sdat_size_ = ReadU32BE(data_, 0x0C);
    sdat_offset_ = ReadU32BE(data_, 0x10);

    if (sdat_offset_ + sdat_size_ != data_.size()) {
        result.error = "sdat_offset + sdat_size does not match file size - "
                        "unrecognized .sbk variant or corrupt file";
        return result;
    }
    if (sdat_offset_ + 8 > data_.size()) {
        result.error = "sdat chunk offset out of range";
        return result;
    }

    bool sub_sdat = memcmp(data_.data() + sdat_offset_, "sdat", 4) == 0;
    bool sub_tads = memcmp(data_.data() + sdat_offset_, "tads", 4) == 0;
    if (!sub_sdat && !sub_tads) {
        result.error = "sound-data sub-chunk is not the 'sdat'/'tads' variant this app supports "
                        "(BNKl/BNKb older-format banks aren't implemented)";
        return result;
    }

    uint32_t total_streams = ReadU32BE(data_, sdat_offset_ + 0x04);
    table_offset_ = sdat_offset_ + 0x08;

    if (table_offset_ + size_t(total_streams) * 0x10 > data_.size()) {
        result.error = "stream table extends past end of file - corrupt or unrecognized variant";
        return result;
    }

    streams_.clear();
    streams_.resize(total_streams);
    for (uint32_t i = 0; i < total_streams; i++) {
        size_t entry_off = table_offset_ + size_t(i) * 0x10;
        uint32_t table_index = ReadU32BE(data_, entry_off + 0x00);
        uint32_t stream_rel_offset = ReadU32BE(data_, entry_off + 0x08);

        StreamInfo& s = streams_[i];
        s.index = int(i);
        s.stream_offset = sdat_offset_ + stream_rel_offset;

        if (table_index != i) {
            result.warnings.push_back("stream " + std::to_string(i) +
                                       ": table index field mismatch (got " +
                                       std::to_string(table_index) + ") - offsets may be unreliable");
        }

        eaac::Header h = eaac::ParseHeader(data_.data(), data_.size(), s.stream_offset);
        if (!h.valid || h.codec != eaac::CODEC_EAXMA) {
            s.located = false;
            result.warnings.push_back("stream " + std::to_string(i) +
                                       ": header at its table offset did not parse as a valid EA-XMA stream");
            continue;
        }
        s.primary = h;
    }

    // region_size = gap to the next stream's start (or end of sdat chunk
    // for the last one). Streams are assumed stored in table order -
    // validated true for every stream checked in the reference file.
    size_t sdat_end = sdat_offset_ + sdat_size_;
    for (size_t i = 0; i < streams_.size(); i++) {
        size_t region_end = (i + 1 < streams_.size()) ? streams_[i + 1].stream_offset : sdat_end;
        if (region_end > streams_[i].stream_offset) {
            streams_[i].region_size = region_end - streams_[i].stream_offset;
        } else {
            streams_[i].located = false;
            result.warnings.push_back("stream " + std::to_string(i) +
                                       ": next stream's offset isn't after this one's - "
                                       "streams may not be in table order for this file");
        }
    }

    result.ok = true;
    return result;
}

eaac::ExtractResult SbkFile::ExtractRawLayers(int stream_index) const {
    eaac::ExtractResult r;
    if (stream_index < 0 || size_t(stream_index) >= streams_.size()) {
        r.error = "invalid stream index";
        return r;
    }
    const StreamInfo& s = streams_[stream_index];
    if (!s.located) {
        r.error = "stream could not be validated";
        return r;
    }
    size_t header_size = s.primary.header_size;
    size_t chain_offset = s.stream_offset + header_size;
    size_t max_len = s.region_size > header_size ? s.region_size - header_size : 0;
    return eaac::ExtractEaXmaLayers(data_.data(), data_.size(), chain_offset, max_len,
                                     s.primary.channels);
}

bool SbkFile::WriteReplacedTo(const std::string& out_path, int stream_index,
                               const eaac::Header& new_header,
                               const std::vector<uint8_t>& new_blocks,
                               std::string* error) const {
    if (stream_index < 0 || size_t(stream_index) >= streams_.size() || !streams_[stream_index].located) {
        if (error) *error = "stream not located; cannot import";
        return false;
    }
    const StreamInfo& s = streams_[stream_index];

    auto new_header_bytes = eaac::SerializeHeader(new_header);
    if (new_header_bytes.size() != s.primary.header_size) {
        // Header size can only change if loop_flag toggles on/off; since
        // this stream's region is exactly sized to its old content, a
        // different header size shifts everything after it by a few
        // bytes too - handled below the same way a content-size change is,
        // just folded into the same delta.
    }

    size_t old_region_end = s.stream_offset + s.region_size;
    size_t new_stream_total = new_header_bytes.size() + new_blocks.size();
    long delta = long(new_stream_total) - long(s.region_size);

    std::vector<uint8_t> out;
    out.reserve(data_.size() + (delta > 0 ? size_t(delta) : 0));

    // Everything before this stream's data: unchanged.
    out.assign(data_.begin(), data_.begin() + s.stream_offset);
    // This stream's new header + blocks.
    out.insert(out.end(), new_header_bytes.begin(), new_header_bytes.end());
    out.insert(out.end(), new_blocks.begin(), new_blocks.end());
    // Everything after this stream's old region: unchanged content, shifted.
    out.insert(out.end(), data_.begin() + old_region_end, data_.end());

    // Fix up: sdat_size (outer header), and every stream table entry from
    // this one's index onward (their absolute file positions all moved by
    // `delta`, and stream_offset is relative-to-sdat_offset so a pure
    // shift with no re-basing needed since sdat_offset itself doesn't move).
    uint32_t new_sdat_size = uint32_t(long(sdat_size_) + delta);
    PutU32BE(out, 0x0C, new_sdat_size);

    for (size_t i = size_t(stream_index) + 1; i < streams_.size(); i++) {
        size_t entry_off = table_offset_ + i * 0x10;
        uint32_t old_rel = ReadU32BE(data_, entry_off + 0x08);
        uint32_t new_rel = uint32_t(long(old_rel) + delta);
        if (entry_off + 0x0C <= out.size()) {
            PutU32BE(out, entry_off + 0x08, new_rel);
        }
    }

    FILE* f = fopen(out_path.c_str(), "wb");
    if (!f) { if (error) *error = "could not create output file: " + out_path; return false; }
    bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    if (!ok && error) *error = "write error";
    return ok;
}

} // namespace sbk
