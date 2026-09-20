// main.cpp - native Win32 GUI shell (no console window). Ties together
// snu_container / mus_container / eaac_core / xma2_bridge / wav_io.
//
// Build note: this file only needs user32/gdi32/comctl32/comdlg32/winmm,
// no external GUI toolkit. The audio codec work (ffmpeg.exe for decode, an
// optional external tool for real XMA2 encode) happens out-of-process, see
// xma2_bridge.h for why.

#define NOMINMAX          // windows.h's min/max macros break std::min/std::max
                          // (this is what caused the C2589/C2059/E0040 build
                          // errors on line 297 under MSVC - windows.h was
                          // defining "min" as a macro, so "std::min(...)"
                          // literally expanded to "std::((...)<(...)?...)"
                          // which isn't valid syntax)
#define _CRT_SECURE_NO_WARNINGS // silence MSVC's fopen/strncpy deprecation
                                 // warnings-as-errors (SDL checks promote
                                 // C4996 to a hard error by default); the
                                 // fopen/fwrite/fread usage throughout this
                                 // project is fine as-is, just not using the
                                 // MSVC-only _s variants
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <mmsystem.h>
#include <shlobj.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>
#include <memory>

#include "eaac_core.h"
#include "snu_container.h"
#include "mus_container.h"
#include "sbk_container.h"
#include "xma2_bridge.h"
#include "wav_io.h"
#include "process_util.h"

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "winmm.lib")

namespace {

constexpr int ID_LISTVIEW = 1001;
constexpr int ID_STATUSBAR = 1002;
constexpr int ID_MENU_OPEN = 2001;
constexpr int ID_MENU_EXPORT = 2002;
constexpr int ID_MENU_EXPORT_ALL = 2010;
constexpr int ID_MENU_IMPORT_PCM = 2003;
constexpr int ID_MENU_IMPORT_XMA = 2004;
constexpr int ID_MENU_SETTINGS = 2005;
constexpr int ID_MENU_EXIT = 2006;
constexpr int ID_MENU_ABOUT = 2007;
constexpr int ID_MENU_PLAY = 2008;
constexpr int ID_MENU_STOP = 2009;
constexpr int ID_BTN_PLAY = 3001;
constexpr int ID_BTN_STOP = 3002;
constexpr UINT WM_APP_PLAYBACK_DONE = WM_APP + 1;

enum class ContainerKind { None, Snu, Mus, Sbk };

struct AppState {
    HWND hwnd = nullptr;
    HWND list_view = nullptr;
    HWND status_bar = nullptr;

    ContainerKind kind = ContainerKind::None;
    std::string current_path;

    snu::SnuFile snu_file;
    mus::MusFile mus_file;
    sbk::SbkFile sbk_file;

    // Playback: PlaySound(SND_MEMORY|SND_ASYNC) needs its source buffer to
    // stay alive for the duration of playback, so we own it here and only
    // free/replace it after explicitly stopping or starting new playback.
    std::vector<uint8_t> playback_wav_buffer;
    bool is_playing = false;
    int playing_track_index = -1;
    HWND toolbar = nullptr;
    HWND play_label = nullptr;

