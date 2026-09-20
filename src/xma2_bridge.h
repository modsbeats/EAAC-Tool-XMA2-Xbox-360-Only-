// xma2_bridge.h
//
// Bridges raw elementary XMA2 byte streams (as extracted from EA's block
// chain by eaac_core) to actual PCM audio.
//
// DECODE: fully solved. We wrap the raw XMA2 bytes in a minimal
// RIFF/XMA2WAVEFORMATEX header (the same trick vgmstream's FFmpeg backend
// uses - this project independently re-derives and validates the same
// wrapper) and hand it to ffmpeg.exe as a subprocess. FFmpeg's XMA2 decoder
// is LGPL and redistributable; no Microsoft code is involved.
//
// ENCODE: NOT solved, and can't be from here. Microsoft never published the
// XMA encoder outside the (NDA'd) Xbox 360 XDK, and no open-source project
// has ever implemented an XMA2 encoder (FFmpeg is decode-only). There is no
// legally distributable, technically available way for this app to
// generate real XMA2 bytes on its own. Import therefore supports two paths:
//   1) External encoder hook: if the user has legitimate access to an XMA2
//      encoder binary (e.g. xma2encode.exe from the Xbox 360 XDK, or a
//      licensed middleware's converter), the app can shell out to it.
//   2) PCM16BE fallback: EAAudioCore is a generic multi-codec runtime, and
//      codec 0x02 (raw PCM16BE) is just as valid a header tag as EA-XMA.
//      Tagging re-imported audio as PCM16BE produces a file the original
//      game's audio runtime should still load and play correctly, just
//      uncompressed.
#pragma once
#include <cstdint>
#include <vector>
#include <string>

namespace xma2 {

// Builds a minimal RIFF/WAVE file with an XMA2WAVEFORMATEX "fmt " chunk
// around raw elementary XMA2 bytes, suitable for feeding to ffmpeg.
std::vector<uint8_t> WrapRawXmaAsRiff(const std::vector<uint8_t>& raw_xma,
                                       int32_t sample_count, int channels,
                                       int sample_rate, int block_size = 0x8000,
                                       int block_count = 0);

struct DecodeResult {
    bool ok = false;
    std::string error;
    std::vector<int16_t> samples; // interleaved PCM16, decoded from ffmpeg output
    int channels = 0;
    int sample_rate = 0;
};

// Decodes ONE layer's raw XMA2 bytes to PCM via an external ffmpeg.exe.
// `ffmpeg_path` should point at ffmpeg.exe (bundle it alongside this app,
// or let the user configure the path in Settings).
DecodeResult DecodeLayerViaFfmpeg(const std::string& ffmpeg_path,
                                   const std::vector<uint8_t>& raw_xma,
                                   int32_t sample_count, int layer_channels,
                                   int sample_rate);

struct ChannelConvertResult {
    bool ok = false;
    std::string error;
    std::vector<int16_t> samples; // interleaved, at the new channel count / sample rate
    int channels = 0;
    int sample_rate = 0;
};

// Converts PCM to a different channel count and/or sample rate via ffmpeg
// (channel remix + resampling in one pass), used to automatically fix an
// import mismatch instead of writing a track whose technical parameters
// don't match what the game's audio engine expects for that slot.
//
// Sample rate matters just as much as channel count here, and was missed
// in an earlier version of this function: real Xbox 360 XMA2 hardware
// only supports 4 discrete sample rates (24000/32000/44100/48000 Hz,
// selected via a 2-bit code in the hardware decode context - confirmed
// against Xenia's own emulation source). If an imported WAV's native rate
// doesn't match what the target slot's header declares (which, since it
// came from a real game file, is guaranteed to already be one of those 4
// valid rates), playback comes out pitched/sped up or slowed down -
// exactly the symptom that led to this fix. Pass 0 for either
// target_channels or target_sample_rate to leave that dimension
// unchanged.
ChannelConvertResult ConvertAudioViaFfmpeg(const std::string& ffmpeg_path,
                                            const std::vector<int16_t>& pcm,
                                            int channels, int sample_rate,
                                            int target_channels, int target_sample_rate);

struct EncodeResult {
    bool ok = false;
    std::string error;
    std::vector<uint8_t> raw_xma; // elementary XMA2 bytes, EA mini-header NOT included
};

// Attempts to encode PCM to raw XMA2 via an EXTERNAL encoder binary that the
// user must supply (see file header comment - this app cannot do this
// itself). `encoder_path` and `encoder_args_template` are read from
// Settings; the template should contain {in} and {out} placeholders for
// the temp WAV input and temp XMA/RIFF output paths, e.g.:
//   "-i {in} -o {out} -q 60"   (illustrative only - syntax is whatever the
//                                specific external tool expects)
// If encoder_path is empty, returns ok=false with a clear explanatory error
// instead of silently failing.
EncodeResult EncodeLayerViaExternalTool(const std::string& encoder_path,
                                         const std::string& encoder_args_template,
                                         const std::vector<int16_t>& pcm,
                                         int channels, int sample_rate);

} // namespace xma2
