#include <cstdio>
#include "eaac_core.h"
#include "mus_container.h"

int main() {
    mus::MusFile f;
    auto r = f.Load("/mnt/user-data/uploads/cheater.mus");
    printf("load ok=%d err=%s layout=%d warnings=%zu\n", r.ok, r.error.c_str(),
           int(r.layout), r.warnings.size());
    for (auto& w : r.warnings) printf("  warning: %s\n", w.c_str());

    int located_count = 0;
    for (auto& t : f.tracks()) {
        if (t.located) located_count++;
    }
    printf("located %d / %zu tracks\n", located_count, f.tracks().size());

    // print first 10 and last 3 for a spot check
    auto print_track = [](const mus::TrackInfo& t) {
        if (t.located) {
            double dur = t.primary.sample_rate > 0 ? double(t.primary.num_samples) / t.primary.sample_rate : 0;
            printf("  track %2d: ch=%d sr=%d ns=%u dur=%.2fs chain_off=%zu size=%u gap=%zu note=%s\n",
                   t.index, t.primary.channels, t.primary.sample_rate, t.primary.num_samples, dur,
                   t.chain_offset, t.table_size, t.gap_before_chain, t.locate_note.c_str());
        } else {
            printf("  track %2d: NOT LOCATED - %s\n", t.index, t.locate_note.c_str());
        }
    };
    for (int i = 0; i < 10 && i < int(f.tracks().size()); i++) print_track(f.tracks()[i]);
    printf("  ...\n");
    for (int i = int(f.tracks().size()) - 3; i < int(f.tracks().size()); i++)
        if (i >= 0) print_track(f.tracks()[i]);

    // decode a couple of tracks end to end to prove extraction works too,
    // not just boundary detection
    for (int idx : {0, 3, 71}) {
        if (idx >= int(f.tracks().size())) continue;
        auto extract = f.ExtractRawLayers(idx);
        printf("track %d extract: ok=%d err=%s layers=%zu\n", idx, extract.ok, extract.error.c_str(),
               extract.layers.size());
        if (extract.ok) {
            const auto& h = f.tracks()[idx].primary;
            // decode just layer 0 via ffmpeg as a spot check
            FILE* wf = fopen("/tmp/_ck.xma", "wb");
            // minimal riff wrap (mono/stereo assumption for layer0)
            auto& raw = extract.layers[0];
            auto put32 = [](std::vector<uint8_t>& v, uint32_t x){for(int i=0;i<4;i++)v.push_back(uint8_t(x>>(8*i)));};
            auto put16 = [](std::vector<uint8_t>& v, uint16_t x){for(int i=0;i<2;i++)v.push_back(uint8_t(x>>(8*i)));};
            std::vector<uint8_t> buf;
            int ch = 2;
            buf.insert(buf.end(),{'R','I','F','F'}); put32(buf,0); buf.insert(buf.end(),{'W','A','V','E'});
            buf.insert(buf.end(),{'f','m','t',' '}); put32(buf,0x34);
            put16(buf,0x0166); put16(buf,uint16_t(ch)); put32(buf,uint32_t(h.sample_rate));
            put32(buf,uint32_t(h.sample_rate)*ch/2); put16(buf,uint16_t(ch*2)); put16(buf,16);
            put16(buf,0x22); put16(buf,1); put32(buf,3);
            put32(buf, uint32_t(h.num_samples)*ch*2); put32(buf,0x8000);
            put32(buf,0);put32(buf,0);put32(buf,0);put32(buf,0);
            buf.push_back(0);buf.push_back(4);put16(buf,0);
            buf.insert(buf.end(),{'d','a','t','a'}); put32(buf,uint32_t(raw.size()));
            uint32_t rs = uint32_t(buf.size())-8+uint32_t(raw.size());
            buf[4]=uint8_t(rs);buf[5]=uint8_t(rs>>8);buf[6]=uint8_t(rs>>16);buf[7]=uint8_t(rs>>24);
            buf.insert(buf.end(), raw.begin(), raw.end());
            fwrite(buf.data(),1,buf.size(),wf); fclose(wf);
            int rc = system("ffmpeg -y -loglevel error -i /tmp/_ck.xma /tmp/_ck.wav");
            printf("  layer0 ffmpeg decode rc=%d\n", rc);
        }
    }
    return 0;
}
