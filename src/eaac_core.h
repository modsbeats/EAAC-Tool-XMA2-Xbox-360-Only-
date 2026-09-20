// eaac_core.h
//
// EA "EAAudioCore" (aka SND10) stream header + block-chain parsing.
// This is the common engine shared by EA's .SNR/.SNS, .SPS, .SNU, .SBR/.SBS
// and .MUS pseudo-formats. This project only implements the pieces needed
// for .SNU (standalone) and .MUS (multi-track bank), and only the codecs
// actually observed: EA-XMA (0x03, a block-wrapped raw XMA2 stream) and
// PCM16BE (0x02, used here as the *import* fallback codec since it's a
// fully supported EAAC codec that needs no external encoder).
//
// Format knowledge in this file was reconstructed and *validated byte-exact*
// against the two sample files (d_lwyr_xxx_0005af7_exa.snu, hub_mus.mus)
// supplied by the user, cross-checked against the publicly available
// open-source vgmstream project's EAAC parser (src/meta/ea_eaac*.c,
// src/meta/ea_eaac_streamfile.h), which documents this exact header/block
// layout. No proprietary EA code, tools, or documentation were used.

#pragma once
#include <cstdint>
#include <vector>
#include <string>

namespace eaac {

// ---- codec ids (low nibble of the header's first byte-pair) ----
enum Codec : uint8_t {
    CODEC_NONE      = 0x00,
    CODEC_RESERVED  = 0x01,
    CODEC_PCM16BE   = 0x02,   // fully generic, always playable -> our import fallback
    CODEC_EAXMA     = 0x03,   // EA's block-wrapped raw XMA2 -> what both sample files use
    CODEC_XAS1      = 0x04,
    CODEC_EALAYER3_V1       = 0x05,
    CODEC_EALAYER3_V2_PCM   = 0x06,
    CODEC_EALAYER3_V2_SPIKE = 0x07,
    CODEC_GCADPCM   = 0x08,
    CODEC_EASPEEX   = 0x09,
    CODEC_EATRAX    = 0x0a,
    CODEC_EAMP3     = 0x0b,
    CODEC_EAOPUS    = 0x0c,
};

enum StreamType : uint8_t {
    TYPE_RAM        = 0x00,
    TYPE_STREAM     = 0x01,
    TYPE_GIGASAMPLE = 0x02,
};

// EA block flags (version 0, used by .snu / .mus)
constexpr uint8_t BLOCKID0_DATA = 0x00;
constexpr uint8_t BLOCKID0_END  = 0x80;

constexpr size_t  XMA_FRAME_SIZE = 0x800; // 2048 bytes, one XMA2 packet

// The 8-16 byte EAAC per-track header (this is the "SNR" header).
struct Header {
    int version = 0;          // 0 or 1
    int codec = 0;            // Codec enum
    int channels = 0;
    int sample_rate = 0;
    int type = 0;             // StreamType
    bool loop_flag = false;
    uint32_t num_samples = 0;
    int32_t loop_start = 0;
    int32_t loop_end = 0;
    uint32_t header_size = 8; // bytes consumed by the header itself
    bool valid = false;
};

// Parses an 8/12/16-byte big-endian EAAC header at `offset` in `data`.
// Does NOT validate that block data follows - caller should also sanity
// check via TryReadBlockChainLength() before trusting a candidate offset.
Header ParseHeader(const uint8_t* data, size_t size, size_t offset);

// Serializes a Header back to bytes (big-endian), for repacking on import.
// Returns the header bytes; header.header_size tells you how many there are.
std::vector<uint8_t> SerializeHeader(const Header& h);

// One "layer" is a raw elementary substream: EA-XMA packs channels as
// 1-2ch layers (mono file = 1 layer, stereo = 1 layer, 4ch = 2 layers, etc).
// This is what you feed to an XMA2 decoder after wrapping it in a minimal
// RIFF/XMA2WAVEFORMATEX header (see xma2_bridge.h).
struct ExtractResult {
    bool ok = false;
    std::string error;
    std::vector<std::vector<uint8_t>> layers; // raw XMA2 elementary bytes, per layer
    uint32_t total_physical_bytes = 0;         // bytes consumed in the source blob
};

// Reads the EA block chain (starting exactly at `stream_offset`, immediately
// after the header) for codec EA-XMA, and extracts each layer's raw XMA2
// bytes with EA's per-block mini-headers stripped out. `channels` determines
// the layer count: layers = (channels+1)/2.
//
// `max_len` bounds how far into `data` we're allowed to read (needed for
// .mus, where multiple tracks are packed back to back - we must not read
// past this track's declared size).
ExtractResult ExtractEaXmaLayers(const uint8_t* data, size_t data_size,
                                  size_t stream_offset, size_t max_len,
                                  int channels);

// Reads a PCM16BE-coded block chain (used for files WE wrote on import)
// and returns interleaved PCM16 samples (host byte order, i.e. LE).
struct ExtractPcmResult {
    bool ok = false;
    std::string error;
    std::vector<int16_t> samples; // interleaved
};
ExtractPcmResult ExtractPcm16Be(const uint8_t* data, size_t data_size,
                                 size_t stream_offset, size_t max_len,
                                 int channels);

// ---- repacking (import) ----

// Builds a full EA block chain (header bytes are NOT included, caller
// prepends SerializeHeader) for PCM16BE: simplest, always-correct import
// path that needs no external encoder. `pcm` is interleaved 16-bit samples.
std::vector<uint8_t> BuildPcm16BeBlocks(const std::vector<int16_t>& pcm, int channels,
                                         size_t max_block_payload = 0x8000);

// Builds a full EA block chain for EA-XMA from already-encoded raw XMA2
// elementary streams (one per layer - typically produced by an external
// XMA2 encoder, see xma2_bridge.h). This performs the inverse of
// ExtractEaXmaLayers(): re-adds EA's per-block mini-headers and 0x00/0x80
// block flags.
//
// Each layer is kept whole in ONE block. `total_num_samples` is written
// into that block's per-block sample count field (real files put a
// genuine, meaningful value there; earlier versions of this function
// hardcoded 0).
//
// This function's implementation has a real history worth knowing before
// changing it again - see the detailed comment in eaac_core.cpp. Short
// version: a multi-block version (matching real files' many-small-blocks
// structure) was implemented, verified safe against bitstream corruption
// via a dedicated test, and shipped - but tested silently failed in an
// actual Xenia Canary run (hardware-accurate XMA2 decode emulation),
// while this single-block version has actual positive signal behind it
// (this app's own FFmpeg-based decode pipeline). The likely reason the
// multi-block version failed despite passing its own corruption test:
// its per-block sample counts were only proportional estimates, not
// exact, and a hardware-accurate decoder may be far stricter about that
// than FFmpeg is. Fully closing the gap to real files' structure would
// need actual XMA2 bitstream parsing to compute exact per-block counts,
// which isn't implemented here.
std::vector<uint8_t> BuildEaXmaBlocks(const std::vector<std::vector<uint8_t>>& layers,
                                       uint32_t total_num_samples,
                                       size_t max_block_payload = 0x8000);

} // namespace eaac
