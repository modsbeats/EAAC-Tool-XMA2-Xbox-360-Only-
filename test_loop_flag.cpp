#include <cstdio>
#include <cstring>
#include "eaac_core.h"
#include "snu_container.h"
#include "wav_io.h"

int main() {
    snu::SnuFile f;
    auto r = f.Load("/mnt/user-data/uploads/spr_amb_int_generic_qd_01_exa.snu");
    printf("load ok=%d\n", r.ok);
    const auto& orig = f.header();
    printf("original: loop_flag=%d channels=%d num_samples=%u\n", orig.loop_flag, orig.channels, orig.num_samples);

    // Simulate DoImport's header construction (mirroring main.cpp exactly).
    eaac::Header new_header = orig;
    new_header.channels = orig.channels;
    new_header.num_samples = 48000; // pretend 1 second of new audio
    new_header.loop_flag = orig.loop_flag; // the actual fix
    new_header.loop_start = 0;
    new_header.codec = eaac::CODEC_PCM16BE;

    auto header_bytes = eaac::SerializeHeader(new_header);
    printf("serialized header: %zu bytes (expect 16 for loop_flag=1, type=STREAM)\n", header_bytes.size());

    // Round-trip: parse it back exactly like the real file loader would.
    // Pad to a plausible container (8 leading junk bytes to mimic offset 0x10 start).
    std::vector<uint8_t> buf(header_bytes.size() + 4, 0xAA); // trailing junk after header, like real block data
    memcpy(buf.data(), header_bytes.data(), header_bytes.size());
    auto reparsed = eaac::ParseHeader(buf.data(), buf.size(), 0);
    printf("reparsed: valid=%d loop_flag=%d channels=%d header_size=%u\n",
           reparsed.valid, reparsed.loop_flag, reparsed.channels, reparsed.header_size);

    if (reparsed.valid && reparsed.loop_flag == orig.loop_flag) {
        printf("PASS: loop_flag correctly round-trips (was silently forced to 0 before this fix)\n");
    } else {
        printf("FAIL\n");
        return 1;
    }
    return 0;
}
