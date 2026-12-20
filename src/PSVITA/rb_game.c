#define _FILE_OFFSET_BITS 64
#include "rb_game.h"
#include "game_data.h"
#include "log.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PATCH_NEXT
#define PATCH_NEXT PATCH_OUTPUT_DIR "/patch.rdp.next"
#define SYSTEM_NEXT PATCH_OUTPUT_DIR "/system_update.res.next"
#define PATCH_PREV PATCH_OUTPUT_DIR "/patch.rdp.prev"
#define SYSTEM_PREV PATCH_OUTPUT_DIR "/system_update.res.prev"
#endif

typedef struct { uint8_t *data; size_t size, cap; } Buf;
static bool buf_reserve(Buf *b, size_t extra)
{
    if (b->size + extra <= b->cap) return true;
    size_t cap = b->cap ? b->cap * 2 : 65536;
    while (cap < b->size + extra) cap *= 2;
    uint8_t *p = realloc(b->data, cap);
    if (!p) return false;
    b->data = p; b->cap = cap;
    return true;
}
static bool buf_append(Buf *b, const void *p, size_t n)
{
    if (!buf_reserve(b, n)) return false;
    memcpy(b->data + b->size, p, n); b->size += n; return true;
}
static bool buf_pad(Buf *b, size_t align)
{
    while (b->size % align) { uint8_t z = 0; if (!buf_append(b, &z, 1)) return false; }
    return true;
}

static bool read_whole_file(FILE *f, uint8_t **out, size_t *out_size)
{
    if (fseeko(f, 0, SEEK_END)) return false;
    off_t end = ftello(f);
    if (end < 0 || end > 64 * 1024 * 1024) return false;
    if (fseeko(f, 0, SEEK_SET)) return false;
    uint8_t *data = malloc((size_t)end ? (size_t)end : 1);
    if (!data) return false;
    if (fread(data, 1, (size_t)end, f) != (size_t)end) { free(data); return false; }
    *out = data; *out_size = (size_t)end;
    return true;
}
static uint8_t *read_entry_bytes(RbGame *g, const RbEntry *e, size_t *out_size)
{
    uint32_t tag = e->location >> 28;
    FILE *f = NULL;
    if (tag == 4) f = g->package;
    else if (tag == 6) f = g->patch;
    else return NULL;
    uint64_t offset = (uint64_t)(e->location & 0x0FFFFFFFu) * 2048u;
    size_t size = e->units ? e->units : e->expanded;
    if (!size || size > 32 * 1024 * 1024) return NULL;
    uint8_t *data = malloc(size);
    if (!data) return NULL;
    if (fseeko(f, (off_t)offset, SEEK_SET) || fread(data, 1, size, f) != size) { free(data); return NULL; }
    if (rb_blz4_is(data, size)) {
        uint8_t *dec = rb_blz4_decode(data, size, e->expanded);
        free(data);
        if (!dec) return NULL;
        if (out_size) *out_size = e->expanded;
        return dec;
    }
    if (out_size) *out_size = size;
    return data;
}
static bool load_child_entry(RbGame *g, const RbRes *parent, const char *label, int group,
                             uint8_t **out_buf, size_t *out_size)
{
    RbEntry e;
    if (!rb_res_find(parent, 0, group, label, &e)) return false;
    uint8_t *buf = read_entry_bytes(g, &e, out_size);
    if (!buf) return false;
    *out_buf = buf;
    return true;
}
bool rb_game_open(RbGame *g, char *error, size_t error_cap)
{
    memset(g, 0, sizeof(*g));
    if (!game_data_mount(error, (unsigned)error_cap)) return false;
    if (!game_data_open_read("package.rdp", &g->package, NULL, 0) ||
        !game_data_open_read("patch.rdp", &g->patch, NULL, 0)) {
        snprintf(error, error_cap, "Cannot open package.rdp/patch.rdp from installed PCSE00789");
        rb_game_close(g); return false;
    }
    FILE *f = NULL;
    if (!game_data_open_read("system_update.res", &f, NULL, 0) || !read_whole_file(f, &g->sys_buf, &g->sys_size)) {
        if (f) fclose(f);
        snprintf(error, error_cap, "Cannot read system_update.res");
        rb_game_close(g); return false;
    }
    fclose(f);
    if (!rb_res_parse(g->sys_buf, g->sys_size, &g->sys_res)) {
        snprintf(error, error_cap, "Invalid system_update.res Pres header");
        rb_game_close(g); return false;
    }
    if (!load_child_entry(g, &g->sys_res, "god_menu.res", 0, &g->menu_buf, &g->menu_size) ||
        !rb_res_parse(g->menu_buf, g->menu_size, &g->menu_res) ||
        !load_child_entry(g, &g->menu_res, "god_game.res", 0, &g->game_buf, &g->game_size) ||
        !rb_res_parse(g->game_buf, g->game_size, &g->game_res) ||
        !load_child_entry(g, &g->game_res, "god_g999_Base.res", 0, &g->base_buf, &g->base_size) ||
        !rb_res_parse(g->base_buf, g->base_size, &g->base_res) ||
        !load_child_entry(g, &g->base_res, "default_db.res", 4, &g->db_buf, &g->db_size) ||
        !rb_res_parse(g->db_buf, g->db_size, &g->db_res)) {
        snprintf(error, error_cap, "Cannot follow active PCSE00789 resource chain");
        rb_game_close(g); return false;
    }
    g->opened = true;
    log_write("Game chain opened: menu=%zu game=%zu base=%zu db=%zu bytes",
              g->menu_size, g->game_size, g->base_size, g->db_size);
    return true;
}
void rb_game_close(RbGame *g)
{
    if (!g) return;
    free(g->sys_buf); free(g->menu_buf); free(g->game_buf); free(g->base_buf); free(g->db_buf);
    if (g->package) fclose(g->package);
    if (g->patch) fclose(g->patch);
    memset(g, 0, sizeof(*g));
}
bool rb_game_kst(RbGame *g, uint8_t *kst_data[RB_LOCALES], size_t kst_sizes[RB_LOCALES],
                 RbKst docs[RB_LOCALES], char *error, size_t error_cap)
{
    memset(kst_data, 0, sizeof(uint8_t *) * RB_LOCALES);
    memset(kst_sizes, 0, sizeof(size_t) * RB_LOCALES);
    for (int l = 0; l < RB_LOCALES; ++l) {
        RbEntry e;
        if (!rb_res_find(&g->db_res, (uint32_t)l, 2, "mission.kst", &e)) {
            snprintf(error, error_cap, "mission.kst missing in locale %d", l);
            goto fail;
        }
        size_t sz = 0;
        uint8_t *data = rb_res_read_inline(&g->db_res, &e, &sz);
        if (!data || !rb_kst_parse(data, sz, &docs[l])) {
            free(data);
            snprintf(error, error_cap, "Cannot decode mission.kst locale %d", l);
            goto fail;
        }
        kst_data[l] = data; kst_sizes[l] = sz;
    }
    return true;
fail:
    for (int l = 0; l < RB_LOCALES; ++l) free(kst_data[l]);
    memset(kst_data, 0, sizeof(uint8_t *) * RB_LOCALES);
    return false;
}