    // Settings, persisted to a small INI-style file next to the exe.
    std::string ffmpeg_path = "ffmpeg.exe";
    std::string external_encoder_path;
    std::string external_encoder_args = "{in} /TargetFile {out}"; // matches xma2encode.exe
};

AppState g_state;

std::string GetExeDir() {
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string s(path);
    size_t pos = s.find_last_of("\\/");
    return pos == std::string::npos ? "" : s.substr(0, pos + 1);
}

std::string SettingsPath() { return GetExeDir() + "settings.ini"; }

void LoadSettings() {
    std::string path = SettingsPath();
    char buf[1024];
    GetPrivateProfileStringA("settings", "ffmpeg_path", "ffmpeg.exe", buf, sizeof(buf), path.c_str());
    g_state.ffmpeg_path = buf;
    GetPrivateProfileStringA("settings", "encoder_path", "", buf, sizeof(buf), path.c_str());
    g_state.external_encoder_path = buf;
    GetPrivateProfileStringA("settings", "encoder_args", "{in} /TargetFile {out}", buf, sizeof(buf), path.c_str());
    g_state.external_encoder_args = buf;
}

void SaveSettings() {
    std::string path = SettingsPath();
    WritePrivateProfileStringA("settings", "ffmpeg_path", g_state.ffmpeg_path.c_str(), path.c_str());
    WritePrivateProfileStringA("settings", "encoder_path", g_state.external_encoder_path.c_str(), path.c_str());
    WritePrivateProfileStringA("settings", "encoder_args", g_state.external_encoder_args.c_str(), path.c_str());
}

void SetStatus(const std::string& text) {
    SendMessageA(g_state.status_bar, SB_SETTEXTA, 0, LPARAM(text.c_str()));
}

void ShowError(const std::string& text) {
    MessageBoxA(g_state.hwnd, text.c_str(), "Error", MB_OK | MB_ICONERROR);
}

std::string CodecName(int codec) {
    switch (codec) {
        case eaac::CODEC_PCM16BE: return "PCM16BE";
        case eaac::CODEC_EAXMA: return "EA-XMA (XMA2)";
        case eaac::CODEC_XAS1: return "EA-XAS";
        default: return "codec 0x" + std::to_string(codec);
    }
}

// ---- ListView population ----

void ClearListView() {
    ListView_DeleteAllItems(g_state.list_view);
}

void AddRow(int index, const std::string& label, const std::string& codec,
            int channels, int sample_rate, double duration_sec, const std::string& note) {
    LVITEMA item{};
    item.mask = LVIF_TEXT | LVIF_PARAM;
    item.iItem = index;
    item.iSubItem = 0;
    std::string idx_str = std::to_string(index);
    item.pszText = const_cast<char*>(idx_str.c_str());
    item.lParam = index;
    int row = ListView_InsertItem(g_state.list_view, &item);

    auto SetSub = [&](int col, const std::string& text) {
        ListView_SetItemText(g_state.list_view, row, col, const_cast<char*>(text.c_str()));
    };
    SetSub(1, label);
    SetSub(2, codec);
    SetSub(3, std::to_string(channels));
    SetSub(4, std::to_string(sample_rate));
    char dur[64];
    snprintf(dur, sizeof(dur), "%.2f s", duration_sec);
    SetSub(5, dur);
    SetSub(6, note);
}

void RefreshListFromSnu() {
    ClearListView();
    const auto& h = g_state.snu_file.header();
    double dur = h.sample_rate > 0 ? double(h.num_samples) / h.sample_rate : 0.0;
    AddRow(0, "(single stream)", CodecName(h.codec), h.channels, h.sample_rate, dur, "validated");
}

void RefreshListFromMus() {
    ClearListView();
    const auto& tracks = g_state.mus_file.tracks();
    for (auto& t : tracks) {
        if (t.located) {
            double dur = t.primary.sample_rate > 0
                             ? double(t.primary.num_samples) / t.primary.sample_rate
                             : 0.0;
            AddRow(t.index, "track " + std::to_string(t.index), CodecName(t.primary.codec),
                   t.primary.channels, t.primary.sample_rate, dur, t.locate_note);
        } else {
            AddRow(t.index, "track " + std::to_string(t.index), "-", 0, 0, 0.0,
                   "NOT LOCATED: " + t.locate_note);
        }
    }
}

void RefreshListFromSbk() {
    ClearListView();
    const auto& streams = g_state.sbk_file.streams();
    for (auto& s : streams) {
        if (s.located) {
            double dur = s.primary.sample_rate > 0
                             ? double(s.primary.num_samples) / s.primary.sample_rate
                             : 0.0;
            AddRow(s.index, "stream " + std::to_string(s.index), CodecName(s.primary.codec),
                   s.primary.channels, s.primary.sample_rate, dur, "validated");
        } else {
            AddRow(s.index, "stream " + std::to_string(s.index), "-", 0, 0, 0.0, "NOT LOCATED");
        }
    }
}

int SelectedIndex() {
    int sel = ListView_GetNextItem(g_state.list_view, -1, LVNI_SELECTED);
    return sel;
}

// ---- file dialogs ----

std::string OpenFileDialog(const char* filter) {
    char file[MAX_PATH] = {0};
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_state.hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameA(&ofn)) return file;
    return "";
}

std::string SaveFileDialog(const char* filter, const char* default_ext) {
    char file[MAX_PATH] = {0};
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_state.hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_OVERWRITEPROMPT;
    ofn.lpstrDefExt = default_ext;
    if (GetSaveFileNameA(&ofn)) return file;
    return "";
}

std::string BrowseForFolder(const char* title) {
    char path[MAX_PATH] = {0};
    BROWSEINFOA bi{};
    bi.hwndOwner = g_state.hwnd;
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST pidl = SHBrowseForFolderA(&bi);
    if (!pidl) return "";
    BOOL ok = SHGetPathFromIDListA(pidl, path);
    CoTaskMemFree(pidl);
    return ok ? path : "";
}

// Builds a filesystem-safe filename stem for a track, since track names
// can (in principle) contain characters Windows won't allow in a path.
std::string SanitizeFilename(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (char c : in) {
        if (strchr("<>:\"/\\|?*", c) || (unsigned char)c < 0x20) out.push_back('_');
        else out.push_back(c);
    }
    return out;
}

// ---- actions ----

void DoOpen() {
    std::string path = OpenFileDialog(
        "EA Audio (*.snu;*.mus;*.sbk)\0*.snu;*.mus;*.sbk\0SNU files\0*.snu\0MUS bank files\0*.mus\0"
        "SBK soundbank files\0*.sbk\0All files\0*.*\0\0");
    if (path.empty()) return;

    std::string ext;
    size_t dot = path.find_last_of('.');
    if (dot != std::string::npos) ext = path.substr(dot + 1);
    for (auto& c : ext) c = char(tolower(c));

    if (ext == "snu") {
        auto result = g_state.snu_file.Load(path);
        if (!result.ok) { ShowError("Failed to open .snu: " + result.error); return; }
        g_state.kind = ContainerKind::Snu;
        g_state.current_path = path;
        RefreshListFromSnu();
        SetStatus("Opened " + path + " (1 stream)");
    } else if (ext == "mus") {
        auto result = g_state.mus_file.Load(path);
        if (!result.ok) { ShowError("Failed to open .mus: " + result.error); return; }
        g_state.kind = ContainerKind::Mus;
        g_state.current_path = path;
        RefreshListFromMus();
        std::string msg = "Opened " + path + " (" +
                           std::to_string(g_state.mus_file.tracks().size()) + " tracks)";
        if (!result.warnings.empty()) msg += " - " + std::to_string(result.warnings.size()) + " warning(s), see track notes";
        SetStatus(msg);
    } else if (ext == "sbk") {
        auto result = g_state.sbk_file.Load(path);
        if (!result.ok) { ShowError("Failed to open .sbk: " + result.error); return; }
        g_state.kind = ContainerKind::Sbk;
        g_state.current_path = path;
        RefreshListFromSbk();
        std::string msg = "Opened " + path + " (" +
                           std::to_string(g_state.sbk_file.streams().size()) + " streams)";
        if (!result.warnings.empty()) msg += " - " + std::to_string(result.warnings.size()) + " warning(s), see notes";
        SetStatus(msg);
    } else {
        ShowError("Unrecognized extension. Expected .snu, .mus, or .sbk");
    }
}

