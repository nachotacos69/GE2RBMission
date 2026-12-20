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
static uint16_t rd16g(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static uint32_t rd32g(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void wr32g(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint8_t *read_module_table(RbGame *g, size_t *out_size, char *error, size_t error_cap)
{
    RbEntry e;
    if (!rb_res_find(&g->game_res, 0, 5, "MissionModuleID_tbl", &e)) {
        snprintf(error, error_cap, "MissionModuleID_tbl missing from god_game.res");
        return NULL;
    }
    size_t sz = 0;
    uint8_t *data = rb_res_read_inline(&g->game_res, &e, &sz);
    if (!data || !sz || sz % 4) {
        free(data);
        snprintf(error, error_cap, "Cannot read MissionModuleID_tbl");
        return NULL;
    }
    if (out_size) *out_size = sz;
    return data;
}
static bool mission_module_slot(const RbGame *g, const RbKst *doc, uint16_t mission_id,
                                uint32_t *slot_out, char *error, size_t error_cap)
{
    const uint8_t *row = NULL;
    if (!rb_kst_row(doc, mission_id, &row, NULL)) {
        snprintf(error, error_cap, "Mission %u missing from mission.kst", mission_id);
        return false;
    }
    uint32_t index = rd16g(row + 0xe0);
    size_t table_size = 0;
    uint8_t *table = read_module_table((RbGame *)g, &table_size, error, error_cap);
    if (!table) return false;
    if ((size_t)index * 4 + 4 > table_size) {
        free(table);
        snprintf(error, error_cap, "Mission %u module index %u out of range", mission_id, index);
        return false;
    }
    *slot_out = rd32g(table + (size_t)index * 4);
    free(table);
    return true;
}
static bool load_module_for_slot(RbGame *g, uint32_t slot, uint8_t **out_buf, size_t *out_size,
                                 char *error, size_t error_cap)
{
    RbEntry me;
    if (!rb_res_get_entry(&g->game_res, 0, 0, slot, &me)) {
        snprintf(error, error_cap, "Module slot %u missing from god_game.res", slot);
        return false;
    }
    *out_buf = read_entry_bytes(g, &me, out_size);
    if (!*out_buf) {
        snprintf(error, error_cap, "Cannot read module slot %u archive", slot);
        return false;
    }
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
    size_t ksize = 0; RbKst doc;
    RbEntry ke;
    if (!rb_res_find(&g->db_res, 0, 2, "mission.kst", &ke)) {
        snprintf(error, error_cap, "mission.kst missing in locale 0");
        return false;
    }
    uint8_t *kdata = rb_res_read_inline(&g->db_res, &ke, &ksize);
    if (!kdata || !rb_kst_parse(kdata, ksize, &doc)) {
        free(kdata); snprintf(error, error_cap, "Cannot parse mission.kst locale 0");
        return false;
    }
    uint32_t slot = 0;
    bool slot_ok = mission_module_slot(g, &doc, mission_id, &slot, error, error_cap);
    free(kdata);
    if (!slot_ok) return false;
    if (!load_module_for_slot(g, slot, &out->module_buf, &out->module_size, error, error_cap)) {
        return false;
    }
    if (!rb_res_parse(out->module_buf, out->module_size, &out->res)) {
        snprintf(error, error_cap, "Cannot parse module archive for %u", mission_id);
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
static bool encounter_load_slot(RbGame *g, uint32_t slot, uint16_t mission_id, RbEncounter *out,
                                char *error, size_t error_cap)
{
    memset(out, 0, sizeof(*out));
    out->mission_id = mission_id;
    if (!load_module_for_slot(g, slot, &out->module_buf, &out->module_size, error, error_cap)) {
        return false;
    }
    if (!rb_res_parse(out->module_buf, out->module_size, &out->res)) {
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
bool rb_game_encounter_load(RbGame *g, uint16_t mission_id, RbEncounter *out,
                            char *error, size_t error_cap)
{
    memset(out, 0, sizeof(*out));
    size_t ksize = 0; RbKst doc;
    RbEntry ke;
    if (!rb_res_find(&g->db_res, 0, 2, "mission.kst", &ke)) {
        snprintf(error, error_cap, "mission.kst missing in locale 0");
        return false;
    }
    uint8_t *kdata = rb_res_read_inline(&g->db_res, &ke, &ksize);
    if (!kdata || !rb_kst_parse(kdata, ksize, &doc)) {
        free(kdata); snprintf(error, error_cap, "Cannot parse mission.kst locale 0");
        return false;
    }
    uint32_t slot = 0;
    bool ok = mission_module_slot(g, &doc, mission_id, &slot, error, error_cap);
    free(kdata);
    if (!ok) return false;
    return encounter_load_slot(g, slot, mission_id, out, error, error_cap);
}
static bool module_apply_edits(RbEncounter *enc, Buf *mod, const RbEdit *edits,
                               const unsigned *members, unsigned member_count,
                               char *error, size_t error_cap, bool *changed)
{
    *changed = false;
    for (int k = 0; k < RB_TABLE_COUNT; ++k) {
        if (!enc->tab[k].present) continue;
        bool has_override = false, has_display = false;
        for (unsigned mi = 0; mi < member_count; ++mi) {
            const RbEdit *ed = &edits[members[mi]];
            for (unsigned o = 0; o < ed->override_count; ++o)
                if (ed->overrides[o].table == k) has_override = true;
            if (k == RB_TAB_EN_BASE && ed->enemy_count) has_display = true;
        }
        if (!has_override && !has_display) continue;
        char suffix[64];
        snprintf(suffix, sizeof(suffix), "%s.tr2", rb_table_names[k]);
        RbEntry e0;
        if (!rb_res_find_endswith(&enc->res, 0, 2, suffix, &e0)) continue;
        bool localized = false;
        for (int l = 1; l < RB_LOCALES; ++l) {
            RbEntry el;
            if (rb_res_find_endswith(&enc->res, (uint32_t)l, 2, suffix, &el) &&
                el.location != e0.location) localized = true;
        }
        if (localized) {
            for (int l = 0; l < RB_LOCALES; ++l) {
                RbEntry ee;
                if (!rb_res_find_endswith(&enc->res, (uint32_t)l, 2, suffix, &ee)) {
                    snprintf(error, error_cap, "Localized %s missing in locale %d", rb_table_names[k], l);
                    return false;
                }
                size_t tsz = 0;
                uint8_t *td = rb_res_read_inline(&enc->res, &ee, &tsz);
                if (!td) { snprintf(error, error_cap, "Cannot read %s", rb_table_names[k]); return false; }
                bool ok = true;
                if (has_override) {
                    for (unsigned mi = 0; mi < member_count && ok; ++mi) {
                        const RbEdit *ed = &edits[members[mi]];
                        if (!ed->override_count) continue;
                        if (!rb_tr2_apply_overrides(&td, &tsz, k, ed->overrides,
                                                    ed->override_count, error, error_cap)) ok = false;
                    }
                }
                if (ok && k == RB_TAB_EN_BASE && has_display) {
                    RbTr2 t;
                    if (!rb_tr2_parse(td, tsz, &t)) { ok = false; snprintf(error, error_cap, "en_base parse failed"); }
                    else {
                        int disp_col = rb_tr2_column(&t, "en_base_display_name");
                        if (disp_col < 0 || t.count > RB_MAX_ENEMIES) {
                            ok = false; snprintf(error, error_cap, "en_base display column invalid");
                        } else {
                            char names[RB_MAX_ENEMIES][64];
                            const char *rep[RB_MAX_ENEMIES];
                            for (uint32_t r = 0; r < t.count; ++r) {
                                rb_tr2_text(&t, disp_col, r, names[r], 64);
                                for (unsigned mi = 0; mi < member_count; ++mi) {
                                    const RbEdit *ed = &edits[members[mi]];
                                    if (ed->enemy_count && r < ed->enemy_count)
                                        snprintf(names[r], sizeof(names[r]), "%s", ed->enemy[r][l]);
                                }
                                rep[r] = names[r];
                            }
                            uint8_t *next = NULL; size_t next_len = 0;
                            if (!rb_tr2_rebuild(&t, disp_col, t.count, rep, &next, &next_len)) {
                                ok = false; snprintf(error, error_cap, "Cannot rebuild en_base locale %d", l);
                            } else {
                                free(td); td = next; tsz = next_len;
                            }
                        }
                    }
                }
                if (!ok) { free(td); return false; }
                size_t blob_len = 0;
                uint8_t *blob = rb_blz4_encode(td, tsz, &blob_len);
                free(td);
                if (!blob) { snprintf(error, error_cap, "Cannot compress %s", rb_table_names[k]); return false; }
                if (!buf_pad(mod, 16)) { free(blob); snprintf(error, error_cap, "Out of memory"); return false; }
                uint32_t new_at = (uint32_t)mod->size;
                if (!buf_append(mod, blob, blob_len)) {
                    free(blob); snprintf(error, error_cap, "Out of memory"); return false;
                }
                free(blob);
                rb_res_patch(mod->data, &ee, new_at, (uint32_t)blob_len, (uint32_t)tsz);
                *changed = true;
            }
        } else {
            size_t tsz = enc->tab[k].size;
            uint8_t *td = malloc(tsz ? tsz : 1);
            if (!td) { snprintf(error, error_cap, "Out of memory"); return false; }
            if (tsz) memcpy(td, enc->tab[k].data, tsz);
            bool ok = true;
            if (has_override) {
                for (unsigned mi = 0; mi < member_count && ok; ++mi) {
                    const RbEdit *ed = &edits[members[mi]];
                    if (!ed->override_count) continue;
                    if (!rb_tr2_apply_overrides(&td, &tsz, k, ed->overrides,
                                                ed->override_count, error, error_cap)) ok = false;
                }
            }
            if (!ok) { free(td); return false; }
            size_t blob_len = 0;
            uint8_t *blob = rb_blz4_encode(td, tsz, &blob_len);
            free(td);
            if (!blob) { snprintf(error, error_cap, "Cannot compress %s", rb_table_names[k]); return false; }
            if (!buf_pad(mod, 16)) { free(blob); snprintf(error, error_cap, "Out of memory"); return false; }
            uint32_t new_at = (uint32_t)mod->size;
            if (!buf_append(mod, blob, blob_len)) {
                free(blob); snprintf(error, error_cap, "Out of memory"); return false;
            }
            free(blob);
            for (int l = 0; l < RB_LOCALES; ++l) {
                RbEntry ee;
                if (rb_res_find_endswith(&enc->res, (uint32_t)l, 2, suffix, &ee))
                    rb_res_patch(mod->data, &ee, new_at, (uint32_t)blob_len, (uint32_t)tsz);
            }
            *changed = true;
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
    uint8_t *buf = malloc(65536);
    if (!buf) return false;
    if (fseeko(src, 0, SEEK_SET)) { free(buf); return false; }
    uint64_t total = 0;
    for (;;) {
        size_t n = fread(buf, 1, 65536, src);
        if (!n) break;
        if (fwrite(buf, 1, n, dst) != n) { free(buf); return false; }
        total += n;
    }
    bool ok = !ferror(src);
    free(buf);
    if (!ok) return false;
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

typedef struct {
    unsigned edit_index;
    uint32_t donor_slot;
    uint32_t slot;
    uint16_t table_index;
    char old_ident[160];
    char new_ident[160];
} ClonePlan;

typedef struct {
    uint32_t slot;
    unsigned members[RB_MAX_EDITS];
    unsigned member_count;
} StockPlan;

typedef struct {
    uint32_t slot;
    uint32_t cap;
} UnusedSlot;

static bool ensure_game_buf(Buf *game, RbGame *g)
{
    if (game->data) return true;
    return buf_append(game, g->game_buf, g->game_size);
}

static bool label_identifier(const char *label, char *out, size_t cap)
{
    size_t n = strlen(label);
    if (n > 4 && !strcmp(label + n - 4, ".res")) n -= 4;
    if (!n || n >= cap) return false;
    memcpy(out, label, n);
    out[n] = 0;
    return true;
}

static bool module_identifier_exists(const RbGame *g, const char *ident)
{
    for (uint32_t slot = 0;; ++slot) {
        RbEntry e;
        if (!rb_res_get_entry(&g->game_res, 0, 0, slot, &e)) break;
        char label[160], id[160];
        if (!rb_res_label(&g->game_res, &e, label, sizeof(label))) continue;
        if (!label_identifier(label, id, sizeof(id))) continue;
        if (!strcmp(id, ident)) return true;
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
    uint8_t *base_copy = NULL, *menu_copy = NULL, *sys_copy = NULL;
    uint8_t *new_db = NULL;
    uint64_t append_pos = 0;
    bool base_changed = false, game_changed = false, menu_changed = false;
    uint8_t *orig_kst_data[RB_LOCALES] = {0};
    size_t orig_kst_sizes[RB_LOCALES] = {0};
    RbKst docs[RB_LOCALES];
    bool docs_loaded = false;
    uint8_t *module_table = NULL;
    size_t module_table_size = 0;
    uint32_t *module_words = NULL;
    uint32_t orig_module_count = 0;
    ClonePlan *clones = NULL;
    unsigned clone_count = 0;
    StockPlan *stocks = NULL;
    unsigned stock_count = 0;
    UnusedSlot *unused = NULL;
    unsigned unused_count = 0;
    uint16_t clone_refs[RB_MAX_EDITS];
    Buf game = {0};
    RbEncounter *enc_work = NULL;
    char err[200] = "";

    memset(clone_refs, 0xFF, sizeof(clone_refs));
    clones = calloc(RB_MAX_EDITS, sizeof(*clones));
    stocks = calloc(RB_MAX_EDITS, sizeof(*stocks));
    unused = calloc(2048, sizeof(*unused));
    enc_work = calloc(1, sizeof(*enc_work));
    if (!clones || !stocks || !unused || !enc_work) {
        snprintf(message, message_cap, "Out of memory");
        goto done;
    }
    if (!rb_game_kst(g, orig_kst_data, orig_kst_sizes, docs, err, sizeof(err))) {
        snprintf(message, message_cap, "%s", err); goto done;
    }
    docs_loaded = true;

    module_table = read_module_table(g, &module_table_size, err, sizeof(err));
    if (!module_table) { snprintf(message, message_cap, "%s", err); goto done; }
    orig_module_count = (uint32_t)(module_table_size / 4);
    module_words = malloc(module_table_size);
    if (!module_words) { snprintf(message, message_cap, "Out of memory"); goto done; }
    for (uint32_t i = 0; i < orig_module_count; ++i)
        module_words[i] = rd32g(module_table + (size_t)i * 4);

    /* Discover unused numeric module slots and their group-0 name capacities. */
    for (uint32_t slot = 0;; ++slot) {
        RbEntry e;
        if (!rb_res_get_entry(&g->game_res, 0, 0, slot, &e)) break;
        char label[160];
        if (!rb_res_label(&g->game_res, &e, label, sizeof(label))) continue;
        if (label[0] < '0' || label[0] > '9') continue;
        bool used = false;
        for (uint32_t i = 0; i < orig_module_count; ++i)
            if (module_words[i] == slot) { used = true; break; }
        if (used) continue;
        uint32_t cap = 0xFFFFFFFFu;
        for (uint32_t l = 0; l < RB_LOCALES; ++l) {
            RbEntry el;
            if (!rb_res_get_entry(&g->game_res, l, 0, slot, &el)) continue;
            if (!el.parts || el.names_ptr + 4 > g->game_res.data_start) continue;
            uint32_t ptr = rd32g(g->game_res.data + el.names_ptr);
            if (ptr >= g->game_res.data_start) continue;
            size_t len = 0;
            while (ptr + len < g->game_res.data_start && g->game_res.data[ptr + len]) ++len;
            if (len < cap) cap = (uint32_t)len;
        }
        if (cap == 0xFFFFFFFFu) continue;
        if (unused_count < 2048) {
            unused[unused_count].slot = slot;
            unused[unused_count].cap = cap;
            ++unused_count;
        }
    }

    /* Plan custom modules: [ID]_[FIELD]_CustomNN, generated in edit order. */
    for (unsigned ei = 0; ei < edit_count; ++ei) {
        if (!edits[ei].is_clone) continue;
        uint16_t donor_id = edits[ei].donor ? edits[ei].donor : edits[ei].id;
        const uint8_t *row = NULL;
        if (!rb_kst_row(&docs[0], donor_id, &row, NULL)) {
            snprintf(message, message_cap, "Clone donor mission %u missing from mission.kst", donor_id);
            goto done;
        }
        uint32_t midx = rd16g(row + 0xe0);
        if (midx >= orig_module_count) {
            snprintf(message, message_cap, "Clone donor %u has invalid module index", donor_id);
            goto done;
        }
        uint32_t donor_slot = module_words[midx];
        RbEntry de;
        char dlabel[160];
        if (!rb_res_get_entry(&g->game_res, 0, 0, donor_slot, &de) ||
            !rb_res_label(&g->game_res, &de, dlabel, sizeof(dlabel)) ||
            !label_identifier(dlabel, clones[clone_count].old_ident, sizeof(clones[clone_count].old_ident))) {
            snprintf(message, message_cap, "Cannot resolve donor module archive for mission %u", donor_id);
            goto done;
        }
        char *last = strrchr(clones[clone_count].old_ident, '_');
        if (!last) {
            snprintf(message, message_cap, "Donor module name has no field separator: %s", dlabel);
            goto done;
        }
        size_t base_len = (size_t)(last - clones[clone_count].old_ident);
        unsigned custom_index = 1;
        for (;; ++custom_index) {
            char candidate[160];
            snprintf(candidate, sizeof(candidate), "%.*s_Custom%02u",
                     (int)base_len, clones[clone_count].old_ident, custom_index);
            if (strlen(candidate) >= sizeof(clones[clone_count].new_ident)) {
                snprintf(message, message_cap, "Custom module identifier is too long");
                goto done;
            }
            bool exists = module_identifier_exists(g, candidate);
            for (unsigned k = 0; k < clone_count && !exists; ++k)
                if (!strcmp(clones[k].new_ident, candidate)) exists = true;
            if (!exists) {
                snprintf(clones[clone_count].new_ident, sizeof(clones[clone_count].new_ident),
                         "%s", candidate);
                break;
            }
        }
        size_t need = strlen(clones[clone_count].new_ident);
        int best = -1;
        for (unsigned u = 0; u < unused_count; ++u) {
            if (unused[u].cap < need) continue;
            if (best < 0 || unused[u].cap < unused[best].cap) best = (int)u;
        }
        if (best < 0) {
            snprintf(message, message_cap, "No unused god_game module slot fits %s",
                     clones[clone_count].new_ident);
            goto done;
        }
        clones[clone_count].edit_index = ei;
        clones[clone_count].donor_slot = donor_slot;
        clones[clone_count].slot = unused[best].slot;
        clones[clone_count].table_index = (uint16_t)(orig_module_count + clone_count);
        clone_refs[ei] = clones[clone_count].table_index;
        unused[best] = unused[--unused_count];
        ++clone_count;
    }

    /* Plan stock module edits grouped by their original god_game module slot. */
    for (unsigned ei = 0; ei < edit_count; ++ei) {
        if (edits[ei].is_clone || !edits[ei].enemy_dirty) continue;
        if (!edits[ei].override_count && !edits[ei].enemy_count) continue;
        const uint8_t *row = NULL;
        if (!rb_kst_row(&docs[0], edits[ei].id, &row, NULL)) {
            snprintf(message, message_cap, "Mission %u missing from mission.kst", edits[ei].id);
            goto done;
        }
        uint32_t midx = rd16g(row + 0xe0);
        if (midx >= orig_module_count) {
            snprintf(message, message_cap, "Mission %u has invalid module index", edits[ei].id);
            goto done;
        }
        uint32_t slot = module_words[midx];
        int found = -1;
        for (unsigned s = 0; s < stock_count; ++s)
            if (stocks[s].slot == slot) { found = (int)s; break; }
        if (found < 0) {
            found = (int)stock_count++;
            stocks[found].slot = slot;
            stocks[found].member_count = 0;
        }
        if (stocks[found].member_count < RB_MAX_EDITS)
            stocks[found].members[stocks[found].member_count++] = ei;
    }

    if (!strncmp(PATCH_OUTPUT_DIR, "ux0:", 4)) mkdir_ok("ux0:rePatch");
    if (!mkdir_ok(PATCH_OUTPUT_DIR)) {
        snprintf(message, message_cap, "Cannot create " PATCH_OUTPUT_DIR);
        goto done;
    }
    remove(PATCH_NEXT); remove(SYSTEM_NEXT);
    patch_out = fopen(PATCH_NEXT, "w+b");
    if (!patch_out) { snprintf(message, message_cap, "Cannot create staged patch.rdp."); goto done; }
    if (!copy_stream(g->patch, patch_out, &append_pos)) {
        snprintf(message, message_cap, "Cannot copy original patch.rdp."); goto done;
    }
    if (fseeko(patch_out, (off_t)append_pos, SEEK_SET)) { snprintf(message, message_cap, "Seek failed."); goto done; }

    /* 1. Rebuild the three mission.kst locales, update the default_db.res and
     * god_g998_Result.res mission.kst lookup copies, and link both envelopes. */
    if (kst_changed) {
        uint8_t *new_kst[RB_LOCALES] = {0};
        size_t new_sizes[RB_LOCALES] = {0};
        uint8_t *blobs[RB_LOCALES] = {0};
        size_t blob_lens[RB_LOCALES] = {0};
        if (!rb_kst_build(docs, edits, edit_count, clone_refs, new_kst, new_sizes, err, sizeof(err))) {
            snprintf(message, message_cap, "KST build failed: %s", err); goto done;
        }
        bool db_ok = true;
        for (int l = 0; l < RB_LOCALES && db_ok; ++l) {
            blobs[l] = rb_blz4_encode(new_kst[l], new_sizes[l], &blob_lens[l]);
            if (!blobs[l] || !blob_lens[l]) db_ok = false;
        }
        rb_kst_free_outputs(new_kst);
        if (!db_ok) {
            for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "Cannot encode rebuilt mission.kst"); goto done;
        }
        Buf db = {0};
        if (!buf_append(&db, g->db_buf, g->db_size)) {
            for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "Out of memory"); goto done;
        }
        for (int l = 0; l < RB_LOCALES && db_ok; ++l) {
            if (!buf_pad(&db, 16)) { db_ok = false; break; }
            uint32_t new_at = (uint32_t)db.size;
            if (!buf_append(&db, blobs[l], blob_lens[l])) { db_ok = false; break; }
            RbEntry e;
            if (!rb_res_find(&g->db_res, (uint32_t)l, 2, "mission.kst", &e)) { db_ok = false; break; }
            rb_res_patch(db.data, &e, new_at, (uint32_t)blob_lens[l], (uint32_t)new_sizes[l]);
        }
        if (!db_ok) {
            free(db.data);
            for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "Cannot rebuild default_db.res mission.kst"); goto done;
        }
        new_db = db.data;
        size_t new_db_size = db.size;
        uint32_t block_db = 0;
        if (!base_copy) {
            base_copy = malloc(g->base_size); if (base_copy) memcpy(base_copy, g->base_buf, g->base_size);
        }
        if (!base_copy || !append_patch(patch_out, &append_pos, new_db, new_db_size, &block_db)) {
            for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "Cannot append default_db.res to patch.rdp"); goto done;
        }
        if (!rb_res_patch_all(base_copy, &g->base_res, 4, "default_db.res",
                              (6u << 28) | block_db, (uint32_t)new_db_size, (uint32_t)new_db_size)) {
            for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "Cannot relink default_db.res"); goto done;
        }
        base_changed = true;
        free(new_db); new_db = NULL;

        /* Result module keeps an identical localized mission.kst used by the
         * result/reward screens; keep all clone rows and text edits in sync. */
        RbEntry res_entry;
        if (!rb_res_find(&g->game_res, 0, 0, "god_g998_Result.res", &res_entry)) {
            for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "god_g998_Result.res missing from god_game.res"); goto done;
        }
        size_t result_size = 0;
        uint8_t *result_orig = read_entry_bytes(g, &res_entry, &result_size);
        if (!result_orig) {
            for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "Cannot read god_g998_Result.res"); goto done;
        }
        Buf result = {0};
        if (!buf_append(&result, result_orig, result_size)) {
            free(result_orig);
            for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "Out of memory"); goto done;
        }
        free(result_orig);
        RbRes result_res;
        if (!rb_res_parse(result.data, result.size, &result_res)) {
            free(result.data);
            for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "Invalid god_g998_Result.res Pres header"); goto done;
        }
        RbEntry result_entries[RB_LOCALES];
        memset(result_entries, 0, sizeof(result_entries));
        bool result_ok = true;
        for (int l = 0; l < RB_LOCALES; ++l) {
            if (!rb_res_find(&result_res, (uint32_t)l, 2, "mission.kst", &result_entries[l])) {
                result_ok = false; break;
            }
        }
        for (int l = 0; l < RB_LOCALES && result_ok; ++l) {
            if (!buf_pad(&result, 16)) { result_ok = false; break; }
            uint32_t new_at = (uint32_t)result.size;
            if (!buf_append(&result, blobs[l], blob_lens[l])) { result_ok = false; break; }
            rb_res_patch(result.data, &result_entries[l], new_at, (uint32_t)blob_lens[l], (uint32_t)new_sizes[l]);
        }
        for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
        if (!result_ok) {
            free(result.data);
            snprintf(message, message_cap, "Cannot rebuild god_g998_Result.res mission.kst"); goto done;
        }
        uint32_t block_result = 0;
        if (!append_patch(patch_out, &append_pos, result.data, result.size, &block_result)) {
            free(result.data); snprintf(message, message_cap, "Cannot append god_g998_Result.res"); goto done;
        }
        if (!ensure_game_buf(&game, g)) {
            free(result.data); snprintf(message, message_cap, "Out of memory"); goto done;
        }
        if (!rb_res_patch_all(game.data, &g->game_res, 0, "god_g998_Result.res",
                              (6u << 28) | block_result, (uint32_t)result.size, (uint32_t)result.size)) {
            free(result.data); snprintf(message, message_cap, "Cannot relink god_g998_Result.res"); goto done;
        }
        game_changed = true;
        free(result.data);
    }

    /* 2a. Build isolated custom module archives for clones with new identifiers. */
    for (unsigned ci = 0; ci < clone_count; ++ci) {
        const RbEdit *ed = &edits[clones[ci].edit_index];
        if (!encounter_load_slot(g, clones[ci].donor_slot, ed->donor ? ed->donor : ed->id,
                                 enc_work, err, sizeof(err))) {
            snprintf(message, message_cap, "%s", err); goto done;
        }
        Buf mod = {0};
        if (!buf_append(&mod, enc_work->module_buf, enc_work->module_size)) {
            rb_game_encounter_free(enc_work); snprintf(message, message_cap, "Out of memory"); goto done;
        }
        unsigned member = clones[ci].edit_index;
        bool changed = false;
        if (!module_apply_edits(enc_work, &mod, edits, &member, 1, err, sizeof(err), &changed)) {
            free(mod.data); rb_game_encounter_free(enc_work);
            snprintf(message, message_cap, "%s", err); goto done;
        }
        if (!rb_res_rewrite_names(mod.data, &enc_work->res, clones[ci].old_ident,
                                  clones[ci].new_ident, err, sizeof(err))) {
            free(mod.data); rb_game_encounter_free(enc_work);
            snprintf(message, message_cap, "%s", err); goto done;
        }
        rb_game_encounter_free(enc_work);
        uint32_t block_mod = 0;
        if (!append_patch(patch_out, &append_pos, mod.data, mod.size, &block_mod)) {
            free(mod.data); snprintf(message, message_cap, "Cannot append custom module archive"); goto done;
        }
        if (!ensure_game_buf(&game, g)) {
            free(mod.data); snprintf(message, message_cap, "Out of memory"); goto done;
        }
        if (!rb_res_patch_slot_all(game.data, &g->game_res, 0, clones[ci].slot,
                                   (6u << 28) | block_mod, (uint32_t)mod.size, (uint32_t)mod.size)) {
            free(mod.data); snprintf(message, message_cap, "Cannot link custom module slot %u", clones[ci].slot); goto done;
        }
        if (!rb_res_rename_slot_all(game.data, &g->game_res, 0, clones[ci].slot,
                                    clones[ci].new_ident, err, sizeof(err))) {
            free(mod.data); snprintf(message, message_cap, "%s", err); goto done;
        }
        game_changed = true;
        free(mod.data);
    }

    /* 2b. Rebuild module archives for stock mission enemy/encounter edits. */
    for (unsigned si = 0; si < stock_count; ++si) {
        if (!encounter_load_slot(g, stocks[si].slot, 0, enc_work, err, sizeof(err))) {
            snprintf(message, message_cap, "%s", err); goto done;
        }
        Buf mod = {0};
        if (!buf_append(&mod, enc_work->module_buf, enc_work->module_size)) {
            rb_game_encounter_free(enc_work); snprintf(message, message_cap, "Out of memory"); goto done;
        }
        bool changed = false;
        if (!module_apply_edits(enc_work, &mod, edits, stocks[si].members, stocks[si].member_count,
                                err, sizeof(err), &changed)) {
            free(mod.data); rb_game_encounter_free(enc_work);
            snprintf(message, message_cap, "%s", err); goto done;
        }
        rb_game_encounter_free(enc_work);
        if (!changed) { free(mod.data); continue; }
        uint32_t block_mod = 0;
        if (!append_patch(patch_out, &append_pos, mod.data, mod.size, &block_mod)) {
            free(mod.data); snprintf(message, message_cap, "Cannot append module archive"); goto done;
        }
        if (!ensure_game_buf(&game, g)) {
            free(mod.data); snprintf(message, message_cap, "Out of memory"); goto done;
        }
        if (!rb_res_patch_slot_all(game.data, &g->game_res, 0, stocks[si].slot,
                                   (6u << 28) | block_mod, (uint32_t)mod.size, (uint32_t)mod.size)) {
            free(mod.data); snprintf(message, message_cap, "Cannot relink mission module slot %u", stocks[si].slot); goto done;
        }
        game_changed = true;
        free(mod.data);
    }

    /* 2b-2. Patch the unused mission-order category label (source_code_text
     * row 1096, "Category 6") to "Custom Missions" in all three locales. */
    if (clone_count) {
        static const uint8_t custom_label[] = {
            'C',0,'u',0,'s',0,'t',0,'o',0,'m',0,' ',0,'M',0,'i',0,'s',0,'s',0,'i',0,'o',0,'n',0,'s',0,0,0
        };
        for (int l = 0; l < RB_LOCALES; ++l) {
            RbEntry ce;
            if (!rb_res_find(&g->game_res, (uint32_t)l, 2,
                             "data-GameData-game-db-source_code_text-Tr2-source_code_text.tr2",
                             &ce)) {
                snprintf(message, message_cap, "source_code_text.tr2 missing in locale %d", l); goto done;
            }
            size_t csz = 0;
            uint8_t *cd = read_entry_bytes(g, &ce, &csz);
            RbTr2 st;
            if (!cd || !rb_tr2_parse(cd, csz, &st)) {
                free(cd); snprintf(message, message_cap, "Cannot parse source_code_text.tr2 locale %d", l); goto done;
            }
            int col = rb_tr2_column(&st, "source_code_text");
            int row = rb_tr2_row_index(&st, 1096);
            if (col < 0 || row < 0) {
                free(cd); snprintf(message, message_cap, "Custom category label row missing"); goto done;
            }
            const uint8_t **raw = calloc(st.count ? st.count : 1, sizeof(*raw));
            uint32_t *lens = calloc(st.count ? st.count : 1, sizeof(*lens));
            if (!raw || !lens) {
                free(raw); free(lens); free(cd);
                snprintf(message, message_cap, "Out of memory"); goto done;
            }
            for (uint32_t r = 0; r < st.count; ++r) {
                if ((int)r == row) { raw[r] = custom_label; lens[r] = sizeof(custom_label); }
                else {
                    uint32_t len = 0;
                    const uint8_t *cell = rb_tr2_cell(&st, col, r, &len);
                    if (!cell) { free(raw); free(lens); free(cd); snprintf(message, message_cap, "Bad source_code_text cell"); goto done; }
                    raw[r] = cell; lens[r] = len;
                }
            }
            uint8_t *td = NULL; size_t tsz = 0;
            bool built = rb_tr2_rebuild_raw(&st, col, st.count, raw, lens, &td, &tsz);
            free(raw); free(lens); free(cd);
            if (!built) { free(td); snprintf(message, message_cap, "Cannot rebuild source_code_text.tr2 locale %d", l); goto done; }
            size_t blob_len = 0;
            uint8_t *blob = rb_blz4_encode(td, tsz, &blob_len);
            free(td);
            if (!blob) { snprintf(message, message_cap, "Cannot compress source_code_text.tr2"); goto done; }
            uint32_t block = 0;
            if (!append_patch(patch_out, &append_pos, blob, blob_len, &block)) {
                free(blob); snprintf(message, message_cap, "Cannot append source_code_text.tr2"); goto done;
            }
            free(blob);
            if (!ensure_game_buf(&game, g)) { snprintf(message, message_cap, "Out of memory"); goto done; }
            rb_res_patch(game.data, &ce, (6u << 28) | block, (uint32_t)blob_len, (uint32_t)tsz);
            game_changed = true;
        }
    }

    /* 2c. Extend MissionModuleID_tbl and point clone KST rows at the new entries. */
    if (clone_count) {
        if (!ensure_game_buf(&game, g)) { snprintf(message, message_cap, "Out of memory"); goto done; }
        if (!buf_pad(&game, 16)) { snprintf(message, message_cap, "Out of memory"); goto done; }
        uint32_t table_at = (uint32_t)game.size;
        for (uint32_t i = 0; i < orig_module_count; ++i) {
            uint8_t tmp[4]; wr32g(tmp, module_words[i]);
            if (!buf_append(&game, tmp, 4)) { snprintf(message, message_cap, "Out of memory"); goto done; }
        }
        for (unsigned ci = 0; ci < clone_count; ++ci) {
            uint8_t tmp[4]; wr32g(tmp, clones[ci].slot);
            if (!buf_append(&game, tmp, 4)) { snprintf(message, message_cap, "Out of memory"); goto done; }
        }
        uint32_t words = orig_module_count + clone_count;
        for (uint32_t l = 0; l < g->game_res.total_languages; ++l) {
            RbEntry e;
            if (!rb_res_find(&g->game_res, l, 5, "MissionModuleID_tbl", &e)) continue;
            if (g->game_res.shared && l > 0) break;
            rb_res_patch(game.data, &e, (12u << 28) | table_at, words, 0);
        }
        game_changed = true;
    }

    /* 3. Rebuild the parent directory chain in dependency order. */
    if (base_changed) {
        if (!ensure_game_buf(&game, g)) { snprintf(message, message_cap, "Out of memory"); goto done; }
        uint32_t block = 0;
        if (!append_patch(patch_out, &append_pos, base_copy, g->base_size, &block) ||
            !rb_res_patch_all(game.data, &g->game_res, 0, "god_g999_Base.res",
                              (6u << 28) | block, (uint32_t)g->base_size, (uint32_t)g->base_size)) {
            snprintf(message, message_cap, "Cannot relink god_g999_Base.res"); goto done;
        }
        game_changed = true;
    }
    if (game_changed) {
        if (!menu_copy) { menu_copy = malloc(g->menu_size); if (menu_copy) memcpy(menu_copy, g->menu_buf, g->menu_size); }
        uint32_t block = 0;
        if (!menu_copy || !append_patch(patch_out, &append_pos, game.data, game.size, &block) ||
            !rb_res_patch_all(menu_copy, &g->menu_res, 0, "god_game.res",
                              (6u << 28) | block, (uint32_t)game.size, (uint32_t)game.size)) {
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
    if (docs_loaded)
        for (int l = 0; l < RB_LOCALES; ++l) free(orig_kst_data[l]);
    free(module_table); free(module_words); free(clones); free(stocks); free(unused);
    if (enc_work) free(enc_work);
    free(game.data);
    free(base_copy); free(menu_copy); free(sys_copy);
    free(new_db);
    return ok;
}