bool rb_game_enemies_load(RbGame *g, uint16_t mission_id, RbEnemies *out,
                          char *error, size_t error_cap)
{
    memset(out, 0, sizeof(*out));
    char prefix[32];
    snprintf(prefix, sizeof(prefix), "%u_", (unsigned)(mission_id % 10000));
    RbEntry me;
    if (!rb_res_find_prefix(&g->game_res, 0, 0, prefix, &me)) {
        snprintf(error, error_cap, "No mission module archive for %u", mission_id);
        return false;
    }
    out->module_buf = read_entry_bytes(g, &me, &out->module_size);
    if (!out->module_buf || !rb_res_parse(out->module_buf, out->module_size, &out->res)) {
        snprintf(error, error_cap, "Cannot load module archive for %u", mission_id);
        rb_game_enemies_free(out); return false;
    }
    int display_col[RB_LOCALES] = {-1, -1, -1};
    int internal_col = -1;
    for (int l = 0; l < RB_LOCALES; ++l) {
        RbEntry ee;
        if (!rb_res_find_endswith(&out->res, (uint32_t)l, 2, "en_base.tr2", &ee)) {
            /* Some modules use the short label en_base.tr2. */
            if (!rb_res_find(&out->res, (uint32_t)l, 2, "en_base.tr2", &ee)) {
                snprintf(error, error_cap, "en_base.tr2 missing in locale %d", l);
                rb_game_enemies_free(out); return false;
            }
        }
        out->tr2_data[l] = rb_res_read_inline(&out->res, &ee, &out->tr2_size[l]);
        if (!out->tr2_data[l] || !rb_tr2_parse(out->tr2_data[l], out->tr2_size[l], &out->tr2[l])) {
            snprintf(error, error_cap, "Cannot parse en_base.tr2 locale %d", l);
            rb_game_enemies_free(out); return false;
        }
        display_col[l] = rb_tr2_column(&out->tr2[l], "en_base_display_name");
        if (display_col[l] < 0) {
            snprintf(error, error_cap, "en_base_display_name missing locale %d", l);
            rb_game_enemies_free(out); return false;
        }
        if (l == 0) {
            internal_col = rb_tr2_column(&out->tr2[0], "en_base_name");
            if (internal_col < 0) internal_col = rb_tr2_column(&out->tr2[0], "en_base_res_name");
        }
    }
    unsigned rows = out->tr2[0].count;
    if (rows > RB_MAX_ENEMIES) {
        snprintf(error, error_cap, "en_base has %u rows (max %d)", rows, RB_MAX_ENEMIES);
        rb_game_enemies_free(out); return false;
    }
    out->rows = rows;
    if (rows) {
        uint32_t ids_pos = 64 + out->tr2[0].fields * 20 + 4;
        if (ids_pos + rows * 4 > out->tr2[0].size) {
            snprintf(error, error_cap, "en_base ID table truncated");
            rb_game_enemies_free(out); return false;
        }
        for (unsigned r = 0; r < rows; ++r) {
            out->ids[r] = (uint32_t)out->tr2[0].data[ids_pos + r * 4] |
                          (uint32_t)out->tr2[0].data[ids_pos + r * 4 + 1] << 8 |
                          (uint32_t)out->tr2[0].data[ids_pos + r * 4 + 2] << 16 |
                          (uint32_t)out->tr2[0].data[ids_pos + r * 4 + 3] << 24;
            if (internal_col >= 0) rb_tr2_text(&out->tr2[0], internal_col, r, out->internal[r], 64);
            for (int l = 0; l < RB_LOCALES; ++l)
                rb_tr2_text(&out->tr2[l], display_col[l], r, out->display[r][l], 64);
        }
    }
    return true;
}
void rb_game_enemies_free(RbEnemies *e)
{
    if (!e) return;
    free(e->module_buf);
    for (int l = 0; l < RB_LOCALES; ++l) free(e->tr2_data[l]);
    memset(e, 0, sizeof(*e));
}


