#include <cstdio>
#include <vector>
#include "eaac_core.h"
#include "mus_container.h"
#include "wav_io.h"

int main() {
    // Step 1: load the real 6-track bank.
    mus::MusFile f;
    auto r = f.Load("/mnt/user-data/uploads/hub_mus.mus");
    printf("initial load: ok=%d tracks_located=%zu\n", r.ok, f.tracks().size());

    // Step 2: simulate importing a MISMATCHED mono WAV into track 0 as
    // PCM16BE (the exact scenario the user hit - track 0 is 6-channel,
    // importing 1-channel audio without converting first).
    std::vector<int16_t> mono_pcm(48000, 1234); // 1 second of mono @ 48kHz
    eaac::Header new_header = f.tracks()[0].primary;
    new_header.codec = eaac::CODEC_PCM16BE;
    new_header.channels = 1; // deliberately mismatched vs original 6
    new_header.sample_rate = 48000;
    new_header.num_samples = uint32_t(mono_pcm.size());
    auto new_blocks = eaac::BuildPcm16BeBlocks(mono_pcm, 1);

    std::string err;
    bool wok = f.WriteReplacedTo("/home/claude/mismatched_test.mus", 0, new_header, new_blocks, &err);
    printf("write mismatched track0: ok=%d err=%s\n", wok, err.c_str());
    if (!wok) return 1;

    // Step 3: THE ACTUAL BUG TEST - reopen the file and check whether ALL
    // tracks are still found, not just track 0.
    mus::MusFile f2;
    auto r2 = f2.Load("/home/claude/mismatched_test.mus");
    printf("\nreopen after mismatched import: ok=%d warnings=%zu\n", r2.ok, r2.warnings.size());
    for (auto& w : r2.warnings) printf("  warning: %s\n", w.c_str());

    int located = 0;
    for (auto& t : f2.tracks()) {
        printf("  track %d: located=%d codec=%d ch=%d note=%s\n",
               t.index, t.located, t.primary.codec, t.primary.channels, t.locate_note.c_str());
        if (t.located) located++;
    }
    printf("\nresult: %d / %zu tracks still located after one mismatched PCM16BE import\n",
           located, f2.tracks().size());

    if (located == int(f2.tracks().size())) {
        printf("PASS: whole bank still loads correctly, not just the modified track\n");
    } else {
        printf("FAIL: the bug is still present\n");
        return 1;
    }

    // Step 4: confirm track0 (the PCM16BE one) actually plays back correctly too.
    auto pcm_extract = f2.ExtractPcmSamples(0);
    printf("\ntrack0 PCM16BE extract: ok=%d err=%s samples=%zu\n",
           pcm_extract.ok, pcm_extract.error.c_str(), pcm_extract.samples.size());

    // Step 5: confirm track1 (still EA-XMA, untouched) still extracts fine too.
    auto xma_extract = f2.ExtractRawLayers(1);
    printf("track1 (untouched EA-XMA) extract: ok=%d err=%s layers=%zu\n",
           xma_extract.ok, xma_extract.error.c_str(), xma_extract.layers.size());

    return 0;
}
