#include "audio.h"
#include "game_data.h"
#include "log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <malloc.h>
#ifdef __vita__
#include <psp2/atrac.h>
#include <psp2/audioout.h>
#include <psp2/sysmodule.h>
#include <psp2/io/fcntl.h>

static struct {
    bool active, modules, group;
    void *at9, *pcm, *group_memory;
    int handle, port;
    unsigned channels, rate, chunk, consumed, total;
} play = { .handle = -1, .port = -1 };

static void put_message(char *msg, unsigned cap, const char *s) { if (msg && cap) snprintf(msg, cap, "%s", s); }
static unsigned le16(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void parse_wave(const uint8_t *raw, unsigned size, unsigned *channels, unsigned *rate, unsigned *samples)
{
    *channels = 2; *rate = 48000; *samples = 0;
    if (size < 12 || memcmp(raw, "RIFF", 4) || memcmp(raw + 8, "WAVE", 4)) return;
    unsigned at = 12;
    while (at + 8 <= size) {
        uint32_t len = le32(raw + at + 4);
        if (len > size - at - 8) break;
        if (!memcmp(raw + at, "fmt ", 4) && len >= 16) {
            unsigned c = le16(raw + at + 10), r = le32(raw + at + 12);
            if (c == 1 || c == 2) *channels = c;
            if (r >= 8000 && r <= 96000) *rate = r;
        } else if (!memcmp(raw + at, "fact", 4) && len >= 4) *samples = le32(raw + at + 8);
        else if (!memcmp(raw + at, "data", 4)) break;
        at += 8 + len + (len & 1);
    }
}
/* Find a complete RIFF/WAVE payload inside a nus3bank container. */
static size_t find_riff(const uint8_t *data, size_t size, size_t *riff_total)
{
    for (size_t i = 0; i + 12 <= size; ++i) {
        if (memcmp(data + i, "RIFF", 4) || memcmp(data + i + 8, "WAVE", 4)) continue;
        uint32_t body = le32(data + i + 4);
        size_t total = (size_t)body + 8;
        if (total < 64 || total > size - i) continue;
        /* Check ATRAC9 WAVE fmt tag 0xfffe (or 0x0270 on some tools). */
        size_t at = i + 12;
        bool fmt_ok = false;
        while (at + 8 <= i + total) {
            uint32_t len = le32(data + at + 4);
            if (len > i + total - at - 8) break;
            if (!memcmp(data + at, "fmt ", 4) && len >= 2) {
                unsigned tag = le16(data + at + 8);
                if (tag == 0xfffe || tag == 0x0270 || tag == 0x0271) fmt_ok = true;
                break;
            }
            at += 8 + len + (len & 1);
        }
        if (fmt_ok) { *riff_total = total; return i; }
    }
    return size;
}
bool audio_begin(const RbBgm *bgm, char *message, unsigned capacity)
{
    audio_end();
    if (!bgm) { put_message(message, capacity, "No track selected."); return false; }
    if (!play.modules) {
        int a = sceSysmoduleLoadModule(SCE_SYSMODULE_ATRAC);
        int b = sceSysmoduleLoadModule(SCE_SYSMODULE_AUDIOCODEC);
        log_write("Audio modules: atrac=0x%08x audiocodec=0x%08x", (unsigned)a, (unsigned)b);
        play.modules = true;
    }
    if (!play.group) {
        SceAtracDecoderGroup group = { sizeof(group), SCE_ATRAC_WORD_LENGTH_16BITS, SCE_ATRAC_AT9_MAX_CH_IN_DECODER };
        int need = sceAtracQueryDecoderGroupMemSize(SCE_ATRAC_TYPE_AT9, &group);
        if (need > 0) play.group_memory = memalign(0x100, (size_t)need);
        int rc = sceAtracCreateDecoderGroup(SCE_ATRAC_TYPE_AT9, &group, play.group_memory, 1);
        log_write("Atrac group: mem=%d rc=0x%08x", need, (unsigned)rc);
        if (rc < 0 && (unsigned)rc != (unsigned)SCE_ATRAC_ERROR_ALREADY_CREATED) {
            put_message(message, capacity, "ATRAC9 decoder group could not be created."); return false;
        }
        play.group = true;
    }
    FILE *file = NULL;
    char path[512] = "";
    if (!game_data_open_read(bgm->path, &file, path, sizeof(path))) {
        log_error("Audio open failed: %s", bgm->path);
        put_message(message, capacity, "Cannot open external audio file."); return false;
    }
    if (fseek(file, 0, SEEK_END)) { fclose(file); put_message(message, capacity, "Audio seek failed."); return false; }
    long fsz = ftell(file); rewind(file);
    if (fsz <= 0 || fsz > 16 * 1024 * 1024) { fclose(file); put_message(message, capacity, "Track is too large."); return false; }
    uint8_t *raw = malloc((size_t)fsz);
    if (!raw || fread(raw, 1, (size_t)fsz, file) != (size_t)fsz) { free(raw); fclose(file); put_message(message, capacity, "Short read from audio file."); return false; }
    fclose(file);
    size_t riff_total = 0, riff_at = find_riff(raw, (size_t)fsz, &riff_total);
    if (riff_at >= (size_t)fsz || !riff_total) {
        free(raw); put_message(message, capacity, "No embedded AT9 RIFF payload found."); return false;
    }
    unsigned alloc = ((unsigned)riff_total + 0x1FFu) & ~0xFFu;
    play.at9 = memalign(0x100, alloc);
    play.pcm = memalign(0x100, 2048 * 2 * 2);
    if (!play.at9 || !play.pcm) { free(raw); audio_end(); put_message(message, capacity, "Not enough memory for audio."); return false; }
    memset(play.at9, 0, alloc);
    memcpy(play.at9, raw + riff_at, riff_total);
    free(raw);
    play.chunk = 1024;
    play.handle = sceAtracSetDataAndAcquireHandle(play.at9, (unsigned)riff_total, alloc);
    if (play.handle < 0) {
        log_error("sceAtracSetDataAndAcquireHandle failed: 0x%08x", (unsigned)play.handle);
        play.handle = -1; audio_end(); put_message(message, capacity, "ATRAC9 could not open this track."); return false;
    }
    SceAtracContentInfo info;
    memset(&info, 0, sizeof(info)); info.size = sizeof(info);
    int rc = sceAtracGetContentInfo(play.handle, &info);
    if (rc < 0) log_warn("sceAtracGetContentInfo failed: 0x%08x", (unsigned)rc);
    parse_wave(play.at9, (unsigned)riff_total, &play.channels, &play.rate, &play.total);
    if (info.channel == 1 || info.channel == 2) play.channels = info.channel;
    if (info.samplingRate >= 8000 && info.samplingRate <= 96000) play.rate = info.samplingRate;
    if (info.endSample > 0) play.total = (unsigned)info.endSample;
    if (bgm->loop_end > bgm->loop_start && bgm->loop_end) {
        rc = sceAtracSetLoopNum(play.handle, SCE_ATRAC_INFINITE_LOOP_NUM);
        if (rc < 0) log_warn("sceAtracSetLoopNum failed: 0x%08x", (unsigned)rc);
    }
    rc = sceAtracSetOutputSamples(play.handle, play.chunk);
    if (rc < 0) log_warn("sceAtracSetOutputSamples failed: 0x%08x", (unsigned)rc);
    play.port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, play.chunk, play.rate,
                                    play.channels == 1 ? SCE_AUDIO_OUT_MODE_MONO : SCE_AUDIO_OUT_MODE_STEREO);
    if (play.port < 0) {
        log_error("sceAudioOutOpenPort failed: 0x%08x", (unsigned)play.port);
        play.port = -1; audio_end(); put_message(message, capacity, "Audio output could not be opened."); return false;
    }
    play.active = true; play.consumed = 0;
    log_write("Audio preview: id=%s path=%s riff=%u bytes channels=%u rate=%u samples=%u loop=%s",
              bgm->label, bgm->path, (unsigned)riff_total, play.channels, play.rate, play.total,
              (bgm->loop_end > bgm->loop_start && bgm->loop_end) ? "yes" : "no");
    return true;
}
int audio_active(void) { return play.active ? 1 : 0; }
int audio_pump(unsigned *position_frames, unsigned *total_frames)
{
    if (!play.active) return 1;
    SceUInt32 out = 0, status = 0;
    int rc = sceAtracDecode(play.handle, play.pcm, &out, &status);
    if (rc < 0) {
        if ((unsigned)rc == (unsigned)SCE_ATRAC_ERROR_ALL_DATA_WAS_DECODED) {
            if (position_frames) *position_frames = play.consumed;
            if (total_frames) *total_frames = play.total;
            return 1;
        }
        log_error("sceAtracDecode failed: 0x%08x", (unsigned)rc);
        return -1;
    }
    if (out > 2048) out = 2048;
    unsigned bytes_per_frame = play.channels * 2, at = 0;
    while (at < out) {
        unsigned part = out - at; if (part > play.chunk) part = play.chunk;
        uint8_t *src = (uint8_t *)play.pcm + at * bytes_per_frame;
        if (part < play.chunk) memset(src + part * bytes_per_frame, 0, (play.chunk - part) * bytes_per_frame);
        int wrote = sceAudioOutOutput(play.port, src);
        if (wrote < 0) { log_error("sceAudioOutOutput failed: 0x%08x", (unsigned)wrote); return -1; }
        at += part;
    }
    play.consumed += out;
    if (position_frames) *position_frames = play.consumed;
    if (total_frames) *total_frames = play.total;
    if ((status & SCE_ATRAC_DECODER_STATUS_ALL_DATA_WAS_DECODED)) return 1;
    return 0;
}
void audio_end(void)
{
    if (play.port >= 0) { sceAudioOutOutput(play.port, NULL); sceAudioOutReleasePort(play.port); play.port = -1; }
    if (play.handle >= 0) { sceAtracReleaseHandle(play.handle); play.handle = -1; }
    free(play.at9); free(play.pcm); play.at9 = play.pcm = NULL;
    play.active = false; play.consumed = play.total = 0;
}
#else
bool audio_begin(const RbBgm *bgm, char *message, unsigned capacity)
{
    (void)bgm; if (message && capacity) snprintf(message, capacity, "AT9 preview requires PS Vita hardware.");
    return false;
}
int audio_pump(unsigned *p, unsigned *t) { if (p) *p = 0; if (t) *t = 0; return 1; }
void audio_end(void) {}
int audio_active(void) { return 0; }
#endif