void rb_game_encounter_free(RbEncounter *enc)
{
    if (!enc) return;
    free(enc->module_buf);
    for (int k = 0; k < RB_TABLE_COUNT; ++k) free(enc->tab[k].data);
    memset(enc, 0, sizeof(*enc));
}
bool rb_game_encounter_load(RbGame *g, uint16_t mission_id, RbEncounter *out,
                            char *error, size_t error_cap)
{
    memset(out, 0, sizeof(*out));
    out->mission_id = mission_id;
    char prefix[32];
    snprintf(prefix, sizeof(prefix), "%u_", (unsigned)(mission_id % 10000));
    RbEntry me;
    if (!rb_res_find_prefix(&g->game_res, 0, 0, prefix, &me)) {
        snprintf(error, error_cap, "No module archive for mission %u", mission_id);
        return false;
    }
    out->module_buf = read_entry_bytes(g, &me, &out->module_size);
    if (!out->module_buf || !rb_res_parse(out->module_buf, out->module_size, &out->res)) {
        snprintf(error, error_cap, "Cannot parse mission module for %u", mission_id);
        rb_game_encounter_free(out); return false;
    }
    for (int k = 0; k < RB_TABLE_COUNT; ++k) {
        char suffix[64];
        snprintf(suffix, sizeof(suffix), "%s.tr2", rb_table_names[k]);
        RbEntry e;
        if (!rb_res_find_endswith(&out->res, 0, 2, suffix, &e)) continue;
        out->tab[k].data = rb_res_read_inline(&out->res, &e, &out->tab[k].size);
        if (!out->tab[k].data || !rb_tr2_parse(out->tab[k].data, out->tab[k].size, &out->tab[k].tr2)) {
            free(out->tab[k].data); out->tab[k].data = NULL; continue;
        }
        out->tab[k].present = true;
        rb_res_label(&out->res, &e, out->labels[k], sizeof(out->labels[k]));
    }
    if (out->tab[RB_TAB_EN_BASE].present) {
        RbTr2 *t = &out->tab[RB_TAB_EN_BASE].tr2;
        int disp = rb_tr2_column(t, "en_base_display_name");
        int name = rb_tr2_column(t, "en_base_name");
        out->class_count = t->count < RB_MAX_ENEMIES ? t->count : RB_MAX_ENEMIES;
        for (unsigned r = 0; r < out->class_count; ++r) {
            if (disp >= 0) rb_tr2_text(t, disp, r, out->class_display[r], 64);
            if (name >= 0) rb_tr2_text(t, name, r, out->class_internal[r], 64);
        }
    }
    RbEntry ve;
    if (rb_res_find_endswith(&out->res, 0, 2, "geometry_volume.gmvl", &ve)) {
        size_t vsz = 0;
        uint8_t *vdata = rb_res_read_inline(&out->res, &ve, &vsz);
        if (vdata) {
            char token[128]; size_t n = 0;
            for (size_t i = 0; i <= vsz; ++i) {
                unsigned char c = i < vsz ? vdata[i] : 0;
                if (c >= 32 && c < 127 && n + 1 < sizeof(token)) token[n++] = (char)c;
                else {
                    token[n] = 0; n = 0;
                    if (token[0] && strstr(token, "_Enemy_Entry_") && strncmp(token, "RUN_", 4) != 0) {
                        bool dup = false;
                        for (unsigned v = 0; v < out->volume_count; ++v) if (!strcmp(out->volumes[v], token)) dup = true;
                        if (!dup && out->volume_count < 48 && strlen(token) < 64)
                            snprintf(out->volumes[out->volume_count++], 64, "%s", token);
                    }
                }
            }
            free(vdata);
        }
    }
    return true;
}
void rb_game_encounter_apply_view(RbEncounter *enc, const RbEdit *edit)
{
    if (!enc || !edit) return;
    for (int k = 0; k < RB_TABLE_COUNT; ++k) {
        if (!enc->tab[k].present) continue;
        bool any = false;
        for (unsigned i = 0; i < edit->override_count; ++i)
            if (edit->overrides[i].table == k) any = true;
        if (!any) continue;
        char err[128] = "";
        if (rb_tr2_apply_overrides(&enc->tab[k].data, &enc->tab[k].size, k,
                                   edit->overrides, edit->override_count, err, sizeof(err))) {
            rb_tr2_parse(enc->tab[k].data, enc->tab[k].size, &enc->tab[k].tr2);
        } else log_warn("Encounter preview override: %s", err);
    }
    if (enc->tab[RB_TAB_EN_BASE].present) {
        RbTr2 *t = &enc->tab[RB_TAB_EN_BASE].tr2;
        int disp = rb_tr2_column(t, "en_base_display_name");
        int name = rb_tr2_column(t, "en_base_name");
        enc->class_count = t->count < RB_MAX_ENEMIES ? t->count : RB_MAX_ENEMIES;
        for (unsigned r = 0; r < enc->class_count; ++r) {
            if (disp >= 0) rb_tr2_text(t, disp, r, enc->class_display[r], 64);
            if (name >= 0) rb_tr2_text(t, name, r, enc->class_internal[r], 64);
        }
    }
}

