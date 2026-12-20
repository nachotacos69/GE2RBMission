#include "bgm.h"
#include "game_data.h"
#include "log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BGM_RECORD 232
#define SET_RECORD 116
static RbBgm *entries;
static RbBgmSet *sets;
static unsigned entry_count, set_count;
static bool loaded, valid;

static uint32_t u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint32_t fnv(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}
bool bgm_load(void)
{
    if (loaded) return valid;
    loaded = true;
    FILE *f = fopen(DATA_DIR "/resources.vdb", "rb");
    if (!f) { log_error("Missing " DATA_DIR "/resources.vdb"); return false; }
    if (fseek(f, 0, SEEK_END)) { fclose(f); return false; }
    long sz = ftell(f); rewind(f);
    if (sz < 32 || sz > 1024 * 1024) { fclose(f); return false; }
    uint8_t *raw = malloc((size_t)sz);
    if (!raw || fread(raw, 1, (size_t)sz, f) != (size_t)sz) { free(raw); fclose(f); return false; }
    fclose(f);
    if (memcmp(raw, "GE2RBA02", 8) || u32(raw + 8) != 2) { free(raw); return false; }
    uint32_t bc = u32(raw + 12), sc = u32(raw + 16), fc = u32(raw + 20), mc = u32(raw + 24);
    if (fc || mc || !bc || bc > 2048 || sc > 1024) { free(raw); return false; }
    size_t expected = 32ull + (size_t)bc * BGM_RECORD + (size_t)sc * SET_RECORD;
    if ((size_t)sz != expected || fnv(raw + 32, expected - 32) != u32(raw + 28)) { free(raw); return false; }
    entries = calloc(bc, sizeof(*entries));
    sets = calloc(sc ? sc : 1, sizeof(*sets));
    if (!entries || !sets) { free(raw); free(entries); free(sets); entries = NULL; sets = NULL; return false; }
    const uint8_t *p = raw + 32;
    for (uint32_t i = 0; i < bc; ++i, p += BGM_RECORD) {
        memcpy(entries[i].name, p, 64); entries[i].name[63] = 0;
        memcpy(entries[i].label, p + 64, 64); entries[i].label[63] = 0;
        memcpy(entries[i].path, p + 128, 96); entries[i].path[95] = 0;
        entries[i].loop_start = u32(p + 224);
        entries[i].loop_end = u32(p + 228);
        if (!entries[i].name[0] || !entries[i].path[0] || !memchr(p, 0, 64) || !memchr(p + 64, 0, 64) || !memchr(p + 128, 0, 96)) {
            free(raw); free(entries); free(sets); entries = NULL; sets = NULL; return false;
        }
    }
    for (uint32_t i = 0; i < sc; ++i, p += SET_RECORD) {
        sets[i].id = u32(p);
        sets[i].progress = (int16_t)(p[4] | (uint16_t)p[5] << 8);
        for (int k = 0; k < 5; ++k) sets[i].tracks[k] = (int16_t)(p[8 + k * 2] | (uint16_t)p[9 + k * 2] << 8);
        memcpy(sets[i].name, p + 20, 96); sets[i].name[95] = 0;
    }
    entry_count = bc; set_count = sc; valid = true;
    free(raw);
    log_write("BGM catalog: %u tracks, %u song sets", entry_count, set_count);
    return true;
}
unsigned bgm_count(void) { return entry_count; }
const RbBgm *bgm_at(unsigned id) { return id < entry_count ? entries + id : NULL; }
unsigned bgm_set_count(void) { return set_count; }
const RbBgmSet *bgm_set_at(unsigned index) { return index < set_count ? sets + index : NULL; }
