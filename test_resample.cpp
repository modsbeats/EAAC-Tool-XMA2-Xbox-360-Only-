#include <cstdio>
#include <cmath>
#include "xma2_bridge.h"
#include "wav_io.h"

int main() {
    // Simulate a "short sound" WAV at a mismatched sample rate (44100 Hz,
    // a very common default for short SFX exported from audio editors)
    // being imported into a slot that expects 48000 Hz (what every real
    // sample file examined in this project actually uses).
    const int src_rate = 44100;
    const int target_rate = 48000;
    const int channels = 1;
    const double freq = 440.0; // A4 tone, easy to sanity-check by ear/analysis
    const int duration_samples = src_rate; // 1 second

    std::vector<int16_t> tone(duration_samples);
    for (int i = 0; i < duration_samples; i++) {
        tone[i] = int16_t(8000.0 * sin(2.0 * M_PI * freq * i / src_rate));
    }

    auto result = xma2::ConvertAudioViaFfmpeg("/usr/bin/ffmpeg", tone, channels, src_rate,
                                               channels, target_rate);
    printf("convert ok=%d err=%s\n", result.ok, result.error.c_str());
    if (!result.ok) return 1;

    printf("input:  %d samples @ %d Hz = %.3f sec\n", int(tone.size()), src_rate,
           double(tone.size()) / src_rate);
    printf("output: %zu samples @ %d Hz = %.3f sec\n", result.samples.size(), result.sample_rate,
           double(result.samples.size()) / result.sample_rate);

    double duration_error = std::abs(double(result.samples.size()) / result.sample_rate - 1.0);
    bool rate_correct = (result.sample_rate == target_rate);
    bool duration_correct = (duration_error < 0.01); // within 10ms

    printf("\nsample_rate correct (%d): %s\n", target_rate, rate_correct ? "YES" : "NO");
    printf("duration still ~1.0 sec (proves it's a real resample, not just a relabeled rate): %s\n",
           duration_correct ? "YES" : "NO");

    if (rate_correct && duration_correct) {
        printf("\nPASS: without this fix, a 44100Hz clip mislabeled as 48000Hz would play "
               "%.1f%% too fast\n", (48000.0/44100.0 - 1.0) * 100.0);
        return 0;
    }
    printf("\nFAIL\n");
    return 1;
}