// Shared decode path used by both Export (writes to disk) and Preview
// (plays from memory). Decodes every layer via ffmpeg and interleaves them
// back into a single N-channel PCM buffer.
struct DecodedTrack {
    bool ok = false;
    std::string error;
    std::vector<int16_t> pcm;
    int channels = 0;
    int sample_rate = 0;
};

DecodedTrack DecodeSelectedTrack(int sel) {
    DecodedTrack result;

    eaac::Header header;
    if (g_state.kind == ContainerKind::Snu) {
        header = g_state.snu_file.header();
    } else if (g_state.kind == ContainerKind::Mus) {
        header = g_state.mus_file.tracks()[sel].primary;
    } else if (g_state.kind == ContainerKind::Sbk) {
        header = g_state.sbk_file.streams()[sel].primary;
    } else {
        result.error = "no file open";
        return result;
    }

    // PCM16BE tracks (the always-works import fallback) are already
    // decoded audio - no XMA2/ffmpeg step needed at all. Handling this
    // codec here (rather than erroring out, which is what happened
    // before) is what lets you actually play back or export a track after
    // importing it via the PCM16BE path.
    if (header.codec == eaac::CODEC_PCM16BE) {
        eaac::ExtractPcmResult pcm_extract;
        if (g_state.kind == ContainerKind::Snu) pcm_extract = g_state.snu_file.ExtractPcmSamples();
        else if (g_state.kind == ContainerKind::Mus) pcm_extract = g_state.mus_file.ExtractPcmSamples(sel);
        // SBK PCM16BE import isn't implemented (see DoImport) - EA-XMA only for this format so far.
        if (!pcm_extract.ok) {
            result.error = "Could not extract PCM16BE audio: " + pcm_extract.error;
            return result;
        }
        result.ok = true;
        result.pcm = std::move(pcm_extract.samples);
        result.channels = header.channels;
        result.sample_rate = header.sample_rate;
        return result;
    }

    if (header.codec != eaac::CODEC_EAXMA) {
        result.error = "Codec 0x" + std::to_string(header.codec) +
                        " isn't supported for playback/export yet (only EA-XMA and PCM16BE are).";
        return result;
    }

    eaac::ExtractResult extract;
    if (g_state.kind == ContainerKind::Snu) {
        extract = g_state.snu_file.ExtractRawLayers();
    } else if (g_state.kind == ContainerKind::Mus) {
        extract = g_state.mus_file.ExtractRawLayers(sel);
    } else {
        extract = g_state.sbk_file.ExtractRawLayers(sel);
    }

    if (!extract.ok) {
        result.error = "Could not extract audio: " + extract.error;
        return result;
    }

    int layers = int(extract.layers.size());
    std::vector<std::vector<int16_t>> layer_pcm(layers);

    for (int i = 0; i < layers; i++) {
        int layer_channels = (i == layers - 1 && (header.channels % 2 == 1)) ? 1 : 2;
        auto dec = xma2::DecodeLayerViaFfmpeg(g_state.ffmpeg_path, extract.layers[i],
                                               int32_t(header.num_samples), layer_channels,
                                               header.sample_rate);
        if (!dec.ok) {
            result.error = "Layer " + std::to_string(i) + " decode failed: " + dec.error;
            return result;
        }
        layer_pcm[i] = std::move(dec.samples);
    }

    // Interleave layers -> final channel order (matches EA-XMA's own layer
    // ordering: concatenate each layer's channels per sample frame).
    std::vector<int16_t> final_pcm;
    if (layers == 1) {
        final_pcm = std::move(layer_pcm[0]);
    } else {
        size_t frames = layer_pcm[0].size() / 2;
        for (auto& lp : layer_pcm) frames = std::min(frames, lp.size() / (lp.size() >= 2 ? 2 : 1));
        for (size_t f = 0; f < frames; f++) {
            for (int i = 0; i < layers; i++) {
                int ch = (i == layers - 1 && (header.channels % 2 == 1)) ? 1 : 2;
                for (int c = 0; c < ch; c++) {
                    size_t idx = f * ch + c;
                    if (idx < layer_pcm[i].size()) final_pcm.push_back(layer_pcm[i][idx]);
                }
            }
        }
    }

    result.ok = true;
    result.pcm = std::move(final_pcm);
    result.channels = header.channels;
    result.sample_rate = header.sample_rate;
    return result;
}