static bool append_patch(FILE *out, uint64_t *pos, const uint8_t *data, size_t size, uint32_t *block)
{
    uint64_t aligned = (*pos + 2047u) & ~(uint64_t)2047u;
    if (aligned != *pos) {
        uint64_t pad = aligned - *pos;
        uint8_t zeros[2048]; memset(zeros, 0, sizeof(zeros));
        while (pad) {
            size_t n = pad > sizeof(zeros) ? sizeof(zeros) : (size_t)pad;
            if (fwrite(zeros, 1, n, out) != n) return false;
            pad -= n;
        }
    }
    *block = (uint32_t)(aligned / 2048u);
    if (fseeko(out, (off_t)aligned, SEEK_SET)) return false;
    if (fwrite(data, 1, size, out) != size) return false;
    *pos = aligned + size;
    return true;
}
static bool copy_stream(FILE *src, FILE *dst, uint64_t *bytes)
{
    uint8_t buf[65536];
    if (fseeko(src, 0, SEEK_SET)) return false;
    uint64_t total = 0;
    for (;;) {
        size_t n = fread(buf, 1, sizeof(buf), src);
        if (!n) break;
        if (fwrite(buf, 1, n, dst) != n) return false;
        total += n;
    }
    if (ferror(src)) return false;
    *bytes = total;
    return true;
}
static bool mkdir_ok(const char *path)
{
    if (mkdir(path, 0777) == 0) return true;
    return errno == EEXIST;
}
static bool publish_pair(void)
{
    const char *nexts[2] = {PATCH_NEXT, SYSTEM_NEXT};
    const char *targets[2] = {PATCH_OUTPUT_DIR "/patch.rdp", PATCH_OUTPUT_DIR "/system_update.res"};
    const char *prevs[2] = {PATCH_PREV, SYSTEM_PREV};
    for (int i = 0; i < 2; ++i) {
        struct stat st;
        if (stat(nexts[i], &st)) return false;
        (void)st;
    }
    bool had[2] = {false, false};
    for (int i = 0; i < 2; ++i) {
        if (!stat(targets[i], &(struct stat){0})) {
            remove(prevs[i]);
            if (rename(targets[i], prevs[i])) goto rollback;
            had[i] = true;
        }
        if (rename(nexts[i], targets[i])) goto rollback;
    }
    for (int i = 0; i < 2; ++i) if (had[i]) remove(prevs[i]);
    return true;
rollback:
    for (int i = 0; i < 2; ++i) {
        if (!stat(targets[i], &(struct stat){0})) remove(targets[i]);
        if (had[i]) rename(prevs[i], targets[i]);
    }
    return false;
}

