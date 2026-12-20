#include "catalog.h"
#include "game_data.h"
#include "log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static uint32_t fnv(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}
bool rc_load(RcCatalog *cat)
{
    memset(cat, 0, sizeof(*cat));
    FILE *f = fopen(DATA_DIR "/catalog.vcat", "rb");
    if (!f) { log_error("Missing " DATA_DIR "/catalog.vcat"); return false; }
    if (fseek(f, 0, SEEK_END)) { fclose(f); return false; }
    long sz = ftell(f); rewind(f);
    if (sz < 40 || sz > 8 * 1024 * 1024) { fclose(f); return false; }
    uint8_t *data = malloc((size_t)sz);
    if (!data || fread(data, 1, (size_t)sz, f) != (size_t)sz) { free(data); fclose(f); return false; }
    fclose(f);
    if (memcmp(data, "GE2RBC03", 8) || u32(data + 8) != 3) { free(data); return false; }
    uint32_t count = u32(data + 12), locales = u32(data + 16), rec_size = u32(data + 20);
    uint32_t payload = u32(data + 24);
    if (locales != RB_LOCALES || rec_size != 220 || count > 2048 || 32ull + payload != (size_t)sz ||
        fnv(data + 32, payload) != u32(data + 28)) { free(data); return false; }
    RcMission *items = calloc(count, sizeof(*items));
    if (!items) { free(data); return false; }
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *r = data + 32 + (size_t)i * rec_size;
        RcMission *m = items + i;
        m->id = u16(r); m->time = u16(r + 2); m->order = u16(r + 4); m->module_prefix = u16(r + 6);
        m->type = r[8]; m->variant = r[9]; m->rank = r[10]; m->field = r[11];
        m->picture = (int16_t)u16(r + 12);
        m->icon_count = r[14];
        m->category = r[15];
        if (m->icon_count > RB_MAX_ICONS) { free(items); free(data); return false; }
        for (unsigned k = 0; k < RB_MAX_ICONS; ++k) m->icons[k] = u16(r + 16 + k * 2);
        for (unsigned k = 0; k < 7; ++k) m->chain[k] = u16(r + 144 + k * 2);
        m->chain_count = r[158];
        m->survival_flag = r[159];
        if (m->chain_count > 7) { free(items); free(data); return false; }
        const uint8_t *offs = r + 160;
        for (int l = 0; l < RB_LOCALES; ++l) {
            for (int k = 0; k < RB_STR_FIELDS; ++k) {
                uint32_t off = u32(offs + (l * RB_STR_FIELDS + k) * 4);
                if (off >= (size_t)sz) { free(items); free(data); return false; }
                const char *s = (const char *)data + off;
                size_t maxlen = (size_t)sz - off;
                if (!memchr(s, 0, maxlen)) { free(items); free(data); return false; }
                m->str[l][k] = s;
            }
        }
    }
    cat->data = data; cat->size = (size_t)sz; cat->items = items; cat->count = count;
    log_write("Catalog loaded: %u missions x 3 locales", count);
    return true;
}
void rc_close(RcCatalog *cat)
{
    free(cat->items); free(cat->data); memset(cat, 0, sizeof(*cat));
}
const RcMission *rc_find(const RcCatalog *cat, uint16_t id)
{
    for (unsigned i = 0; i < cat->count; ++i) if (cat->items[i].id == id) return cat->items + i;
    return NULL;
}
