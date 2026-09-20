#include <cstdio>
#include "eaac_core.h"
#include "mus_container.h"
#include "wav_io.h"

int main() {
    mus::MusFile f;
    auto r = f.Load("/mnt/user-data/uploads/cheater.mus");
    printf("initial load: ok=%d tracks located=%zu\n", r.ok, f.tracks().size());

    // Simulate importing a MISMATCHED mono WAV into track 0 as PCM16BE
    // (exactly what the user did that triggered the crash-on-reopen bug).
    std::vector<int16_t> fake_mono_pcm(48000, 1000); // 1 sec of a tone, MONO
    eaac::Header new_header = f.tracks()[0].primary;
    new_header.codec = eaac::CODEC_PCM16BE;
    new_header.channels = 1; // mismatched on purpose - the original is 6ch
    new_header.sample_rate = 48000;
    new_header.num_samples = uint32_t(fake_mono_pcm.size());

    auto new_blocks = eaac::BuildPcm16BeBlocks(fake_mono_pcm, 1);
    std::string err;
    bool ok = f.WriteReplacedTo("/home/claude/cheater_mismatched_track0.mus", 0, new_header, new_blocks, &err);
    printf("import (mismatched channels, PCM16BE) into track0: ok=%d err=%s\n", ok, err.c_str());
    if (!ok) return 1;

    // Now reopen the SAVED file - this is exactly the step that crashed/failed before.
    mus::MusFile f2;
    auto r2 = f2.Load("/home/claude/cheater_mismatched_track0.mus");
    printf("\nREOPEN after import: ok=%d err=%s warnings=%zu\n", r2.ok, r2.error.c_str(), r2.warnings.size());
    for (auto& w : r2.warnings) printf("  warning: %s\n", w.c_str());

    int located = 0;
    for (auto& t : f2.tracks()) if (t.located) located++;
    printf("located %d / %zu tracks after reopen (should still be 72, not just fewer)\n",
           located, f2.tracks().size());

    printf("track0 after reopen: codec=%d channels=%d (should be codec=2/PCM16BE, channels=1)\n",
           f2.tracks()[0].primary.codec, f2.tracks()[0].primary.channels);
    printf("track1 after reopen: codec=%d channels=%d (should be UNCHANGED: codec=3/EAXMA, channels=6)\n",
           f2.tracks()[1].primary.codec, f2.tracks()[1].primary.channels);

    // Confirm track0's PCM16BE audio is actually extractable/playable now.
    auto pcm_extract = f2.ExtractPcmSamples(0);
    printf("\ntrack0 PCM16BE extraction: ok=%d err=%s samples=%zu\n",
           pcm_extract.ok, pcm_extract.error.c_str(), pcm_extract.samples.size());

    // Confirm track1 (untouched, still EA-XMA) still extracts fine too.
    auto xma_extract = f2.ExtractRawLayers(1);
    printf("track1 EA-XMA extraction (should be unaffected): ok=%d err=%s layers=%zu\n",
           xma_extract.ok, xma_extract.error.c_str(), xma_extract.layers.size());

    return 0;
}
