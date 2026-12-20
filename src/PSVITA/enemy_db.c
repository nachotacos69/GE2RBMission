#include "enemy_db.h"
#include "game_data.h"
#include "log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define ENEMY_RECORD 180
static RbEnemyRecord *records;
static unsigned record_count;
static bool loaded, valid;
static EnemyDbProgressFn progress_fn;
static void *progress_user;
void enemy_db_set_progress(EnemyDbProgressFn fn, void *user) { progress_fn = fn; progress_user = user; }
static void report(const char *phase, unsigned cur, unsigned total)
{
    if (progress_fn) progress_fn(progress_user, phase, cur, total);
}
static uint32_t u32(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24; }
static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static int enemy_record_cmp(const void *a, const void *b)
{
    const RbEnemyRecord *x = a, *y = b;
    int c = strcasecmp(x->model, y->model);
    if (c) return c;
    c = strcasecmp(x->display, y->display);
    if (c) return c;
    if (x->donor != y->donor) return x->donor < y->donor ? -1 : 1;
    if (x->class_id != y->class_id) return x->class_id < y->class_id ? -1 : 1;
    return 0;
}
static uint32_t fnv(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}
bool enemy_db_load(void)
{
    if (loaded) return valid;
    loaded = true;
    report("Loading enemy database...", 0, 2);
    FILE *f = fopen(DATA_DIR "/enemies.vdb", "rb");
    if (!f) { log_error("Missing " DATA_DIR "/enemies.vdb"); return false; }
    if (fseek(f, 0, SEEK_END)) { fclose(f); return false; }
    long sz = ftell(f); rewind(f);
    if (sz < 24 || sz > 4 * 1024 * 1024) { fclose(f); return false; }
    uint8_t *raw = malloc((size_t)sz);
    if (!raw || fread(raw, 1, (size_t)sz, f) != (size_t)sz) { free(raw); fclose(f); return false; }
    fclose(f);
    if (memcmp(raw, "GE2RBE01", 8) || u32(raw + 8) != 1) { free(raw); return false; }
    uint32_t count = u32(raw + 12), rec = u32(raw + 16);
    if (rec != ENEMY_RECORD || count > 20000 || 24ull + (size_t)count * rec != (size_t)sz ||
        fnv(raw + 24, (size_t)sz - 24) != u32(raw + 20)) { free(raw); return false; }
    records = calloc(count, sizeof(*records));
    if (!records) { free(raw); return false; }
    for (uint32_t i = 0; i < count; ++i) {
        if ((i & 255) == 0)
            report("Loading enemy database...", (unsigned)(1u + (uint64_t)i * 10u / (count ? count : 1)), 12);
        const uint8_t *r = raw + 24 + (size_t)i * rec;
        RbEnemyRecord *e = records + i;
        e->donor = u16(r); e->class_id = u16(r + 2);
        e->field = r[4]; e->family = r[5]; e->genus = r[6]; e->limit = r[7];
        for (int k = 0; k < 4; ++k) e->hp[k] = u32(r + 10 + k * 4);
        memcpy(e->behavior, r + 26, 40); e->behavior[39] = 0;
        memcpy(e->display, r + 66, 64); e->display[63] = 0;
        memcpy(e->model, r + 130, 48); e->model[47] = 0;
        if (!memchr(r + 26, 0, 40) || !memchr(r + 66, 0, 64) || !memchr(r + 130, 0, 48)) {
            free(raw); free(records); records = NULL; return false;
        }
    }
    free(raw);
    qsort(records, count, sizeof(*records), enemy_record_cmp);
    record_count = count; valid = true;
    report("Loading enemy database...", 12, 12);
    log_write("Enemy database loaded: %u classes", record_count);
    return true;
}
unsigned enemy_db_count(void) { return record_count; }
const RbEnemyRecord *enemy_db_at(unsigned index) { return index < record_count ? records + index : NULL; }
