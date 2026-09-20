#include "snu_container.h"
#include <cstdio>
#include <cstring>

namespace snu {

namespace {
uint32_t ReadU32BE(const uint8_t* d, size_t off) {
    return (uint32_t(d[off]) << 24) | (uint32_t(d[off + 1]) << 16) |
           (uint32_t(d[off + 2]) << 8) | uint32_t(d[off + 3]);
}
uint32_t ReadU32LE(const uint8_t* d, size_t off) {
    return uint32_t(d[off]) | (uint32_t(d[off + 1]) << 8) |
           (uint32_t(d[off + 2]) << 16) | (uint32_t(d[off + 3]) << 24);
}
uint8_t ReadU8(const uint8_t* d, size_t off) { return d[off]; }
} // namespace

LoadResult SnuFile::Load(const std::string& path) {
    LoadResult result;

    FILE* f = fopen(path.c_str(), "rb");
    if (!f) { result.error = "could not open file: " + path; return result; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0x18) { fclose(f); result.error = "file too small to be a .snu"; return result; }
    data_.resize(size_t(sz));
    if (fread(data_.data(), 1, data_.size(), f) != data_.size()) {
        fclose(f); result.error = "read error"; return result;
    }
    fclose(f);

    // Endianness of the outer pre-header's body_offset field varies by
    // platform build; try big-endian first (observed on the validated
    // sample), fall back to little-endian if the resulting offset doesn't
    // point at a plausible EA block flag byte.
    auto plausible_body_offset = [&](uint32_t off) {
        return off >= 0x10 && off < data_.size() &&
               (ReadU8(data_.data(), off) == eaac::BLOCKID0_DATA ||
                ReadU8(data_.data(), off) == eaac::BLOCKID0_END);
    };

    uint32_t body_off_be = ReadU32BE(data_.data(), 0x08);
    uint32_t body_off_le = ReadU32LE(data_.data(), 0x08);

    if (plausible_body_offset(body_off_be)) {
        body_offset_ = body_off_be;
    } else if (plausible_body_offset(body_off_le)) {
        body_offset_ = body_off_le;
    } else {
        result.error = "could not locate the audio block chain "
                        "(unrecognized .snu variant, or file is corrupt)";
        return result;
    }

    header_ = eaac::ParseHeader(data_.data(), data_.size(), 0x10);
    if (!header_.valid) {
        result.error = "EAAC header at offset 0x10 failed validation";
        return result;
    }

    result.ok = true;
    return result;
}

eaac::ExtractResult SnuFile::ExtractRawLayers() const {
    if (header_.codec != eaac::CODEC_EAXMA) {
        eaac::ExtractResult r;
        r.error = "only the EA-XMA codec is currently supported for extraction "
                  "(this file uses codec 0x" +
                  std::to_string(header_.codec) + ")";
        return r;
    }
    size_t max_len = data_.size() - body_offset_;
    return eaac::ExtractEaXmaLayers(data_.data(), data_.size(), body_offset_, max_len,
                                     header_.channels);
}

eaac::ExtractPcmResult SnuFile::ExtractPcmSamples() const {
    eaac::ExtractPcmResult r;
    if (header_.codec != eaac::CODEC_PCM16BE) {
        r.error = "this track isn't PCM16BE (codec 0x" + std::to_string(header_.codec) + ")";
        return r;
    }
    size_t max_len = data_.size() - body_offset_;
    return eaac::ExtractPcm16Be(data_.data(), data_.size(), body_offset_, max_len, header_.channels);
}

bool SnuFile::WriteReplacedTo(const std::string& out_path,
                               const eaac::Header& new_header,
                               const std::vector<uint8_t>& new_blocks,
                               std::string* error) const {
    std::vector<uint8_t> out;
    out.assign(data_.begin(), data_.begin() + body_offset_);

    auto header_bytes = eaac::SerializeHeader(new_header);
    if (0x10 + header_bytes.size() > out.size()) {
        if (error) *error = "internal error: new header does not fit before body_offset";
        return false;
    }
    memcpy(out.data() + 0x10, header_bytes.data(), header_bytes.size());

    out.insert(out.end(), new_blocks.begin(), new_blocks.end());

    FILE* f = fopen(out_path.c_str(), "wb");
    if (!f) { if (error) *error = "could not create output file: " + out_path; return false; }
    bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    if (!ok && error) *error = "write error";
    return ok;
}

} // namespace snu