// Downmixes interleaved N-channel PCM to stereo for in-app preview.
// PlaySound() (the simple Win32 audio API used for preview) cannot
// reliably play more than 2 channels: anything beyond stereo requires a
// WAVEFORMATEXTENSIBLE "fmt " chunk with an explicit channel mask, which
// PlaySound's playback path doesn't handle consistently across systems -
// in practice this means multi-channel tracks (all of this format's music
// content: 4ch ambient loops, 6ch/5.1 hub and bank music) silently fail to
// play in-app, while mono dialogue lines play fine. Downmixing sidesteps
// the problem entirely rather than fighting extensible-format edge cases
// for a quick preview feature. Export-to-WAV keeps the true channel count
// (see wav_io.cpp, which now emits proper WAVEFORMATEXTENSIBLE for
// channels > 2) since a real media player has no trouble with it.
std::vector<int16_t> DownmixToStereo(const std::vector<int16_t>& pcm, int channels) {
    if (channels <= 2) return pcm;
    size_t frames = pcm.size() / size_t(channels);
    std::vector<int16_t> out;
    out.reserve(frames * 2);

    // Common channel layouts this format actually produces, per the
    // SpeakerMaskFor() convention used elsewhere in this codebase:
    //   1ch: C
    //   2ch: L R
    //   4ch: L R LS RS       (quad / ambient surround loops)
    //   6ch: L R C LFE LS RS (5.1)
    for (size_t f = 0; f < frames; f++) {
        const int16_t* s = &pcm[f * channels];
        int32_t left, right;
        if (channels == 4) {
            // L R LS RS -> fold rear channels in at reduced level
            left = int32_t(s[0]) + int32_t(s[2]) / 2;
            right = int32_t(s[1]) + int32_t(s[3]) / 2;
        } else if (channels == 6) {
            // L R C LFE LS RS -> standard-ish downmix
            int32_t c_half = int32_t(s[2]) / 2;
            left = int32_t(s[0]) + c_half + int32_t(s[4]) / 2;
            right = int32_t(s[1]) + c_half + int32_t(s[5]) / 2;
        } else {
            // Unknown layout: average all channels into both L and R
            // rather than guessing a speaker mapping.
            int32_t sum = 0;
            for (int c = 0; c < channels; c++) sum += s[c];
            left = right = sum / channels;
        }
        auto clamp16 = [](int32_t v) {
            if (v > 32767) return int16_t(32767);
            if (v < -32768) return int16_t(-32768);
            return int16_t(v);
        };
        out.push_back(clamp16(left));
        out.push_back(clamp16(right));
    }
    return out;
}

// Serializes PCM to an in-memory WAV byte buffer (same shape as
// wav::WriteFile, but no disk I/O - used for PlaySound(SND_MEMORY)).
// Always mono or stereo by this point (see DownmixToStereo above) so a
// plain WAVEFORMATEX is always valid here.
std::vector<uint8_t> PcmToWavBytes(const std::vector<int16_t>& pcm, int channels, int sample_rate) {
    std::vector<uint8_t> out;
    auto put32 = [&](uint32_t v) { for (int i = 0; i < 4; i++) out.push_back(uint8_t(v >> (8*i))); };
    auto put16 = [&](uint16_t v) { for (int i = 0; i < 2; i++) out.push_back(uint8_t(v >> (8*i))); };
    uint32_t data_size = uint32_t(pcm.size() * 2);
    uint16_t block_align = uint16_t(channels * 2);
    out.insert(out.end(), {'R','I','F','F'}); put32(36 + data_size);
    out.insert(out.end(), {'W','A','V','E'});
    out.insert(out.end(), {'f','m','t',' '}); put32(16);
    put16(1); put16(uint16_t(channels)); put32(uint32_t(sample_rate));
    put32(uint32_t(sample_rate) * block_align); put16(block_align); put16(16);
    out.insert(out.end(), {'d','a','t','a'}); put32(data_size);
    size_t base = out.size();
    out.resize(base + data_size);
    memcpy(out.data() + base, pcm.data(), data_size);
    return out;
}

void DoStopPreview() {
    if (g_state.is_playing) {
        PlaySoundA(nullptr, nullptr, SND_PURGE);
        g_state.is_playing = false;
        g_state.playing_track_index = -1;
        SetWindowTextA(g_state.play_label, "");
        SetStatus("Playback stopped.");
    }
}