bool rb_game_build(RbGame *g, const RbEdit *edits, unsigned edit_count,
                   char *message, size_t message_cap)
{
    if (!g->opened) { snprintf(message, message_cap, "Game files not opened."); return false; }
    bool kst_changed = false;
    for (unsigned i = 0; i < edit_count; ++i) {
        if (edits[i].is_clone || edits[i].kst_dirty) kst_changed = true;
    }
    if (!kst_changed && !edit_count) {
        snprintf(message, message_cap, "No saved changes to build.");
        return false;
    }
    bool ok = false;
    FILE *patch_out = NULL, *sys_out = NULL;
    uint8_t *base_copy = NULL, *menu_copy = NULL, *game_copy = NULL, *sys_copy = NULL;
    uint8_t *new_module = NULL;
    uint8_t *new_db = NULL;
    uint64_t append_pos = 0;
    bool base_changed = false, game_changed = false, menu_changed = false;
    if (!strncmp(PATCH_OUTPUT_DIR, "ux0:", 4)) mkdir_ok("ux0:rePatch");
    if (!mkdir_ok(PATCH_OUTPUT_DIR)) {
        snprintf(message, message_cap, "Cannot create " PATCH_OUTPUT_DIR);
        return false;
    }
    remove(PATCH_NEXT); remove(SYSTEM_NEXT);
    patch_out = fopen(PATCH_NEXT, "w+b");
    if (!patch_out) { snprintf(message, message_cap, "Cannot create staged patch.rdp."); goto done; }
    if (!copy_stream(g->patch, patch_out, &append_pos)) {
        snprintf(message, message_cap, "Cannot copy original patch.rdp."); goto done;
    }
    if (fseeko(patch_out, (off_t)append_pos, SEEK_SET)) { snprintf(message, message_cap, "Seek failed."); goto done; }

    /* 1. Rebuild the three mission.kst locales and the default_db.res envelope. */
    if (kst_changed) {
        uint8_t *orig_data[RB_LOCALES] = {0};
        size_t orig_sizes[RB_LOCALES] = {0};
        RbKst docs[RB_LOCALES];
        uint8_t *new_kst[RB_LOCALES] = {0};
        size_t new_sizes[RB_LOCALES] = {0};
        char err[160] = "";
        if (!rb_game_kst(g, orig_data, orig_sizes, docs, err, sizeof(err))) {
            snprintf(message, message_cap, "%s", err); goto done;
        }
        bool built = rb_kst_build(docs, edits, edit_count, new_kst, new_sizes, err, sizeof(err));
        for (int l = 0; l < RB_LOCALES; ++l) free(orig_data[l]);
        if (!built) { snprintf(message, message_cap, "KST build failed: %s", err); goto done; }
        Buf db = {0};
        if (!buf_append(&db, g->db_buf, g->db_size)) { rb_kst_free_outputs(new_kst); snprintf(message, message_cap, "Out of memory"); goto done; }
        bool db_ok = true;
        for (int l = 0; l < RB_LOCALES && db_ok; ++l) {
            size_t blob_len = 0;
            uint8_t *blob = rb_blz4_encode(new_kst[l], new_sizes[l], &blob_len);
            if (!blob) { db_ok = false; break; }
            if (!buf_pad(&db, 16)) db_ok = false;
            uint32_t new_at = (uint32_t)db.size;
            if (db_ok && !buf_append(&db, blob, blob_len)) db_ok = false;
            free(blob);
            RbEntry e;
            if (db_ok && !rb_res_find(&g->db_res, (uint32_t)l, 2, "mission.kst", &e)) db_ok = false;
            if (db_ok) rb_res_patch(db.data, &e, new_at, (uint32_t)blob_len, (uint32_t)new_sizes[l]);
        }
        rb_kst_free_outputs(new_kst);
        if (!db_ok) { free(db.data); snprintf(message, message_cap, "Cannot encode rebuilt mission.kst"); goto done; }
        new_db = db.data;
        size_t new_db_size = db.size;
        uint32_t block_db = 0;
        if (!base_copy) {
            base_copy = malloc(g->base_size); if (base_copy) memcpy(base_copy, g->base_buf, g->base_size);
        }
        if (!base_copy || !append_patch(patch_out, &append_pos, new_db, new_db_size, &block_db)) {
            snprintf(message, message_cap, "Cannot append default_db.res to patch.rdp"); goto done;
        }
        if (!rb_res_patch_all(base_copy, &g->base_res, 4, "default_db.res",
                              (6u << 28) | block_db, (uint32_t)new_db_size, (uint32_t)new_db_size)) {
            snprintf(message, message_cap, "Cannot relink default_db.res"); goto done;
        }
        base_changed = true;
        free(new_db); new_db = NULL;
    }

    /* 2. Rebuild mission module archives for enemy/encounter edits. */
    uint16_t done_prefix[RB_MAX_EDITS]; unsigned done_count = 0;
    for (unsigned ei = 0; ei < edit_count; ++ei) {
        if (!edits[ei].enemy_dirty) continue;
        if (!edits[ei].override_count && !edits[ei].enemy_count) continue;
        uint16_t prefix = (uint16_t)(edits[ei].id % 10000);
        bool already = false;
        for (unsigned k = 0; k < done_count; ++k) if (done_prefix[k] == prefix) already = true;
        if (already) continue;
        done_prefix[done_count++] = prefix;
        RbEncounter enc;
        char err[160] = "";
        if (!rb_game_encounter_load(g, edits[ei].id, &enc, err, sizeof(err))) {
            snprintf(message, message_cap, "%s", err); goto done;
        }
        Buf mod = {0};
        bool mod_changed = false;
        if (!buf_append(&mod, enc.module_buf, enc.module_size)) {
            rb_game_encounter_free(&enc); snprintf(message, message_cap, "Out of memory"); goto done;
        }
        for (int k = 0; k < RB_TABLE_COUNT; ++k) {
            if (!enc.tab[k].present) continue;
            bool has_override = false, has_display = false;
            for (unsigned j = 0; j < edit_count; ++j) {
                if (!edits[j].enemy_dirty || edits[j].id % 10000 != prefix) continue;
                for (unsigned o = 0; o < edits[j].override_count; ++o)
                    if (edits[j].overrides[o].table == k) has_override = true;
                if (k == RB_TAB_EN_BASE && edits[j].enemy_count) has_display = true;
            }
            if (!has_override && !has_display) continue;
            char suffix[64];
            snprintf(suffix, sizeof(suffix), "%s.tr2", rb_table_names[k]);
            RbEntry e0;
            if (!rb_res_find_endswith(&enc.res, 0, 2, suffix, &e0)) continue;
            bool localized = false;
            for (int l = 1; l < RB_LOCALES; ++l) {
                RbEntry el;
                if (rb_res_find_endswith(&enc.res, (uint32_t)l, 2, suffix, &el) && el.location != e0.location) localized = true;
            }
            if (localized) {
                for (int l = 0; l < RB_LOCALES; ++l) {
                    RbEntry ee;
                    if (!rb_res_find_endswith(&enc.res, (uint32_t)l, 2, suffix, &ee)) {
                        free(mod.data); rb_game_encounter_free(&enc);
                        snprintf(message, message_cap, "Localized %s missing in locale %d", rb_table_names[k], l); goto done;
                    }
                    size_t tsz = 0;
                    uint8_t *td = rb_res_read_inline(&enc.res, &ee, &tsz);
                    if (!td) { free(mod.data); rb_game_encounter_free(&enc); snprintf(message, message_cap, "Cannot read %s", rb_table_names[k]); goto done; }
                    if (has_override) {
                        for (unsigned j = 0; j < edit_count; ++j) {
                            if (!edits[j].enemy_dirty || edits[j].id % 10000 != prefix || !edits[j].override_count) continue;
                            if (!rb_tr2_apply_overrides(&td, &tsz, k, edits[j].overrides, edits[j].override_count, err, sizeof(err))) {
                                free(td); free(mod.data); rb_game_encounter_free(&enc);
                                snprintf(message, message_cap, "%s", err); goto done;
                            }
                        }
                    }
                    if (k == RB_TAB_EN_BASE && has_display) {
                        RbTr2 t;
                        if (!rb_tr2_parse(td, tsz, &t)) { free(td); free(mod.data); rb_game_encounter_free(&enc); snprintf(message, message_cap, "en_base parse failed"); goto done; }
                        int disp_col = rb_tr2_column(&t, "en_base_display_name");
                        if (disp_col < 0 || t.count > RB_MAX_ENEMIES) { free(td); free(mod.data); rb_game_encounter_free(&enc); snprintf(message, message_cap, "en_base display column invalid"); goto done; }
                        char names[RB_MAX_ENEMIES][64]; const char *rep[RB_MAX_ENEMIES];
                        char orig_names[RB_MAX_ENEMIES][64];
                        for (uint32_t r = 0; r < t.count; ++r) {
                            rb_tr2_text(&t, disp_col, r, orig_names[r], 64);
                            snprintf(names[r], sizeof(names[r]), "%s", orig_names[r]);
                            for (unsigned j = 0; j < edit_count; ++j) {
                                if (!edits[j].enemy_dirty || !edits[j].enemy_count || edits[j].id % 10000 != prefix) continue;
                                if (r < edits[j].enemy_count) snprintf(names[r], sizeof(names[r]), "%s", edits[j].enemy[r][l]);
                            }
                            rep[r] = names[r];
                        }
                        uint8_t *next = NULL; size_t next_len = 0;
                        if (!rb_tr2_rebuild(&t, disp_col, t.count, rep, &next, &next_len)) {
                            free(td); free(mod.data); rb_game_encounter_free(&enc);
                            snprintf(message, message_cap, "Cannot rebuild en_base locale %d", l); goto done;
                        }
                        free(td); td = next; tsz = next_len;
                    }
                    size_t blob_len = 0;
                    uint8_t *blob = rb_blz4_encode(td, tsz, &blob_len);
                    free(td);
                    if (!blob) { free(mod.data); rb_game_encounter_free(&enc); snprintf(message, message_cap, "Cannot compress %s", rb_table_names[k]); goto done; }
                    if (!buf_pad(&mod, 16)) { free(blob); free(mod.data); rb_game_encounter_free(&enc); snprintf(message, message_cap, "Out of memory"); goto done; }
                    uint32_t new_at = (uint32_t)mod.size;
                    if (!buf_append(&mod, blob, blob_len)) { free(blob); free(mod.data); rb_game_encounter_free(&enc); snprintf(message, message_cap, "Out of memory"); goto done; }
                    free(blob);
                    rb_res_patch(mod.data, &ee, new_at, (uint32_t)blob_len, (uint32_t)tsz);
                    mod_changed = true;
                }
            } else {
                uint8_t *td = malloc(enc.tab[k].size);
                size_t tsz = enc.tab[k].size;
                if (!td) { free(mod.data); rb_game_encounter_free(&enc); snprintf(message, message_cap, "Out of memory"); goto done; }
                memcpy(td, enc.tab[k].data, tsz);
                if (has_override) {
                    for (unsigned j = 0; j < edit_count; ++j) {
                        if (!edits[j].enemy_dirty || edits[j].id % 10000 != prefix || !edits[j].override_count) continue;
                        if (!rb_tr2_apply_overrides(&td, &tsz, k, edits[j].overrides, edits[j].override_count, err, sizeof(err))) {
                            free(td); free(mod.data); rb_game_encounter_free(&enc);
                            snprintf(message, message_cap, "%s", err); goto done;
                        }
                    }
                }
                size_t blob_len = 0;
                uint8_t *blob = rb_blz4_encode(td, tsz, &blob_len);
                free(td);
                if (!blob) { free(mod.data); rb_game_encounter_free(&enc); snprintf(message, message_cap, "Cannot compress %s", rb_table_names[k]); goto done; }
                if (!buf_pad(&mod, 16)) { free(blob); free(mod.data); rb_game_encounter_free(&enc); snprintf(message, message_cap, "Out of memory"); goto done; }
                uint32_t new_at = (uint32_t)mod.size;
                if (!buf_append(&mod, blob, blob_len)) { free(blob); free(mod.data); rb_game_encounter_free(&enc); snprintf(message, message_cap, "Out of memory"); goto done; }
                free(blob);
                for (int l = 0; l < RB_LOCALES; ++l) {
                    RbEntry ee;
                    if (rb_res_find_endswith(&enc.res, (uint32_t)l, 2, suffix, &ee))
                        rb_res_patch(mod.data, &ee, new_at, (uint32_t)blob_len, (uint32_t)tsz);
                }
                mod_changed = true;
            }
        }
        rb_game_encounter_free(&enc);
        if (mod_changed) {
            uint32_t block_mod = 0;
            if (!append_patch(patch_out, &append_pos, mod.data, mod.size, &block_mod)) {
                free(mod.data); snprintf(message, message_cap, "Cannot append module archive"); goto done;
            }
            if (!game_copy) {
                game_copy = malloc(g->game_size); if (game_copy) memcpy(game_copy, g->game_buf, g->game_size);
            }
            char prefix_s[32], label[160];
            RbEntry me;
            snprintf(prefix_s, sizeof(prefix_s), "%u_", (unsigned)prefix);
            if (!game_copy || !rb_res_find_prefix(&g->game_res, 0, 0, prefix_s, &me) ||
                !rb_res_label(&g->game_res, &me, label, sizeof(label)) ||
                !rb_res_patch_all(game_copy, &g->game_res, 0, label,
                                  (6u << 28) | block_mod, (uint32_t)mod.size, (uint32_t)mod.size)) {
                free(mod.data); snprintf(message, message_cap, "Cannot relink mission module archive"); goto done;
            }
            game_changed = true;
            free(mod.data); mod = (Buf){0};
        }
    }

    /* 3. Rebuild the parent directory chain in dependency order. */
    if (base_changed) {
        if (!game_copy) { game_copy = malloc(g->game_size); if (game_copy) memcpy(game_copy, g->game_buf, g->game_size); }
        uint32_t block = 0;
        if (!game_copy || !append_patch(patch_out, &append_pos, base_copy, g->base_size, &block) ||
            !rb_res_patch_all(game_copy, &g->game_res, 0, "god_g999_Base.res",
                              (6u << 28) | block, (uint32_t)g->base_size, (uint32_t)g->base_size)) {
            snprintf(message, message_cap, "Cannot relink god_g999_Base.res"); goto done;
        }
        game_changed = true;
    }
    if (game_changed) {
        if (!menu_copy) { menu_copy = malloc(g->menu_size); if (menu_copy) memcpy(menu_copy, g->menu_buf, g->menu_size); }
        uint32_t block = 0;
        if (!menu_copy || !append_patch(patch_out, &append_pos, game_copy, g->game_size, &block) ||
            !rb_res_patch_all(menu_copy, &g->menu_res, 0, "god_game.res",
                              (6u << 28) | block, (uint32_t)g->game_size, (uint32_t)g->game_size)) {
            snprintf(message, message_cap, "Cannot relink god_game.res"); goto done;
        }
        menu_changed = true;
    }
    if (menu_changed) {
        sys_copy = malloc(g->sys_size);
        if (!sys_copy) { snprintf(message, message_cap, "Out of memory"); goto done; }
        memcpy(sys_copy, g->sys_buf, g->sys_size);
        uint32_t block = 0;
        if (!append_patch(patch_out, &append_pos, menu_copy, g->menu_size, &block) ||
            !rb_res_patch_all(sys_copy, &g->sys_res, 0, "god_menu.res",
                              (6u << 28) | block, (uint32_t)g->menu_size, (uint32_t)g->menu_size)) {
            snprintf(message, message_cap, "Cannot relink god_menu.res"); goto done;
        }
        sys_out = fopen(SYSTEM_NEXT, "wb");
        if (!sys_out || fwrite(sys_copy, 1, g->sys_size, sys_out) != g->sys_size || fflush(sys_out) || fsync(fileno(sys_out))) {
            snprintf(message, message_cap, "Cannot write staged system_update.res"); goto done;
        }
        fclose(sys_out); sys_out = NULL;
    } else if (!game_changed && !kst_changed) {
        snprintf(message, message_cap, "No saved changes to build.");
        goto done;
    }
    if (fflush(patch_out) || fsync(fileno(patch_out)) || fclose(patch_out)) {
        patch_out = NULL; snprintf(message, message_cap, "Cannot finalize staged patch.rdp"); goto done;
    }
    patch_out = NULL;
    if (sys_out) { fclose(sys_out); sys_out = NULL; }
    if (!publish_pair()) {
        snprintf(message, message_cap, "Cannot publish rePatch outputs."); goto done;
    }
    snprintf(message, message_cap, "Built patch.rdp + system_update.res in " PATCH_OUTPUT_DIR);
    ok = true;
done:
    if (patch_out) fclose(patch_out);
    if (sys_out) fclose(sys_out);
    if (!ok) { remove(PATCH_NEXT); remove(SYSTEM_NEXT); }
    free(base_copy); free(menu_copy); free(game_copy); free(sys_copy);
    free(new_module); free(new_db);
    return ok;
}