void DoPreview() {
    int sel = SelectedIndex();
    if (sel < 0) { ShowError("Select a track first."); return; }

    DoStopPreview(); // stop anything currently playing before decoding the next one

    SetStatus("Decoding for preview...");
    auto dec = DecodeSelectedTrack(sel);
    if (!dec.ok) { ShowError("Preview failed: " + dec.error); SetStatus("Ready"); return; }

    int original_channels = dec.channels;
    std::vector<int16_t> preview_pcm = DownmixToStereo(dec.pcm, dec.channels);
    int preview_channels = (original_channels <= 2) ? original_channels : 2;

    g_state.playback_wav_buffer = PcmToWavBytes(preview_pcm, preview_channels, dec.sample_rate);

    BOOL ok = PlaySoundA(LPCSTR(g_state.playback_wav_buffer.data()), nullptr,
                          SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
    if (!ok) {
        ShowError("Windows could not start playback (PlaySound failed).");
        SetStatus("Ready");
        return;
    }

    g_state.is_playing = true;
    g_state.playing_track_index = sel;
    double dur = dec.sample_rate > 0 ? double(dec.pcm.size()) / dec.channels / dec.sample_rate : 0.0;
    char buf[160];
    if (original_channels > 2) {
        snprintf(buf, sizeof(buf), "Playing track %d (%.1f sec, %d ch downmixed to stereo for preview, %d Hz)",
                 sel, dur, original_channels, dec.sample_rate);
    } else {
        snprintf(buf, sizeof(buf), "Playing track %d (%.1f sec, %d ch, %d Hz)", sel, dur,
                 original_channels, dec.sample_rate);
    }
    SetWindowTextA(g_state.play_label, buf);
    SetStatus(buf);
}

void DoExport() {
    int sel = SelectedIndex();
    if (sel < 0) { ShowError("Select a track first."); return; }

    SetStatus("Decoding via ffmpeg...");
    auto dec = DecodeSelectedTrack(sel);
    if (!dec.ok) { ShowError(dec.error); SetStatus("Ready"); return; }

    std::string out_path = SaveFileDialog("WAV files\0*.wav\0\0", "wav");
    if (out_path.empty()) return;

    std::string werr;
    if (!wav::WriteFile(out_path, dec.pcm, dec.channels, dec.sample_rate, &werr)) {
        ShowError("Could not write WAV: " + werr);
        return;
    }
    SetStatus("Exported to " + out_path);
}

// Number of tracks in the currently open file, for batch export/UI
// purposes: 1 for a standalone .snu (it's always just one stream), or the
// bank's track count for a .mus.
int TrackCount() {
    if (g_state.kind == ContainerKind::Snu) return 1;
    if (g_state.kind == ContainerKind::Mus) return int(g_state.mus_file.tracks().size());
    if (g_state.kind == ContainerKind::Sbk) return int(g_state.sbk_file.streams().size());
    return 0;
}

void DoExportAll() {
    int count = TrackCount();
    if (count <= 0) { ShowError("Open a file first."); return; }

    std::string folder = BrowseForFolder("Choose a folder to extract all tracks into");
    if (folder.empty()) return;

    // Base name for the output files: the opened file's own name (without
    // extension), so files from different banks don't collide if exported
    // into the same folder, e.g. "cheater_track_007.wav".
    std::string base = g_state.current_path;
    size_t slash = base.find_last_of("\\/");
    if (slash != std::string::npos) base = base.substr(slash + 1);
    size_t dot = base.find_last_of('.');
    if (dot != std::string::npos) base = base.substr(0, dot);
    base = SanitizeFilename(base);

    int ok_count = 0;
    std::vector<std::string> failures;

    for (int i = 0; i < count; i++) {
        char buf[64];
        snprintf(buf, sizeof(buf), "Extracting track %d / %d...", i + 1, count);
        SetStatus(buf);
        // Repaint the status bar between tracks - this loop can take a
        // while for a large bank, and a frozen-looking window with no
        // feedback is worse than a slightly busy one.
        UpdateWindow(g_state.status_bar);

        // Skip tracks the .mus loader couldn't confidently locate, rather
        // than fail the whole batch over one bad entry - report them in
        // the summary instead.
        if (g_state.kind == ContainerKind::Mus && !g_state.mus_file.tracks()[i].located) {
            failures.push_back("track " + std::to_string(i) + ": not located in this bank");
            continue;
        }
        if (g_state.kind == ContainerKind::Sbk && !g_state.sbk_file.streams()[i].located) {
            failures.push_back("stream " + std::to_string(i) + ": not located in this bank");
            continue;
        }

        auto dec = DecodeSelectedTrack(i);
        if (!dec.ok) {
            failures.push_back("track " + std::to_string(i) + ": " + dec.error);
            continue;
        }

        char name[80];
        snprintf(name, sizeof(name), "%s_track_%03d.wav", base.c_str(), i);
        std::string out_path = folder + "\\" + name;

        std::string werr;
        if (!wav::WriteFile(out_path, dec.pcm, dec.channels, dec.sample_rate, &werr)) {
            failures.push_back("track " + std::to_string(i) + ": could not write WAV (" + werr + ")");
            continue;
        }
        ok_count++;
    }

    std::string summary = "Extracted " + std::to_string(ok_count) + " / " + std::to_string(count) +
                           " tracks to " + folder;
    SetStatus(summary);

    if (!failures.empty()) {
        std::string msg = summary + "\n\n" + std::to_string(failures.size()) + " track(s) failed:\n";
        size_t shown = 0;
        for (auto& f : failures) {
            if (shown >= 15) { msg += "...and " + std::to_string(failures.size() - shown) + " more\n"; break; }
            msg += "  " + f + "\n";
            shown++;
        }
        MessageBoxA(g_state.hwnd, msg.c_str(), "Extract All - some tracks failed", MB_OK | MB_ICONWARNING);
    } else {
        MessageBoxA(g_state.hwnd, summary.c_str(), "Extract All - done", MB_OK | MB_ICONINFORMATION);
    }
}

void DoImport(bool use_external_encoder) {
    int sel = SelectedIndex();
    if (sel < 0) { ShowError("Select a track first."); return; }
    if (g_state.kind == ContainerKind::Mus &&
        g_state.mus_file.layout() == mus::Layout::InterleavedPerTrack && sel != 0) {
        ShowError("Only track 0 can be imported into this .mus bank - it's the only track "
                   "whose boundaries are fully validated for this bank's layout.");
        return;
    }

    std::string wav_path = OpenFileDialog("WAV files (16-bit PCM)\0*.wav\0\0");
    if (wav_path.empty()) return;

    auto pcm = wav::ReadFile(wav_path);
    if (!pcm.ok) { ShowError("Could not read WAV: " + pcm.error); return; }

    eaac::Header orig_header;
    if (g_state.kind == ContainerKind::Snu) orig_header = g_state.snu_file.header();
    else if (g_state.kind == ContainerKind::Mus) orig_header = g_state.mus_file.tracks()[sel].primary;
    else orig_header = g_state.sbk_file.streams()[sel].primary;

    if (pcm.channels != orig_header.channels || pcm.sample_rate != orig_header.sample_rate) {
        char msg[512];
        snprintf(msg, sizeof(msg),
                 "This WAV is %d ch / %d Hz, but the original track is %d ch / %d Hz.\n\n"
                 "A mismatched channel count previously produced files that crashed on reopen "
                 "and played no audio in-game. A mismatched sample rate plays back pitched/sped "
                 "up or slowed down - real Xbox 360 XMA2 hardware only supports 4 exact sample "
                 "rates (24000/32000/44100/48000 Hz), so the game can't just adapt to whatever "
                 "rate the file happens to be. Convert automatically to %d ch / %d Hz via "
                 "ffmpeg instead?",
                 pcm.channels, pcm.sample_rate, orig_header.channels, orig_header.sample_rate,
                 orig_header.channels, orig_header.sample_rate);
        int choice = MessageBoxA(g_state.hwnd, msg, "Channel/sample rate mismatch", MB_YESNOCANCEL | MB_ICONWARNING);
        if (choice == IDCANCEL) return;
        if (choice == IDYES) {
            SetStatus("Converting channels/sample rate via ffmpeg...");
            auto converted = xma2::ConvertAudioViaFfmpeg(g_state.ffmpeg_path, pcm.samples,
                                                           pcm.channels, pcm.sample_rate,
                                                           orig_header.channels, orig_header.sample_rate);
            if (!converted.ok) {
                ShowError("Conversion failed: " + converted.error +
                          "\n\nImport cancelled rather than writing a mismatched file.");
                return;
            }
            pcm.samples = std::move(converted.samples);
            pcm.channels = converted.channels;
            pcm.sample_rate = converted.sample_rate;
        }
        // choice == IDNO: proceed with the mismatch deliberately (rare, advanced use only) -
        // the resulting file may not load correctly in-game; the user explicitly chose this.
    }

    eaac::Header new_header = orig_header;
    new_header.sample_rate = pcm.sample_rate;
    new_header.channels = pcm.channels;
    new_header.num_samples = uint32_t(pcm.samples.size() / pcm.channels);
    // Preserve the ORIGINAL track's loop_flag rather than force it off.
    // This matters specifically for .snu files: standalone streams can be
    // looping (loop_start/loop_offset fields), and most looping content
    // (ambient loops, background music stingers) is exactly the kind of
    // thing people re-import. Forcing loop_flag off here was silently
    // breaking every looping .snu import - the file would still decode
    // fine standalone, but the game would no longer know to loop it.
    // (.mus bank tracks structurally never use this - their per-track
    // header table only has room for 8 bytes, no loop fields at all -
    // every real .mus track observed has loop_flag=0 already, so this is
    // a no-op for .mus imports, not a behavior change there.)
    new_header.loop_flag = orig_header.loop_flag;
    new_header.loop_start = 0; // loop the whole re-imported clip from its
                                // start; we don't have a meaningful way to
                                // recompute the original's specific loop
                                // point for different audio content

    std::vector<uint8_t> new_blocks;

    if (use_external_encoder) {
        if (g_state.external_encoder_path.empty()) {
            ShowError("No external XMA2 encoder is configured (Tools > Settings). "
                      "This app cannot generate real XMA2 itself - see the README. "
                      "Use \"Import as PCM16BE\" instead, or configure an encoder.");
            return;
        }
        // Split interleaved PCM into per-layer stereo/mono chunks matching
        // EA-XMA's layer convention, encode each layer separately, then
        // rebuild the block chain.
        int channels = pcm.channels;
        int layers = (channels + 1) / 2;
        std::vector<std::vector<int16_t>> layer_pcm(layers);
        size_t frames = pcm.samples.size() / channels;
        for (size_t f = 0; f < frames; f++) {
            size_t base = f * channels;
            int consumed = 0;
            for (int i = 0; i < layers; i++) {
                int ch = (i == layers - 1 && (channels % 2 == 1)) ? 1 : 2;
                for (int c = 0; c < ch; c++) layer_pcm[i].push_back(pcm.samples[base + consumed++]);
            }
        }

        std::vector<std::vector<uint8_t>> raw_layers(layers);
        for (int i = 0; i < layers; i++) {
            int ch = (i == layers - 1 && (channels % 2 == 1)) ? 1 : 2;
            auto enc = xma2::EncodeLayerViaExternalTool(g_state.external_encoder_path,
                                                          g_state.external_encoder_args,
                                                          layer_pcm[i], ch, pcm.sample_rate);
            if (!enc.ok) { ShowError("Encoding layer " + std::to_string(i) + " failed: " + enc.error); return; }
            raw_layers[i] = std::move(enc.raw_xma);
        }
        new_header.codec = eaac::CODEC_EAXMA;
        new_blocks = eaac::BuildEaXmaBlocks(raw_layers, new_header.num_samples);
    } else {
        new_header.codec = eaac::CODEC_PCM16BE;
        new_blocks = eaac::BuildPcm16BeBlocks(pcm.samples, pcm.channels);
    }

    std::string out_path = SaveFileDialog(
        g_state.kind == ContainerKind::Snu ? "SNU files\0*.snu\0\0"
        : g_state.kind == ContainerKind::Mus ? "MUS files\0*.mus\0\0"
                                              : "SBK files\0*.sbk\0\0",
        g_state.kind == ContainerKind::Snu ? "snu"
        : g_state.kind == ContainerKind::Mus ? "mus" : "sbk");
    if (out_path.empty()) return;

    std::string err;
    bool ok;
    if (g_state.kind == ContainerKind::Snu) {
        ok = g_state.snu_file.WriteReplacedTo(out_path, new_header, new_blocks, &err);
    } else if (g_state.kind == ContainerKind::Mus) {
        ok = g_state.mus_file.WriteReplacedTo(out_path, sel, new_header, new_blocks, &err);
    } else {
        ok = g_state.sbk_file.WriteReplacedTo(out_path, sel, new_header, new_blocks, &err);
    }
    if (!ok) { ShowError("Import failed: " + err); return; }

    SetStatus(std::string("Imported -> ") + out_path +
              (use_external_encoder ? " (EA-XMA)" : " (PCM16BE fallback)"));
}

void DoSettings() {
    // Minimal, dependency-free settings prompt. A production build should
    // use a real dialog resource for editable fields; kept out of this
    // version for brevity - see README.
    MessageBoxA(g_state.hwnd,
                ("Current settings (edit settings.ini next to the .exe, then reopen the app):\n\n"
                 "ffmpeg_path = " + g_state.ffmpeg_path + "\n"
                 "encoder_path = " + g_state.external_encoder_path + "\n"
                 "encoder_args = " + g_state.external_encoder_args + "\n\n"
                 "encoder_path must point at a REAL Microsoft XMA2 encoder (this format's "
                 "codec is XMA2, not xWMA - they're different, easily confused). The known-"
                 "working one is xma2encode.exe (from the Xbox 360 XDK; some game modding "
                 "toolkits bundle a legitimate copy for asset pipeline use). Its calling "
                 "convention, matching the default encoder_args above:\n"
                 "  xma2encode.exe \"input.wav\" /TargetFile \"output.xma\"\n\n"
                 "xwmaencode.exe (Microsoft's xWMA tool) is a different, real, working "
                 "encoder, but for a codec this container format has no slot for - it will "
                 "NOT work here even though it runs fine on its own.\n\n"
                 "If you don't have a real XMA2 encoder, use \"Import WAV (PCM16BE)\" "
                 "instead - it needs no external tool and always works.").c_str(),
                "Settings", MB_OK | MB_ICONINFORMATION);
}

// ---- window proc ----

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_state.hwnd = hwnd;

            g_state.list_view = CreateWindowExA(
                0, WC_LISTVIEWA, "", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL,
                0, 0, 0, 0, hwnd, HMENU(ID_LISTVIEW), GetModuleHandleA(nullptr), nullptr);
            ListView_SetExtendedListViewStyle(g_state.list_view, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);

            const char* cols[] = {"#", "Track", "Codec", "Ch", "Rate", "Duration", "Notes"};
            int widths[] = {30, 90, 120, 30, 60, 80, 320};
            for (int i = 0; i < 7; i++) {
                LVCOLUMNA col{};
                col.mask = LVCF_TEXT | LVCF_WIDTH;
                col.pszText = const_cast<char*>(cols[i]);
                col.cx = widths[i];
                ListView_InsertColumn(g_state.list_view, i, &col);
            }

            g_state.status_bar = CreateWindowExA(
                0, STATUSCLASSNAMEA, "Ready", WS_CHILD | WS_VISIBLE,
                0, 0, 0, 0, hwnd, HMENU(ID_STATUSBAR), GetModuleHandleA(nullptr), nullptr);

            // Simple playback toolbar: Play/Stop buttons + a "now playing" label.
            g_state.toolbar = CreateWindowExA(
                0, "STATIC", "", WS_CHILD | WS_VISIBLE,
                0, 0, 0, 0, hwnd, nullptr, GetModuleHandleA(nullptr), nullptr);
            CreateWindowExA(0, "BUTTON", "> Play Selected", WS_CHILD | WS_VISIBLE,
                             4, 4, 130, 28, hwnd, HMENU(ID_BTN_PLAY), GetModuleHandleA(nullptr), nullptr);
            CreateWindowExA(0, "BUTTON", "Stop", WS_CHILD | WS_VISIBLE,
                             140, 4, 80, 28, hwnd, HMENU(ID_BTN_STOP), GetModuleHandleA(nullptr), nullptr);
            g_state.play_label = CreateWindowExA(
                0, "STATIC", "", WS_CHILD | WS_VISIBLE,
                228, 8, 640, 20, hwnd, nullptr, GetModuleHandleA(nullptr), nullptr);

            HMENU menu_bar = CreateMenu();
            HMENU file_menu = CreatePopupMenu();
            AppendMenuA(file_menu, MF_STRING, ID_MENU_OPEN, "&Open .snu / .mus...");
            AppendMenuA(file_menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuA(file_menu, MF_STRING, ID_MENU_EXPORT, "&Export Selected as WAV...");
            AppendMenuA(file_menu, MF_STRING, ID_MENU_EXPORT_ALL, "Export &All Tracks as WAV...");
            AppendMenuA(file_menu, MF_STRING, ID_MENU_IMPORT_PCM, "&Import WAV (PCM16BE, always works)...");
            AppendMenuA(file_menu, MF_STRING, ID_MENU_IMPORT_XMA, "Import WAV (&real XMA2, needs external encoder)...");
            AppendMenuA(file_menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuA(file_menu, MF_STRING, ID_MENU_EXIT, "E&xit");
            AppendMenuA(menu_bar, MF_POPUP, UINT_PTR(file_menu), "&File");

            HMENU playback_menu = CreatePopupMenu();
            AppendMenuA(playback_menu, MF_STRING, ID_MENU_PLAY, "&Play Selected\tSpace");
            AppendMenuA(playback_menu, MF_STRING, ID_MENU_STOP, "&Stop\tEsc");
            AppendMenuA(menu_bar, MF_POPUP, UINT_PTR(playback_menu), "&Playback");

            HMENU tools_menu = CreatePopupMenu();
            AppendMenuA(tools_menu, MF_STRING, ID_MENU_SETTINGS, "&Settings...");
            AppendMenuA(menu_bar, MF_POPUP, UINT_PTR(tools_menu), "&Tools");

            HMENU help_menu = CreatePopupMenu();
            AppendMenuA(help_menu, MF_STRING, ID_MENU_ABOUT, "&About");
            AppendMenuA(menu_bar, MF_POPUP, UINT_PTR(help_menu), "&Help");

            SetMenu(hwnd, menu_bar);
            LoadSettings();
            return 0;
        }
        case WM_SIZE: {
            RECT rc; GetClientRect(hwnd, &rc);
            RECT sb_rc{};
            SendMessageA(g_state.status_bar, WM_SIZE, 0, 0);
            GetWindowRect(g_state.status_bar, &sb_rc);
            int sb_height = sb_rc.bottom - sb_rc.top;
            constexpr int kToolbarHeight = 36;
            MoveWindow(g_state.list_view, 0, kToolbarHeight, rc.right,
                       rc.bottom - sb_height - kToolbarHeight, TRUE);
            return 0;
        }
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case ID_MENU_OPEN: DoOpen(); break;
                case ID_MENU_EXPORT: DoExport(); break;
                case ID_MENU_EXPORT_ALL: DoExportAll(); break;
                case ID_MENU_IMPORT_PCM: DoImport(false); break;
                case ID_MENU_IMPORT_XMA: DoImport(true); break;
                case ID_MENU_SETTINGS: DoSettings(); break;
                case ID_MENU_PLAY:
                case ID_BTN_PLAY: DoPreview(); break;
                case ID_MENU_STOP:
                case ID_BTN_STOP: DoStopPreview(); break;
                case ID_MENU_ABOUT:
                    MessageBoxA(hwnd,
                        "EA .snu / .mus (EAAudioCore) Import/Export Tool\n\n"
                        "Decodes EA-XMA (XMA2-based) audio via ffmpeg.exe.\n"
                        "Real XMA2 re-encoding requires an external encoder you supply;\n"
                        "PCM16BE import always works with no external dependency.\n\n"
                        "See README.md for format documentation and validation notes.",
                        "About", MB_OK);
                    break;
                case ID_MENU_EXIT: DestroyWindow(hwnd); break;
            }
            return 0;
        case WM_DESTROY:
            PlaySoundA(nullptr, nullptr, SND_PURGE);
            SaveSettings();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI WinMain(HINSTANCE hinst, HINSTANCE, LPSTR, int show_cmd) {
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&icc);

    WNDCLASSA wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hinst;
    wc.lpszClassName = "EaacToolMainWindow";
    wc.hCursor = LoadCursorA(nullptr, IDC_ARROW);
    wc.hbrBackground = HBRUSH(COLOR_WINDOW + 1);
    RegisterClassA(&wc);

    HWND hwnd = CreateWindowExA(
        0, wc.lpszClassName, "EA .snu/.mus Import Export Tool",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 900, 500,
        nullptr, nullptr, hinst, nullptr);

    ShowWindow(hwnd, show_cmd);
    UpdateWindow(hwnd);

    ACCEL accels[] = {
        {FVIRTKEY, VK_SPACE, ID_MENU_PLAY},
        {FVIRTKEY, VK_ESCAPE, ID_MENU_STOP},
    };
    HACCEL haccel = CreateAcceleratorTableA(accels, 2);

    MSG msg;
    while (GetMessageA(&msg, nullptr, 0, 0)) {
        if (!TranslateAcceleratorA(hwnd, haccel, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
    DestroyAcceleratorTable(haccel);
    return int(msg.wParam);
}
