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
static RbBuildHooks active_build_hooks;
static void build_report(const char *phase, unsigned current, unsigned total, bool cancellable)
{
    if (active_build_hooks.progress)
        active_build_hooks.progress(active_build_hooks.user, phase, current, total, cancellable);
}
static bool build_cancel_requested(void)
{
    return active_build_hooks.cancel && *active_build_hooks.cancel;
}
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
    RbEntry be;
    if (rb_res_find(&out->res, 0, 5, "FieldBgm_tbl", &be)) {
        size_t bsz = 0;
        uint8_t *bdata = rb_res_read_inline(&out->res, &be, &bsz);
        if (bdata && bsz >= 20) {
            for (int i = 0; i < 5; ++i) out->bgm[i] = rd32g(bdata + (size_t)i * 4);
            out->bgm_present = true;
        }
        free(bdata);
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

typedef struct {
    uint8_t *payload;
    size_t size;
    char names[3][64];
    unsigned name_count;
} NewModuleEntry;

static uint8_t *read_module_payload(RbGame *g, const RbRes *res, const RbEntry *e, size_t *out_size)
{
    uint32_t tag = e->location >> 28;
    if (tag == 12 || tag == 13 || tag == 11) return rb_res_read_inline(res, e, out_size);
    return read_entry_bytes(g, e, out_size);
}

static uint8_t *load_module_table(RbGame *g, const RbRes *res, uint32_t lang, int kind,
                                  RbEntry *e_out, size_t *out_size)
{
    char suffix[64];
    snprintf(suffix, sizeof(suffix), "%s.tr2", rb_table_names[kind]);
    if (!rb_res_find_endswith(res, lang, 2, suffix, e_out)) return NULL;
    return read_module_payload(g, res, e_out, out_size);
}

static uint32_t *load_group5_words(RbGame *g, const RbRes *res, const char *name,
                                   unsigned *out_count, char *error, size_t error_cap)
{
    RbEntry e;
    if (!rb_res_find(res, 0, 5, name, &e)) {
        snprintf(error, error_cap, "%s missing", name);
        return NULL;
    }
    size_t sz = 0;
    uint8_t *raw = read_module_payload(g, res, &e, &sz);
    if (!raw || sz % 4) { free(raw); snprintf(error, error_cap, "Cannot read %s", name); return NULL; }
    unsigned n = (unsigned)(sz / 4);
    uint32_t *words = malloc((n ? n : 1) * sizeof(uint32_t));
    if (!words) { free(raw); snprintf(error, error_cap, "Out of memory"); return NULL; }
    for (unsigned i = 0; i < n; ++i) words[i] = rd32g(raw + (size_t)i * 4);
    free(raw);
    *out_count = n;
    return words;
}

static bool module_entry_names(const RbRes *res, const RbEntry *e, char out[3][64], unsigned *count)
{
    memset(out, 0, 3 * 64);
    unsigned parts = e->parts < 3 ? e->parts : 3;
    for (unsigned k = 0; k < parts; ++k) {
        if (e->names_ptr + (k + 1) * 4 > res->data_start) return false;
        uint32_t ptr = rd32g(res->data + e->names_ptr + k * 4);
        if (ptr >= res->data_start) return false;
        size_t n = 0;
        while (ptr + n < res->data_start && res->data[ptr + n] && n < 63) {
            out[k][n] = (char)res->data[ptr + n];
            ++n;
        }
        out[k][n] = 0;
    }
    *count = parts;
    return true;
}

/* Rebuild a module Pres directory with add_count extra group-2 entries.
 * Existing payloads are shifted after a freshly packed directory and all inline
 * offsets are adjusted; new entries are appended inline to the module payload. */
static bool module_add_group2_entries(Buf *mod, const RbRes *res, const NewModuleEntry *add,
                                      unsigned add_count, char *error, size_t error_cap)
{
    if (!mod || !res || !add_count) return true;
    if (res->shared || res->stored_tables < 1 || res->stored_tables > 6) {
        snprintf(error, error_cap, "Unsupported module Pres layout for adding entries");
        return false;
    }
    const uint8_t *old = mod->data;
    size_t old_size = mod->size;
    uint32_t old_data_start = res->data_start;
    if (old_data_start > old_size) { snprintf(error, error_cap, "Invalid module directory bounds"); return false; }
    size_t payload_len = old_size - old_data_start;
    uint32_t header_size = res->table_off[0];
    if (header_size < 0x20 || header_size > old_data_start) {
        snprintf(error, error_cap, "Invalid module header size"); return false;
    }
    Buf nb = {0};
    if (!buf_append(&nb, old, header_size)) { snprintf(error, error_cap, "Out of memory"); return false; }
    const unsigned max_inline = 8192;
    uint32_t *inline_toc = malloc(max_inline * sizeof(uint32_t));
    uint32_t *inline_loc = malloc(max_inline * sizeof(uint32_t));
    uint32_t *new_toc = calloc((size_t)add_count * res->stored_tables, sizeof(uint32_t));
    if (!inline_toc || !inline_loc || !new_toc) {
        free(inline_toc); free(inline_loc); free(new_toc); free(nb.data);
        snprintf(error, error_cap, "Out of memory"); return false;
    }
    unsigned inline_count = 0;
    unsigned new_seen = 0;
    bool ok = true;
    for (uint32_t li = 0; li < res->stored_tables && ok; ++li) {
        uint32_t tab_off_old = res->table_off[li];
        if (tab_off_old + 0x40 > old_data_start) { ok = false; break; }
        uint32_t tab_off_new = (uint32_t)nb.size;
        uint8_t zeros64[64]; memset(zeros64, 0, sizeof(zeros64));
        if (!buf_append(&nb, zeros64, 64)) { ok = false; break; }
        uint32_t dir_new[8] = {0}, count_new[8] = {0}, dir_old[8] = {0}, count_old[8] = {0};
        for (int g = 0; g < 8; ++g) {
            dir_old[g] = rd32g(old + tab_off_old + g * 8);
            count_old[g] = rd32g(old + tab_off_old + g * 8 + 4);
            count_new[g] = count_old[g] + ((g == 2) ? add_count : 0);
            dir_new[g] = (uint32_t)nb.size;
            size_t bytes = (size_t)count_new[g] * 32;
            if (bytes && !buf_reserve(&nb, bytes)) { ok = false; break; }
            if (bytes) {
                memset(nb.data + nb.size, 0, bytes);
                nb.size += bytes;
            }
        }
        if (!ok) break;
        for (int g = 0; g < 8 && ok; ++g) {
            for (uint32_t slot = 0; slot < count_old[g] && ok; ++slot) {
                if (dir_old[g] + (size_t)(slot + 1) * 32 > old_data_start) { ok = false; break; }
                const uint8_t *otoc = old + dir_old[g] + (size_t)slot * 32;
                uint32_t loc = rd32g(otoc);
                uint32_t units = rd32g(otoc + 4);
                uint32_t names_ptr = rd32g(otoc + 8);
                uint32_t parts = rd32g(otoc + 12);
                uint32_t expanded = rd32g(otoc + 28);
                if (parts > 16) { ok = false; break; }
                uint32_t names_at = (uint32_t)nb.size;
                uint8_t name_zeros[64]; memset(name_zeros, 0, sizeof(name_zeros));
                if (!buf_append(&nb, name_zeros, parts * 4)) { ok = false; break; }
                for (uint32_t k = 0; k < parts && ok; ++k) {
                    if (names_ptr + (k + 1) * 4 > old_data_start) { ok = false; break; }
                    uint32_t ptr = rd32g(old + names_ptr + k * 4);
                    if (ptr >= old_data_start) { ok = false; break; }
                    size_t len = 0;
                    while (ptr + len < old_data_start && old[ptr + len]) ++len;
                    uint32_t str_at = (uint32_t)nb.size;
                    if (!buf_append(&nb, old + ptr, len + 1)) { ok = false; break; }
                    wr32g(nb.data + names_at + k * 4, str_at);
                }
                if (!ok) break;
                uint32_t toc_new = dir_new[g] + slot * 32;
                memcpy(nb.data + toc_new, otoc, 32);
                wr32g(nb.data + toc_new + 8, names_at);
                (void)units; (void)expanded;
                uint32_t tag = loc >> 28;
                if ((tag == 11 || tag == 12 || tag == 13) && inline_count < max_inline) {
                    inline_toc[inline_count] = toc_new;
                    inline_loc[inline_count] = loc;
                    ++inline_count;
                }
            }
            if (!ok) break;
            if (g == 2) {
                for (unsigned j = 0; j < add_count && ok; ++j) {
                    uint32_t slot = count_old[g] + j;
                    uint32_t toc_new = dir_new[g] + slot * 32;
                    uint32_t names_at = (uint32_t)nb.size;
                    uint32_t parts = add[j].name_count ? add[j].name_count : 2;
                    if (parts > 3) parts = 3;
                    uint8_t name_zeros[64]; memset(name_zeros, 0, sizeof(name_zeros));
                    if (!buf_append(&nb, name_zeros, parts * 4)) { ok = false; break; }
                    for (uint32_t k = 0; k < parts && ok; ++k) {
                        const char *str = add[j].names[k];
                        size_t len = strlen(str);
                        uint32_t str_at = (uint32_t)nb.size;
                        if (!buf_append(&nb, str, len + 1)) { ok = false; break; }
                        wr32g(nb.data + names_at + k * 4, str_at);
                    }
                    if (!ok) break;
                    memset(nb.data + toc_new, 0, 32);
                    wr32g(nb.data + toc_new + 4, (uint32_t)add[j].size);
                    wr32g(nb.data + toc_new + 8, names_at);
                    wr32g(nb.data + toc_new + 12, parts);
                    wr32g(nb.data + toc_new + 28, (uint32_t)add[j].size);
                    new_toc[(size_t)j * res->stored_tables + li] = toc_new;
                    ++new_seen;
                }
            }
        }
        if (!ok) break;
        if (!buf_pad(&nb, 16)) { ok = false; break; }
        uint32_t tab_size_new = (uint32_t)nb.size - tab_off_new;
        for (int g = 0; g < 8; ++g) {
            wr32g(nb.data + tab_off_new + g * 8, dir_new[g]);
            wr32g(nb.data + tab_off_new + g * 8 + 4, count_new[g]);
        }
        if (0x20 + (li + 1) * 8 > header_size) { ok = false; break; }
        wr32g(nb.data + 0x20 + li * 8, tab_off_new);
        wr32g(nb.data + 0x20 + li * 8 + 4, tab_size_new);
    }
    if (ok && new_seen != add_count * res->stored_tables) ok = false;
    uint32_t new_data_start = 0;
    if (ok) {
        if (!buf_pad(&nb, 16)) ok = false;
        new_data_start = (uint32_t)nb.size;
        wr32g(nb.data + 0x10, new_data_start);
        if (!buf_append(&nb, old + old_data_start, payload_len)) ok = false;
    }
    if (ok) {
        for (unsigned j = 0; j < add_count && ok; ++j) {
            if (!buf_pad(&nb, 16)) { ok = false; break; }
            uint32_t at = (uint32_t)nb.size;
            if (!buf_append(&nb, add[j].payload, add[j].size)) { ok = false; break; }
            for (uint32_t li = 0; li < res->stored_tables; ++li)
                wr32g(nb.data + new_toc[(size_t)j * res->stored_tables + li], (12u << 28) | at);
        }
    }
    if (ok) {
        int64_t delta = (int64_t)new_data_start - (int64_t)old_data_start;
        for (unsigned i = 0; i < inline_count; ++i) {
            uint32_t loc = inline_loc[i];
            uint32_t rel = loc & 0x0FFFFFFFu;
            uint32_t new_rel = rel;
            if (rel >= old_data_start) new_rel = (uint32_t)((int64_t)rel + delta);
            wr32g(nb.data + inline_toc[i], (loc & 0xF0000000u) | (new_rel & 0x0FFFFFFFu));
        }
    }
    free(inline_toc); free(inline_loc); free(new_toc);
    if (!ok) { free(nb.data); snprintf(error, error_cap, "Cannot extend mission module directory"); return false; }
    free(mod->data);
    mod->data = nb.data; mod->size = nb.size; mod->cap = nb.cap;
    return true;
}

typedef struct {
    uint32_t id;
    uint8_t *cell[RB_TR2_MAX_COLUMNS];
    uint32_t len[RB_TR2_MAX_COLUMNS];
} BuiltRow;

typedef struct {
    BuiltRow *rows;
    uint32_t count, cap, fields;
} BuiltRows;

static uint32_t tr2_row_id(const RbTr2 *t, uint32_t row)
{
    uint32_t ids_pos = 64 + t->fields * 20 + 4;
    return rd32g(t->data + ids_pos + row * 4);
}

static void built_rows_free(BuiltRows *b)
{
    if (!b) return;
    for (uint32_t r = 0; r < b->count; ++r)
        for (uint32_t c = 0; c < b->fields; ++c) free(b->rows[r].cell[c]);
    free(b->rows);
    memset(b, 0, sizeof(*b));
}

static bool built_rows_add(BuiltRows *b, uint32_t id, const RbTr2 *src, uint32_t src_row,
                           uint32_t *index_out)
{
    if (!b->fields) b->fields = src->fields;
    if (b->fields != src->fields) return false;
    if (b->count == b->cap) {
        uint32_t cap = b->cap ? b->cap * 2 : 16;
        BuiltRow *rows = realloc(b->rows, (size_t)cap * sizeof(*rows));
        if (!rows) return false;
        b->rows = rows; b->cap = cap;
    }
    BuiltRow *row = &b->rows[b->count];
    memset(row, 0, sizeof(*row));
    row->id = id;
    for (uint32_t c = 0; c < src->fields; ++c) {
        uint32_t len = 0;
        const uint8_t *cell = rb_tr2_cell(src, (int)c, src_row, &len);
        if (!cell) { for (uint32_t k = 0; k < c; ++k) free(row->cell[k]); return false; }
        if (len) {
            row->cell[c] = malloc(len);
            if (!row->cell[c]) { for (uint32_t k = 0; k < c; ++k) free(row->cell[k]); return false; }
            memcpy(row->cell[c], cell, len);
        }
        row->len[c] = len;
    }
    if (index_out) *index_out = b->count;
    ++b->count;
    return true;
}

static int built_row_cmp(const void *a, const void *b)
{
    const BuiltRow *x = a, *y = b;
    return x->id < y->id ? -1 : x->id > y->id ? 1 : 0;
}

static bool built_rows_build(BuiltRows *b, const RbTr2 *tmpl, uint8_t **out, size_t *out_len)
{
    if (!b->count) {
        uint8_t *d = NULL; size_t n = 0;
        if (!rb_tr2_build_custom(tmpl, 0, NULL, NULL, NULL, &d, &n)) return false;
        *out = d; if (out_len) *out_len = n;
        return true;
    }
    qsort(b->rows, b->count, sizeof(*b->rows), built_row_cmp);
    for (uint32_t r = 1; r < b->count; ++r)
        if (b->rows[r].id == b->rows[r - 1].id) return false;
    uint32_t *ids = calloc(b->count, sizeof(*ids));
    const uint8_t **cells = calloc((size_t)b->count * b->fields, sizeof(*cells));
    uint32_t *lens = calloc((size_t)b->count * b->fields, sizeof(*lens));
    if (!ids || !cells || !lens) { free(ids); free(cells); free(lens); return false; }
    for (uint32_t r = 0; r < b->count; ++r) {
        ids[r] = b->rows[r].id;
        for (uint32_t c = 0; c < b->fields; ++c) {
            cells[(size_t)r * b->fields + c] = b->rows[r].cell[c];
            lens[(size_t)r * b->fields + c] = b->rows[r].len[c];
        }
    }
    bool ok = rb_tr2_build_custom(tmpl, b->count, ids, cells, lens, out, out_len);
    free(ids); free(cells); free(lens);
    return ok;
}

static uint8_t *load_class_table(RbGame *g, const RbEncounter *m, int k, int locale,
                                 RbEntry *entry_out, size_t *out_size)
{
    uint8_t *data = load_module_table(g, &m->res, (uint32_t)locale, k, entry_out, out_size);
    if (!data && locale != 0)
        data = load_module_table(g, &m->res, 0, k, entry_out, out_size);
    return data;
}

static bool table_is_localized(const RbEncounter *enc, int k, char *suffix, size_t suffix_cap)
{
    snprintf(suffix, suffix_cap, "%s.tr2", rb_table_names[k]);
    RbEntry e0;
    if (!rb_res_find_endswith(&enc->res, 0, 2, suffix, &e0)) return false;
    for (int l = 1; l < RB_LOCALES; ++l) {
        RbEntry el;
        if (rb_res_find_endswith(&enc->res, (uint32_t)l, 2, suffix, &el) &&
            el.location != e0.location) return true;
    }
    return false;
}

static bool apply_overrides_for_table(uint8_t **td, size_t *tsz, int k,
                                      const RbEdit *edits, const unsigned *members,
                                      unsigned member_count, char *error, size_t error_cap)
{
    for (unsigned mi = 0; mi < member_count; ++mi) {
        const RbEdit *ed = &edits[members[mi]];
        bool any = false;
        for (unsigned o = 0; o < ed->override_count; ++o)
            if (ed->overrides[o].table == k) { any = true; break; }
        if (!any) continue;
        if (!rb_tr2_apply_overrides(td, tsz, k, ed->overrides, ed->override_count,
                                    error, error_cap)) return false;
    }
    return true;
}

static bool apply_display_names_to_table(uint8_t **td, size_t *tsz, int locale,
                                         const RbEdit *edits, const unsigned *members,
                                         unsigned member_count, char *error, size_t error_cap)
{
    RbTr2 t;
    if (!rb_tr2_parse(*td, *tsz, &t)) {
        snprintf(error, error_cap, "en_base parse failed"); return false;
    }
    int disp_col = rb_tr2_column(&t, "en_base_display_name");
    if (disp_col < 0 || t.count > RB_MAX_ENEMIES) {
        snprintf(error, error_cap, "en_base display column invalid"); return false;
    }
    char names[RB_MAX_ENEMIES][64];
    const char *rep[RB_MAX_ENEMIES];
    for (uint32_t r = 0; r < t.count; ++r) {
        rb_tr2_text(&t, disp_col, r, names[r], sizeof(names[r]));
        for (unsigned mi = 0; mi < member_count; ++mi) {
            const RbEdit *ed = &edits[members[mi]];
            if (ed->enemy_count && r < ed->enemy_count)
                snprintf(names[r], sizeof(names[r]), "%s", ed->enemy[r][locale]);
        }
        rep[r] = names[r];
    }
    uint8_t *next = NULL; size_t next_len = 0;
    if (!rb_tr2_rebuild(&t, disp_col, t.count, rep, &next, &next_len)) {
        snprintf(error, error_cap, "Cannot rebuild en_base locale %d", locale); return false;
    }
    free(*td); *td = next; *tsz = next_len;
    return true;
}

static bool tables_compatible(const RbTr2 *tmpl, const RbTr2 *src)
{
    if (tmpl->fields != src->fields) return false;
    for (uint32_t c = 0; c < tmpl->fields; ++c) {
        if (strcmp(tmpl->col[c].name, src->col[c].name)) return false;
        if (strcmp(tmpl->col[c].type, src->col[c].type)) return false;
        if (tmpl->col[c].width != src->col[c].width) return false;
    }
    return true;
}

typedef struct {
    uint8_t active;
    uint8_t has_delete;
    uint8_t old_count;
    uint8_t new_count;
    uint8_t map[13];
    uint8_t action[13];
    uint16_t donor_mission[13];
    uint16_t donor_class[13];
} ClassPlan;

static bool class_plan_add_edit(ClassPlan *plan, const RbEdit *ed, uint32_t count,
                               char *error, size_t error_cap)
{
    for (unsigned i = 0; i < ed->class_op_count && i < RB_MAX_CLASS_OPS; ++i) {
        const RbClassOp *op = &ed->class_ops[i];
        if (!op->action) continue;
        if (op->action > 2 || !op->target || op->target > count) {
            snprintf(error, error_cap, "Invalid enemy class operation"); return false;
        }
        if (op->action == 1 && (!op->donor_mission || !op->donor_class)) {
            snprintf(error, error_cap, "Enemy replacement donor is missing"); return false;
        }
        plan->action[op->target] = op->action;
        plan->donor_mission[op->target] = op->donor_mission;
        plan->donor_class[op->target] = op->donor_class;
        plan->active = 1;
        if (op->action == 2) plan->has_delete = 1;
    }
    return true;
}

static bool class_plan_finish(ClassPlan *plan, uint32_t count, char *error, size_t error_cap)
{
    if (!plan->active) return true;
    unsigned dest = 1;
    for (unsigned c = 1; c <= count; ++c) {
        if (plan->action[c] == 2) plan->map[c] = 0;
        else plan->map[c] = (uint8_t)dest++;
    }
    if (dest == 1) {
        snprintf(error, error_cap, "Cannot delete every enemy class"); return false;
    }
    plan->new_count = (uint8_t)(dest - 1);
    return true;
}

static bool build_class_plan(const RbEncounter *enc, const RbEdit *edits,
                             const unsigned *members, unsigned member_count,
                             ClassPlan *plan, char *error, size_t error_cap)
{
    memset(plan, 0, sizeof(*plan));
    if (!enc->tab[RB_TAB_EN_BASE].present) return true;
    uint32_t count = enc->tab[RB_TAB_EN_BASE].tr2.count;
    if (count > RB_MAX_ENEMIES) {
        snprintf(error, error_cap, "en_base has too many classes"); return false;
    }
    plan->old_count = (uint8_t)count;
    for (unsigned c = 1; c <= count; ++c) plan->map[c] = (uint8_t)c;
    for (unsigned mi = 0; mi < member_count; ++mi) {
        if (!class_plan_add_edit(plan, &edits[members[mi]], count, error, error_cap)) return false;
    }
    return class_plan_finish(plan, count, error, error_cap);
}

typedef struct {
    bool loaded;
    RbEncounter enc;
} DonorSlot;

static bool load_donor_slot(RbGame *g, uint16_t mission_id, uint16_t class_id,
                            DonorSlot *slot, char *error, size_t error_cap)
{
    if (slot->loaded) return true;
    if (!g) { snprintf(error, error_cap, "Missing game handle for donor module"); return false; }
    memset(&slot->enc, 0, sizeof(slot->enc));
    size_t ksize = 0; RbKst doc; RbEntry ke;
    if (!rb_res_find(&g->db_res, 0, 2, "mission.kst", &ke)) {
        snprintf(error, error_cap, "mission.kst missing in locale 0"); return false;
    }
    uint8_t *kdata = rb_res_read_inline(&g->db_res, &ke, &ksize);
    if (!kdata || !rb_kst_parse(kdata, ksize, &doc)) {
        free(kdata); snprintf(error, error_cap, "Cannot parse mission.kst"); return false;
    }
    uint32_t module_slot = 0;
    bool ok = mission_module_slot(g, &doc, mission_id, &module_slot, error, error_cap);
    free(kdata);
    if (!ok) return false;
    if (!encounter_load_slot(g, module_slot, mission_id, &slot->enc, error, error_cap)) return false;
    if (!slot->enc.tab[RB_TAB_EN_BASE].present ||
        rb_tr2_row_index(&slot->enc.tab[RB_TAB_EN_BASE].tr2, class_id) < 0) {
        snprintf(error, error_cap, "Enemy donor D%u C%u is missing", mission_id, class_id);
        rb_game_encounter_free(&slot->enc); return false;
    }
    slot->loaded = true;
    return true;
}

static bool extract_class_rows(int k, const RbTr2 *src, uint32_t source_class, uint32_t dest,
                               BuiltRows *out, RbGame *g, char *error, size_t error_cap)
{
    (void)g;
    if (k == 0) {
        int row = rb_tr2_row_index(src, source_class);
        if (row < 0) { snprintf(error, error_cap, "Source en_base class %u missing", source_class); return false; }
        return built_rows_add(out, dest, src, (uint32_t)row, NULL);
    }
    if (k >= 1 && k <= 4) {
        uint32_t name_col = k == 1 ? 7 : k == 2 ? 4 : 0;
        for (uint32_t r = 0; r < src->count; ++r) {
            uint32_t id = tr2_row_id(src, r);
            if (id % 10 != source_class) continue;
            uint32_t idx = 0;
            if (!built_rows_add(out, id - source_class + dest, src, r, &idx)) return false;
            BuiltRow *row = &out->rows[idx];
            if (name_col < out->fields && row->len[name_col] >= 1 &&
                row->cell[name_col][0] == (uint8_t)('0' + source_class))
                row->cell[name_col][0] = (uint8_t)('0' + dest);
            if ((k == 3 || k == 4) && out->fields > 1 && row->len[1] >= 4) {
                for (uint32_t b = 0; b + 4 <= row->len[1]; b += 4) {
                    uint32_t old = rd32g(row->cell[1] + b);
                    if (old && old % 10 == source_class)
                        wr32g(row->cell[1] + b, old - source_class + dest);
                }
            }
        }
        return true;
    }
    if (k == RB_TAB_EN_GROUP || (k >= 5 && k <= 8)) {
        for (uint32_t r = 0; r < src->count; ++r) {
            uint32_t len0 = 0;
            const uint8_t *c0 = rb_tr2_cell(src, 0, r, &len0);
            if (!c0 || !len0) continue;
            uint32_t owner = (k == 8) ? (uint32_t)c0[0] : (uint32_t)c0[0];
            uint32_t want = (k == 8) ? (uint32_t)('0' + source_class) : source_class;
            if (owner != want) continue;
            uint32_t new_id = k == 8 ? out->count : out->count + 1;
            uint32_t idx = 0;
            if (!built_rows_add(out, new_id, src, r, &idx)) return false;
            BuiltRow *row = &out->rows[idx];
            if (!row->len[0]) continue;
            if (k == 8) row->cell[0][0] = (uint8_t)('0' + dest);
            else row->cell[0][0] = (uint8_t)dest;
            if (k == 8) {
                for (uint32_t c = 2; c < out->fields; ++c) {
                    if (row->len[c] < 4) continue;
                    for (uint32_t b = 0; b + 4 <= row->len[c]; b += 4) {
                        uint32_t old = rd32g(row->cell[c] + b);
                        if (old && old % 10 == source_class)
                            wr32g(row->cell[c] + b, old - source_class + dest);
                    }
                }
            }
        }
        return true;
    }
    return true;
}

static bool patch_table_blob(Buf *mod, const RbEncounter *enc, int k, bool localized,
                             int locale, const uint8_t *td, size_t tsz,
                             char *error, size_t error_cap)
{
    size_t blob_len = 0;
    uint8_t *blob = rb_blz4_encode(td, tsz, &blob_len);
    if (!blob) { snprintf(error, error_cap, "Cannot compress %s", rb_table_names[k]); return false; }
    if (!buf_pad(mod, 16)) { free(blob); snprintf(error, error_cap, "Out of memory"); return false; }
    uint32_t new_at = (uint32_t)mod->size;
    if (!buf_append(mod, blob, blob_len)) {
        free(blob); snprintf(error, error_cap, "Out of memory"); return false;
    }
    free(blob);
    char suffix[64];
    snprintf(suffix, sizeof(suffix), "%s.tr2", rb_table_names[k]);
    for (int l = 0; l < RB_LOCALES; ++l) {
        if (localized && l != locale) continue;
        RbEntry ee;
        if (rb_res_find_endswith(&enc->res, (uint32_t)l, 2, suffix, &ee))
            rb_res_patch(mod->data, &ee, new_at, (uint32_t)blob_len, (uint32_t)tsz);
    }
    return true;
}

static bool build_class_table(RbGame *g, RbEncounter *enc, Buf *mod, const ClassPlan *plan,
                              const RbEdit *edits, const unsigned *members, unsigned member_count,
                              int k, DonorSlot *donors, bool has_display,
                              char *error, size_t error_cap, bool *changed)
{
    char suffix[64];
    if (!table_is_localized(enc, k, suffix, sizeof(suffix))) {
        RbEntry e0;
        if (!rb_res_find_endswith(&enc->res, 0, 2, suffix, &e0)) return true;
    }
    bool localized = table_is_localized(enc, k, suffix, sizeof(suffix));
    int locales = localized ? RB_LOCALES : 1;
    for (int l = 0; l < locales; ++l) {
        RbEntry te;
        size_t tsz = 0;
        uint8_t *td = load_module_table(g, &enc->res, localized ? (uint32_t)l : 0, k, &te, &tsz);
        if (!td) {
            if (localized) {
                snprintf(error, error_cap, "Localized %s missing in locale %d", rb_table_names[k], l);
                return false;
            }
            continue;
        }
        if (!apply_overrides_for_table(&td, &tsz, k, edits, members, member_count, error, error_cap)) {
            free(td); return false;
        }
        if (k == RB_TAB_EN_BASE && has_display) {
            if (!apply_display_names_to_table(&td, &tsz, l, edits, members, member_count, error, error_cap)) {
                free(td); return false;
            }
        }
        RbTr2 tmpl;
        if (!rb_tr2_parse(td, tsz, &tmpl)) {
            free(td); snprintf(error, error_cap, "Cannot parse %s", rb_table_names[k]); return false;
        }
        BuiltRows rows; memset(&rows, 0, sizeof(rows));
        bool ok = true;
        for (unsigned old_c = 1; old_c <= plan->old_count && ok; ++old_c) {
            uint32_t dest = plan->map[old_c];
            if (!dest) continue;
            if (plan->action[old_c] == 1) {
                DonorSlot *ds = &donors[old_c];
                if (!load_donor_slot(g, plan->donor_mission[old_c], plan->donor_class[old_c], ds,
                                     error, error_cap)) { ok = false; break; }
                RbEntry de;
                size_t dsz = 0;
                uint8_t *dd = load_class_table(g, &ds->enc, k, localized ? l : 0, &de, &dsz);
                if (!dd) {
                    snprintf(error, error_cap, "Donor %s missing from enemy module", rb_table_names[k]);
                    ok = false; break;
                }
                RbTr2 dt;
                if (!rb_tr2_parse(dd, dsz, &dt)) {
                    free(dd); snprintf(error, error_cap, "Cannot parse donor %s", rb_table_names[k]);
                    ok = false; break;
                }
                if (!tables_compatible(&tmpl, &dt)) {
                    free(dd); snprintf(error, error_cap, "Donor %s schema differs", rb_table_names[k]);
                    ok = false; break;
                }
                ok = extract_class_rows(k, &dt, plan->donor_class[old_c], dest, &rows, g, error, error_cap);
                free(dd);
            } else {
                ok = extract_class_rows(k, &tmpl, old_c, dest, &rows, g, error, error_cap);
            }
        }
        uint8_t *out = NULL; size_t out_len = 0;
        if (ok) ok = built_rows_build(&rows, &tmpl, &out, &out_len);
        if (!ok && !error[0]) snprintf(error, error_cap, "Cannot rebuild %s", rb_table_names[k]);
        built_rows_free(&rows);
        free(td);
        if (!ok) { free(out); return false; }
        if (!patch_table_blob(mod, enc, k, localized, l, out, out_len, error, error_cap)) {
            free(out); return false;
        }
        free(out);
        *changed = true;
    }
    return true;
}

static bool remap_enemy_entry_table(RbGame *g, RbEncounter *enc, Buf *mod, const ClassPlan *plan,
                                    const RbEdit *edits, const unsigned *members, unsigned member_count,
                                    char *error, size_t error_cap, bool *changed)
{
    char suffix[64];
    RbEntry e0;
    snprintf(suffix, sizeof(suffix), "enemy_entry_table.tr2");
    if (!rb_res_find_endswith(&enc->res, 0, 2, suffix, &e0)) return false;
    bool localized = table_is_localized(enc, RB_TAB_ENEMY_ENTRY, suffix, sizeof(suffix));
    int locales = localized ? RB_LOCALES : 1;
    for (int l = 0; l < locales; ++l) {
        RbEntry te; size_t tsz = 0;
        uint8_t *td = load_module_table(g, &enc->res, localized ? (uint32_t)l : 0,
                                        RB_TAB_ENEMY_ENTRY, &te, &tsz);
        if (!td) {
            if (localized) { snprintf(error, error_cap, "Localized enemy_entry_table missing locale %d", l); return false; }
            return false;
        }
        if (!apply_overrides_for_table(&td, &tsz, RB_TAB_ENEMY_ENTRY, edits, members,
                                       member_count, error, error_cap)) { free(td); return false; }
        RbTr2 t;
        if (!rb_tr2_parse(td, tsz, &t)) {
            free(td); snprintf(error, error_cap, "Cannot parse enemy_entry_table"); return false;
        }
        int c0 = rb_tr2_column(&t, "ENEMY_ENTRY_ENEMY0_ID");
        int c0p = rb_tr2_column(&t, "ENEMY_ENTRY_ENEMY0_PER");
        int c1 = rb_tr2_column(&t, "ENEMY_ENTRY_ENEMY1_ID");
        int c1p = rb_tr2_column(&t, "ENEMY_ENTRY_ENEMY1_PER");
        BuiltRows rows; memset(&rows, 0, sizeof(rows));
        bool ok = true;
        for (uint32_t r = 0; r < t.count && ok; ++r) {
            uint32_t old0 = 0, old1 = 0;
            if (c0 >= 0) {
                uint32_t len = 0; const uint8_t *p = rb_tr2_cell(&t, c0, r, &len);
                if (p && len >= 2) old0 = p[0] | (uint32_t)p[1] << 8;
            }
            if (c1 >= 0) {
                uint32_t len = 0; const uint8_t *p = rb_tr2_cell(&t, c1, r, &len);
                if (p && len >= 2) old1 = p[0] | (uint32_t)p[1] << 8;
            }
            uint32_t new0 = old0, new1 = old1;
            if (old0 && old0 <= plan->old_count) new0 = plan->map[old0];
            if (old1 && old1 <= plan->old_count) new1 = plan->map[old1];
            if (old0 && old1 && !new0 && !new1) continue;
            uint32_t idx = 0;
            if (!built_rows_add(&rows, tr2_row_id(&t, r), &t, r, &idx)) { ok = false; break; }
            BuiltRow *row = &rows.rows[idx];
            if (c0 >= 0 && row->len[c0] >= 2) {
                row->cell[c0][0] = (uint8_t)new0; row->cell[c0][1] = (uint8_t)(new0 >> 8);
            }
            if (c1 >= 0 && row->len[c1] >= 2) {
                row->cell[c1][0] = (uint8_t)new1; row->cell[c1][1] = (uint8_t)(new1 >> 8);
            }
            if (!new0 && c0p >= 0 && row->len[c0p] >= 1) row->cell[c0p][0] = 0;
            if (!new1 && c1p >= 0 && row->len[c1p] >= 1) row->cell[c1p][0] = 0;
        }
        uint8_t *out = NULL; size_t out_len = 0;
        if (ok) ok = built_rows_build(&rows, &t, &out, &out_len);
        built_rows_free(&rows);
        free(td);
        if (!ok) { free(out); snprintf(error, error_cap, "Cannot rebuild enemy_entry_table"); return false; }
        bool patched = patch_table_blob(mod, enc, RB_TAB_ENEMY_ENTRY, localized, l,
                                        out, out_len, error, error_cap);
        free(out);
        if (!patched) return false;
        *changed = true;
    }
    return true;
}

static bool quest_id_deleted(uint16_t row_id, const RbEdit *edits, const unsigned *members,
                             unsigned member_count)
{
    if (row_id >= 256) return false;
    for (unsigned mi = 0; mi < member_count; ++mi)
        if (edits[members[mi]].deleted_quests[row_id]) return true;
    return false;
}

static bool apply_quest_flow_edits(RbGame *g, RbEncounter *enc, Buf *mod, const ClassPlan *plan,
                                   const RbEdit *edits, const unsigned *members, unsigned member_count,
                                   bool has_override, char *error, size_t error_cap, bool *changed)
{
    if (!enc->tab[RB_TAB_QUEST_FLOW].present) return true;
    char suffix[64];
    bool localized = table_is_localized(enc, RB_TAB_QUEST_FLOW, suffix, sizeof(suffix));
    int locales = localized ? RB_LOCALES : 1;
    for (int l = 0; l < locales; ++l) {
        RbEntry te; size_t tsz = 0;
        uint8_t *td = load_module_table(g, &enc->res, localized ? (uint32_t)l : 0,
                                        RB_TAB_QUEST_FLOW, &te, &tsz);
        if (!td) {
            if (localized) { snprintf(error, error_cap, "Localized quest_flow missing locale %d", l); return false; }
            return false;
        }
        if (has_override &&
            !apply_overrides_for_table(&td, &tsz, RB_TAB_QUEST_FLOW, edits, members,
                                       member_count, error, error_cap)) { free(td); return false; }
        RbTr2 t;
        if (!rb_tr2_parse(td, tsz, &t)) {
            free(td); snprintf(error, error_cap, "Cannot parse quest_flow"); return false;
        }
        int c_cls = rb_tr2_column(&t, "quest_flow_enemy_entry_class_id");
        int c_req = rb_tr2_column(&t, "quest_flow_start_reaching_quest_ids");
        int c_st = rb_tr2_column(&t, "quest_flow_start_reaching_quest_states");
        bool del_ref[256]; memset(del_ref, 0, sizeof(del_ref));
        for (uint32_t r = 0; r < t.count; ++r) {
            uint32_t id = tr2_row_id(&t, r);
            if (id >= 256) continue;
            if (quest_id_deleted((uint16_t)id, edits, members, member_count)) {
                del_ref[id] = true; continue;
            }
            if (plan->active && c_cls >= 0) {
                uint32_t len = 0; const uint8_t *p = rb_tr2_cell(&t, c_cls, r, &len);
                if (p && len >= 1 && p[0] >= 1 && p[0] <= plan->old_count && !plan->map[p[0]])
                    del_ref[id] = true;
            }
        }
        BuiltRows rows; memset(&rows, 0, sizeof(rows));
        bool ok = true;
        for (uint32_t r = 0; r < t.count && ok; ++r) {
            uint32_t id = tr2_row_id(&t, r);
            if (id < 256 && del_ref[id]) continue;
            uint32_t old_cls = 0;
            if (c_cls >= 0) {
                uint32_t len = 0; const uint8_t *p = rb_tr2_cell(&t, c_cls, r, &len);
                if (p && len >= 1) old_cls = p[0];
            }
            if (plan->active && old_cls >= 1 && old_cls <= plan->old_count && !plan->map[old_cls]) {
                if (id < 256) del_ref[id] = true;
                continue;
            }
            uint32_t idx = 0;
            if (!built_rows_add(&rows, id, &t, r, &idx)) { ok = false; break; }
            BuiltRow *row = &rows.rows[idx];
            if (plan->has_delete && c_cls >= 0 && row->len[c_cls] >= 1 &&
                old_cls >= 1 && old_cls <= plan->old_count)
                row->cell[c_cls][0] = plan->map[old_cls];
            if ((c_req >= 0 && c_req < (int)rows.fields) && (c_st >= 0 && c_st < (int)rows.fields) &&
                row->len[c_req] && row->len[c_st] &&
                row->len[c_req] == row->len[c_st] && row->len[c_req] <= 6) {
                uint8_t req[6], st[6]; uint32_t n = 0;
                for (uint32_t k = 0; k < row->len[c_req] && k < 6; ++k) {
                    uint32_t qid = row->cell[c_req][k];
                    if (qid && qid < 256 && del_ref[qid]) continue;
                    req[n] = (uint8_t)qid; st[n] = row->cell[c_st][k]; ++n;
                }
                if (n != row->len[c_req]) {
                    uint8_t *nr = malloc(n ? n : 1), *ns = malloc(n ? n : 1);
                    if (!nr || !ns) { free(nr); free(ns); ok = false; break; }
                    if (n) { memcpy(nr, req, n); memcpy(ns, st, n); }
                    free(row->cell[c_req]); free(row->cell[c_st]);
                    row->cell[c_req] = nr; row->len[c_req] = n;
                    row->cell[c_st] = ns; row->len[c_st] = n;
                }
            }
        }
        if (ok && rows.count == 0) {
            snprintf(error, error_cap, "Cannot delete every spawn row"); ok = false;
        }
        uint8_t *out = NULL; size_t out_len = 0;
        if (ok) ok = built_rows_build(&rows, &t, &out, &out_len);
        if (!ok && !error[0]) snprintf(error, error_cap, "Cannot rebuild quest_flow");
        built_rows_free(&rows);
        free(td);
        if (!ok) { free(out); return false; }
        bool patched = patch_table_blob(mod, enc, RB_TAB_QUEST_FLOW, localized, l,
                                        out, out_len, error, error_cap);
        free(out);
        if (!patched) return false;
        *changed = true;
    }
    return true;
}

static uint32_t res_group_count(const RbRes *res, int group)
{
    uint32_t ti = res->shared ? 0 : 0;
    uint32_t base = res->table_off[ti];
    if (base + 0x40 > res->data_start) return 0;
    return rd32g(res->data + base + (uint32_t)group * 8 + 4);
}

static bool patch_group5_words(Buf *mod, const RbEncounter *enc, const char *name,
                               const uint32_t *words, unsigned count,
                               char *error, size_t error_cap)
{
    uint8_t *raw = malloc((size_t)(count ? count : 1) * 4);
    if (!raw) { snprintf(error, error_cap, "Out of memory"); return false; }
    for (unsigned i = 0; i < count; ++i) wr32g(raw + (size_t)i * 4, words[i]);
    if (!buf_pad(mod, 16)) { free(raw); snprintf(error, error_cap, "Out of memory"); return false; }
    uint32_t at = (uint32_t)mod->size;
    if (!buf_append(mod, raw, (size_t)count * 4)) {
        free(raw); snprintf(error, error_cap, "Out of memory"); return false;
    }
    free(raw);
    bool any = false;
    for (int l = 0; l < RB_LOCALES; ++l) {
        RbEntry ee;
        if (!rb_res_find(&enc->res, (uint32_t)l, 5, name, &ee)) continue;
        if (enc->res.shared && l > 0) break;
        rb_res_patch(mod->data, &ee, (12u << 28) | at, count, 0);
        any = true;
    }
    if (!any) { snprintf(error, error_cap, "%s missing from module", name); return false; }
    return true;
}

static bool update_class_resources(RbGame *g, RbEncounter *enc, Buf *mod, const ClassPlan *plan,
                                   DonorSlot *donors, NewModuleEntry **pending_out,
                                   unsigned *pending_count_out, char *error, size_t error_cap,
                                   bool *changed)
{
    unsigned t_model_n = 0, t_smi_n = 0;
    uint32_t *t_model = load_group5_words(g, &enc->res, "EnemyList_tbl", &t_model_n, error, error_cap);
    if (!t_model) return false;
    uint32_t *t_smi = load_group5_words(g, &enc->res, "Smi_tbl", &t_smi_n, error, error_cap);
    if (!t_smi) { free(t_model); return false; }
    if (t_model_n < plan->old_count || t_smi_n < plan->old_count) {
        free(t_model); free(t_smi);
        snprintf(error, error_cap, "Enemy roster tables disagree with en_base classes");
        return false;
    }
    uint32_t *new_model = calloc(plan->new_count ? plan->new_count : 1, sizeof(uint32_t));
    uint32_t *new_smi = calloc(plan->new_count ? plan->new_count : 1, sizeof(uint32_t));
    NewModuleEntry *pending = calloc((size_t)RB_MAX_CLASS_OPS * 2 + 1, sizeof(*pending));
    if (!new_model || !new_smi || !pending) {
        free(t_model); free(t_smi); free(new_model); free(new_smi); free(pending);
        snprintf(error, error_cap, "Out of memory"); return false;
    }
    uint32_t group2_count = res_group_count(&enc->res, 2);
    unsigned add_count = 0;
    bool ok = true;
    for (unsigned old_c = 1; old_c <= plan->old_count && ok; ++old_c) {
        uint32_t dest = plan->map[old_c];
        if (!dest) continue;
        if (plan->action[old_c] == 1) {
            DonorSlot *ds = &donors[old_c];
            if (!load_donor_slot(g, plan->donor_mission[old_c], plan->donor_class[old_c], ds,
                                 error, error_cap)) { ok = false; break; }
            unsigned d_model_n = 0, d_smi_n = 0;
            uint32_t *d_model = load_group5_words(g, &ds->enc.res, "EnemyList_tbl", &d_model_n, error, error_cap);
            uint32_t *d_smi = load_group5_words(g, &ds->enc.res, "Smi_tbl", &d_smi_n, error, error_cap);
            if (!d_model || !d_smi) { free(d_model); free(d_smi); ok = false; break; }
            uint16_t donor_cls = plan->donor_class[old_c];
            if (donor_cls < 1 || donor_cls > d_model_n || donor_cls > d_smi_n) {
                free(d_model); free(d_smi);
                snprintf(error, error_cap, "Donor enemy class %u roster is out of range", donor_cls);
                ok = false; break;
            }
            uint32_t model_slot = d_model[donor_cls - 1];
            uint32_t smi_slot = d_smi[donor_cls - 1];
            free(d_model); free(d_smi);
            RbEntry me, se;
            if (!rb_res_get_entry(&ds->enc.res, 0, 2, model_slot, &me) ||
                !rb_res_get_entry(&ds->enc.res, 0, 2, smi_slot, &se)) {
                snprintf(error, error_cap, "Donor model/Smi resource slot missing"); ok = false; break;
            }
            size_t msz = 0, ssz = 0;
            uint8_t *md = read_module_payload(g, &ds->enc.res, &me, &msz);
            uint8_t *sd = read_module_payload(g, &ds->enc.res, &se, &ssz);
            if (!md || !sd) {
                free(md); free(sd);
                snprintf(error, error_cap, "Cannot read donor model/Smi resource"); ok = false; break;
            }
            NewModuleEntry *em = &pending[add_count];
            em->payload = md; em->size = msz;
            if (!module_entry_names(&ds->enc.res, &me, em->names, &em->name_count)) {
                free(md); free(sd); snprintf(error, error_cap, "Cannot read donor model name"); ok = false; break;
            }
            new_model[dest - 1] = group2_count + add_count;
            ++add_count;
            NewModuleEntry *es = &pending[add_count];
            es->payload = sd; es->size = ssz;
            if (!module_entry_names(&ds->enc.res, &se, es->names, &es->name_count)) {
                free(md); free(sd); snprintf(error, error_cap, "Cannot read donor Smi name"); ok = false; break;
            }
            new_smi[dest - 1] = group2_count + add_count;
            ++add_count;
        } else {
            new_model[dest - 1] = t_model[old_c - 1];
            new_smi[dest - 1] = t_smi[old_c - 1];
        }
    }
    bool arrays_patched = false;
    if (ok) {
        if (!patch_group5_words(mod, enc, "EnemyList_tbl", new_model, plan->new_count, error, error_cap) ||
            !patch_group5_words(mod, enc, "Smi_tbl", new_smi, plan->new_count, error, error_cap)) ok = false;
        else arrays_patched = true;
    }
    (void)arrays_patched;
    free(t_model); free(t_smi); free(new_model); free(new_smi);
    if (!ok) {
        for (unsigned i = 0; i < add_count; ++i) free(pending[i].payload);
        free(pending);
        return false;
    }
    *pending_out = pending;
    *pending_count_out = add_count;
    *changed = true;
    return true;
}

static bool validate_class_roster(RbGame *g, RbEncounter *enc, const ClassPlan *plan,
                                  DonorSlot *donors, char *error, size_t error_cap)
{
    for (unsigned old_c = 1; old_c <= plan->old_count; ++old_c) {
        if (!plan->map[old_c]) continue;
        if (plan->action[old_c] != 1) continue;
        if (!load_donor_slot(g, plan->donor_mission[old_c], plan->donor_class[old_c],
                             &donors[old_c], error, error_cap)) return false;
    }
    char names[13][64];
    for (unsigned dest = 1; dest <= plan->new_count; ++dest) {
        unsigned old_c = 0;
        for (unsigned c = 1; c <= plan->old_count; ++c) if (plan->map[c] == dest) old_c = c;
        const RbTr2 *base = (plan->action[old_c] == 1) ?
            &donors[old_c].enc.tab[RB_TAB_EN_BASE].tr2 : &enc->tab[RB_TAB_EN_BASE].tr2;
        uint32_t class_id = plan->action[old_c] == 1 ? plan->donor_class[old_c] : old_c;
        int row = rb_tr2_row_index(base, class_id);
        if (row < 0) { snprintf(error, error_cap, "Enemy class %u missing", class_id); return false; }
        int col = rb_tr2_column(base, "en_base_name");
        if (col < 0) col = rb_tr2_column(base, "en_base_res_name");
        names[dest][0] = 0;
        if (col >= 0) rb_tr2_text(base, col, (uint32_t)row, names[dest], sizeof(names[dest]));
        for (unsigned prev = 1; prev < dest; ++prev) {
            if (names[prev][0] && !strcmp(names[prev], names[dest])) {
                snprintf(error, error_cap, "Duplicate enemy behavior '%s' in replacement roster",
                         names[dest]);
                return false;
            }
        }
    }
    return true;
}

static bool module_apply_edits(RbGame *g, RbEncounter *enc, Buf *mod, const RbEdit *edits,
                               const unsigned *members, unsigned member_count,
                               char *error, size_t error_cap, bool *changed)
{
    *changed = false;
    error[0] = 0;
    ClassPlan plan;
    if (!build_class_plan(enc, edits, members, member_count, &plan, error, error_cap)) return false;
    bool has_quest_override = false, has_deleted_quests = false, has_display = false;
    for (unsigned mi = 0; mi < member_count; ++mi) {
        const RbEdit *ed = &edits[members[mi]];
        for (unsigned o = 0; o < ed->override_count; ++o)
            if (ed->overrides[o].table == RB_TAB_QUEST_FLOW) has_quest_override = true;
        for (unsigned q = 0; q < 256; ++q)
            if (ed->deleted_quests[q]) { has_deleted_quests = true; break; }
        if (ed->enemy_count) has_display = true;
    }
    DonorSlot *donors = calloc(13, sizeof(*donors));
    NewModuleEntry *pending = NULL;
    unsigned pending_count = 0;
    bool ok = true;
    bool class_table_done[RB_TABLE_COUNT];
    memset(class_table_done, 0, sizeof(class_table_done));
    if (!donors) { snprintf(error, error_cap, "Out of memory"); return false; }
    if (plan.active) {
        if (!validate_class_roster(g, enc, &plan, donors, error, error_cap)) ok = false;
        const int class_tabs[] = { RB_TAB_EN_BASE, RB_TAB_EN_ATK, RB_TAB_EN_DEF,
            RB_TAB_EN_HIT_ATK, RB_TAB_EN_HIT_DEF, RB_TAB_EN_MAT, RB_TAB_EN_ORACLE,
            RB_TAB_EN_TRIG_GROUP, RB_TAB_VIRTUAL_MOTION, RB_TAB_EN_GROUP };
        for (unsigned i = 0; i < sizeof(class_tabs) / sizeof(class_tabs[0]) && ok; ++i) {
            int k = class_tabs[i];
            if (!build_class_table(g, enc, mod, &plan, edits, members, member_count, k,
                                   donors, has_display, error, error_cap, changed)) ok = false;
            class_table_done[k] = true;
        }
        if (ok && !update_class_resources(g, enc, mod, &plan, donors, &pending, &pending_count,
                                          error, error_cap, changed)) ok = false;
        if (ok && plan.has_delete) {
            if (remap_enemy_entry_table(g, enc, mod, &plan, edits, members, member_count,
                                        error, error_cap, changed)) {
                class_table_done[RB_TAB_ENEMY_ENTRY] = true;
            } else if (error[0]) ok = false;
        }
    }
    if (ok && (has_quest_override || has_deleted_quests || plan.has_delete)) {
        if (!apply_quest_flow_edits(g, enc, mod, &plan, edits, members, member_count,
                                    has_quest_override, error, error_cap, changed)) ok = false;
        class_table_done[RB_TAB_QUEST_FLOW] = true;
    }
    for (int k = 0; k < RB_TABLE_COUNT && ok; ++k) {
        if (class_table_done[k]) continue;
        if (!enc->tab[k].present) continue;
        bool has_override = false;
        for (unsigned mi = 0; mi < member_count; ++mi) {
            const RbEdit *ed = &edits[members[mi]];
            for (unsigned o = 0; o < ed->override_count; ++o)
                if (ed->overrides[o].table == k) has_override = true;
        }
        bool table_needs = has_override || (k == RB_TAB_EN_BASE && has_display);
        if (!table_needs) continue;
        char suffix[64];
        snprintf(suffix, sizeof(suffix), "%s.tr2", rb_table_names[k]);
        RbEntry e0;
        if (!rb_res_find_endswith(&enc->res, 0, 2, suffix, &e0)) continue;
        bool localized = table_is_localized(enc, k, suffix, sizeof(suffix));
        int locales = localized ? RB_LOCALES : 1;
        for (int l = 0; l < locales && ok; ++l) {
            RbEntry ee;
            if (!rb_res_find_endswith(&enc->res, localized ? (uint32_t)l : 0, 2, suffix, &ee)) {
                if (localized) {
                    snprintf(error, error_cap, "Localized %s missing in locale %d", rb_table_names[k], l);
                    ok = false;
                }
                continue;
            }
            size_t tsz = 0;
            uint8_t *td = rb_res_read_inline(&enc->res, &ee, &tsz);
            if (!td) { snprintf(error, error_cap, "Cannot read %s", rb_table_names[k]); ok = false; break; }
            if (!apply_overrides_for_table(&td, &tsz, k, edits, members, member_count, error, error_cap)) {
                free(td); ok = false; break;
            }
            if (k == RB_TAB_EN_BASE && has_display &&
                !apply_display_names_to_table(&td, &tsz, l, edits, members, member_count, error, error_cap)) {
                free(td); ok = false; break;
            }
            bool patched = patch_table_blob(mod, enc, k, localized, l, td, tsz, error, error_cap);
            free(td);
            if (!patched) { ok = false; break; }
            *changed = true;
        }
    }
    if (ok) {
        const RbEdit *bgm_edit = NULL;
        for (unsigned mi = 0; mi < member_count; ++mi)
            if (edits[members[mi]].bgm_dirty) bgm_edit = &edits[members[mi]];
        if (bgm_edit) {
            RbEntry be;
            if (!rb_res_find(&enc->res, 0, 5, "FieldBgm_tbl", &be)) {
                snprintf(error, error_cap, "FieldBgm_tbl missing from mission module"); ok = false;
            } else {
                uint8_t words[20];
                for (int i = 0; i < 5; ++i) wr32g(words + i * 4, bgm_edit->bgm[i]);
                if (!buf_pad(mod, 16)) { snprintf(error, error_cap, "Out of memory"); ok = false; }
                else {
                    uint32_t new_at = (uint32_t)mod->size;
                    if (!buf_append(mod, words, sizeof(words))) {
                        snprintf(error, error_cap, "Out of memory"); ok = false;
                    } else if (!rb_res_patch_all(mod->data, &enc->res, 5, "FieldBgm_tbl",
                                                 (12u << 28) | new_at, 5, 0)) {
                        snprintf(error, error_cap, "Cannot patch FieldBgm_tbl"); ok = false;
                    } else *changed = true;
                }
            }
        }
    }
    if (ok && pending_count) {
        if (!module_add_group2_entries(mod, &enc->res, pending, pending_count,
                                       error, error_cap)) ok = false;
        else *changed = true;
    }
    if (pending) {
        for (unsigned i = 0; i < pending_count; ++i) free(pending[i].payload);
        free(pending);
    }
    for (unsigned c = 0; c < 13; ++c)
        if (donors[c].loaded) rb_game_encounter_free(&donors[c].enc);
    free(donors);
    return ok;
}

static void preview_rebuild_class_table(RbEncounter *enc, const ClassPlan *plan, int k)
{
    if (!enc->tab[k].present) return;
    RbTr2 tmpl = enc->tab[k].tr2;
    BuiltRows rows; memset(&rows, 0, sizeof(rows));
    bool ok = true;
    char err[64] = "";
    for (unsigned old_c = 1; old_c <= plan->old_count && ok; ++old_c) {
        uint32_t dest = plan->map[old_c];
        if (!dest) continue;
        ok = extract_class_rows(k, &tmpl, old_c, dest, &rows, NULL, err, sizeof(err));
    }
    uint8_t *out = NULL; size_t out_len = 0;
    if (ok && rows.count) ok = built_rows_build(&rows, &tmpl, &out, &out_len);
    built_rows_free(&rows);
    if (!ok) { free(out); return; }
    free(enc->tab[k].data);
    enc->tab[k].data = out;
    enc->tab[k].size = out_len;
    if (!rb_tr2_parse(out, out_len, &enc->tab[k].tr2)) {
        free(out); enc->tab[k].data = NULL; enc->tab[k].size = 0;
        enc->tab[k].present = false;
    }
}

static void preview_filter_quest_flow(RbEncounter *enc, const RbEdit *edit, const ClassPlan *plan)
{
    if (!enc->tab[RB_TAB_QUEST_FLOW].present) return;
    RbTr2 t = enc->tab[RB_TAB_QUEST_FLOW].tr2;
    int c_cls = rb_tr2_column(&t, "quest_flow_enemy_entry_class_id");
    int c_req = rb_tr2_column(&t, "quest_flow_start_reaching_quest_ids");
    int c_st = rb_tr2_column(&t, "quest_flow_start_reaching_quest_states");
    bool del_ref[256]; memset(del_ref, 0, sizeof(del_ref));
    for (uint32_t r = 0; r < t.count; ++r) {
        uint32_t id = tr2_row_id(&t, r);
        if (id >= 256) continue;
        if (edit->deleted_quests[id]) { del_ref[id] = true; continue; }
        if (plan->active && c_cls >= 0) {
            uint32_t len = 0; const uint8_t *p = rb_tr2_cell(&t, c_cls, r, &len);
            if (p && len >= 1 && p[0] >= 1 && p[0] <= plan->old_count && !plan->map[p[0]])
                del_ref[id] = true;
        }
    }
    BuiltRows rows; memset(&rows, 0, sizeof(rows));
    bool ok = true;
    for (uint32_t r = 0; r < t.count && ok; ++r) {
        uint32_t id = tr2_row_id(&t, r);
        if (id < 256 && del_ref[id]) continue;
        uint32_t old_cls = 0;
        if (c_cls >= 0) {
            uint32_t len = 0; const uint8_t *p = rb_tr2_cell(&t, c_cls, r, &len);
            if (p && len >= 1) old_cls = p[0];
        }
        uint32_t idx = 0;
        if (!built_rows_add(&rows, id, &t, r, &idx)) { ok = false; break; }
        BuiltRow *row = &rows.rows[idx];
        if (plan->has_delete && c_cls >= 0 && row->len[c_cls] >= 1 &&
            old_cls >= 1 && old_cls <= plan->old_count)
            row->cell[c_cls][0] = plan->map[old_cls];
        if (c_req >= 0 && c_st >= 0 && c_req < (int)rows.fields && c_st < (int)rows.fields &&
            row->len[c_req] && row->len[c_req] == row->len[c_st] && row->len[c_req] <= 6) {
            uint8_t req[6], st[6]; uint32_t n = 0;
            for (uint32_t k2 = 0; k2 < row->len[c_req] && k2 < 6; ++k2) {
                uint32_t qid = row->cell[c_req][k2];
                if (qid && qid < 256 && del_ref[qid]) continue;
                req[n] = (uint8_t)qid; st[n] = row->cell[c_st][k2]; ++n;
            }
            if (n != row->len[c_req]) {
                uint8_t *nr = malloc(n ? n : 1), *ns = malloc(n ? n : 1);
                if (!nr || !ns) { free(nr); free(ns); ok = false; break; }
                if (n) { memcpy(nr, req, n); memcpy(ns, st, n); }
                free(row->cell[c_req]); free(row->cell[c_st]);
                row->cell[c_req] = nr; row->len[c_req] = n;
                row->cell[c_st] = ns; row->len[c_st] = n;
            }
        }
    }
    uint8_t *out = NULL; size_t out_len = 0;
    uint32_t kept = rows.count;
    if (ok && kept) ok = built_rows_build(&rows, &t, &out, &out_len);
    built_rows_free(&rows);
    if (!ok || !kept || !out) { free(out); return; }
    free(enc->tab[RB_TAB_QUEST_FLOW].data);
    enc->tab[RB_TAB_QUEST_FLOW].data = out;
    enc->tab[RB_TAB_QUEST_FLOW].size = out_len;
    if (!rb_tr2_parse(out, out_len, &enc->tab[RB_TAB_QUEST_FLOW].tr2)) {
        free(out); enc->tab[RB_TAB_QUEST_FLOW].data = NULL; enc->tab[RB_TAB_QUEST_FLOW].size = 0;
        enc->tab[RB_TAB_QUEST_FLOW].present = false;
    }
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
    ClassPlan plan;
    char perr[64] = "";
    memset(&plan, 0, sizeof(plan));
    if (enc->tab[RB_TAB_EN_BASE].present) {
        uint32_t count = enc->tab[RB_TAB_EN_BASE].tr2.count;
        if (count <= RB_MAX_ENEMIES) {
            plan.old_count = (uint8_t)count;
            for (unsigned c = 1; c <= count; ++c) plan.map[c] = (uint8_t)c;
            if (!class_plan_add_edit(&plan, edit, count, perr, sizeof(perr)))
                memset(&plan, 0, sizeof(plan));
            else if (!class_plan_finish(&plan, count, perr, sizeof(perr)))
                memset(&plan, 0, sizeof(plan));
        }
    }
    if (plan.active && plan.has_delete) {
        const int class_tabs[] = { RB_TAB_EN_BASE, RB_TAB_EN_ATK, RB_TAB_EN_DEF,
            RB_TAB_EN_HIT_ATK, RB_TAB_EN_HIT_DEF, RB_TAB_EN_MAT, RB_TAB_EN_ORACLE,
            RB_TAB_EN_TRIG_GROUP, RB_TAB_VIRTUAL_MOTION, RB_TAB_EN_GROUP };
        for (unsigned i = 0; i < sizeof(class_tabs) / sizeof(class_tabs[0]); ++i)
            preview_rebuild_class_table(enc, &plan, class_tabs[i]);
    }
    bool any_del = false;
    for (unsigned q = 0; q < 256; ++q) if (edit->deleted_quests[q]) any_del = true;
    if (any_del || (plan.active && plan.has_delete))
        preview_filter_quest_flow(enc, edit, &plan);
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

static bool rb_game_build_impl(RbGame *g, const RbEdit *edits, unsigned edit_count,
                               char *message, size_t message_cap)
{
    if (!g->opened) { snprintf(message, message_cap, "Game files not opened."); return false; }
    if (build_cancel_requested()) { snprintf(message, message_cap, "Build cancelled; previous output kept."); return false; }
    build_report("Planning saved drafts...", 0, 1, true);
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
    unsigned progress_done = 0, progress_total = 4;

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
        bool has_quest_del = false;
        for (unsigned q = 0; q < 256; ++q) if (edits[ei].deleted_quests[q]) has_quest_del = true;
        if (!edits[ei].override_count && !edits[ei].enemy_count &&
            !edits[ei].class_op_count && !edits[ei].bgm_dirty && !has_quest_del) continue;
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

    progress_total = 3 + (kst_changed ? 1u : 0u) + clone_count + stock_count + (clone_count ? 1u : 0u);
    if (progress_total < 4) progress_total = 4;
    build_report("Preparing staged resource output...", 0, progress_total, true);
    if (build_cancel_requested()) { snprintf(message, message_cap, "Build cancelled; previous output kept."); goto done; }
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
        build_report("Rebuilding localized mission.kst tables...", progress_done, progress_total, true);
        if (build_cancel_requested()) { snprintf(message, message_cap, "Build cancelled; previous output kept."); goto done; }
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

    if (kst_changed) ++progress_done;

    /* 2a. Build isolated custom module archives for clones with new identifiers. */
    for (unsigned ci = 0; ci < clone_count; ++ci) {
        char phase[160];
        snprintf(phase, sizeof(phase), "Building custom module %u/%u...", ci + 1, clone_count);
        build_report(phase, progress_done, progress_total, true);
        if (build_cancel_requested()) { snprintf(message, message_cap, "Build cancelled; previous output kept."); goto done; }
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
        if (!module_apply_edits(g, enc_work, &mod, edits, &member, 1, err, sizeof(err), &changed)) {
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
        ++progress_done;
    }

    /* 2b. Rebuild module archives for stock mission enemy/encounter edits. */
    for (unsigned si = 0; si < stock_count; ++si) {
        char phase[160];
        snprintf(phase, sizeof(phase), "Building stock module %u/%u...", si + 1, stock_count);
        build_report(phase, progress_done, progress_total, true);
        if (build_cancel_requested()) { snprintf(message, message_cap, "Build cancelled; previous output kept."); goto done; }
        if (!encounter_load_slot(g, stocks[si].slot, 0, enc_work, err, sizeof(err))) {
            snprintf(message, message_cap, "%s", err); goto done;
        }
        Buf mod = {0};
        if (!buf_append(&mod, enc_work->module_buf, enc_work->module_size)) {
            rb_game_encounter_free(enc_work); snprintf(message, message_cap, "Out of memory"); goto done;
        }
        bool changed = false;
        if (!module_apply_edits(g, enc_work, &mod, edits, stocks[si].members, stocks[si].member_count,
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
        ++progress_done;
    }

    /* 2b-2. Patch the unused mission-order category label (source_code_text
     * row 1096, "Category 6") to "Custom Missions" in all three locales. */
    if (clone_count) {
        build_report("Updating Custom Missions category label...", progress_done, progress_total, true);
        if (build_cancel_requested()) { snprintf(message, message_cap, "Build cancelled; previous output kept."); goto done; }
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

    if (clone_count) ++progress_done;
    /* 2c. Extend MissionModuleID_tbl and point clone KST rows at the new entries. */
    if (clone_count) {
        build_report("Updating MissionModuleID_tbl...", progress_done, progress_total, true);
        if (build_cancel_requested()) { snprintf(message, message_cap, "Build cancelled; previous output kept."); goto done; }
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
    build_report("Publishing verified patch.rdp and system_update.res...", progress_total, progress_total, false);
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

bool rb_game_build_ex(RbGame *g, const RbEdit *edits, unsigned edit_count,
                      const RbBuildHooks *hooks, char *message, size_t message_cap)
{
    memset(&active_build_hooks, 0, sizeof(active_build_hooks));
    if (hooks) active_build_hooks = *hooks;
    bool ok = rb_game_build_impl(g, edits, edit_count, message, message_cap);
    memset(&active_build_hooks, 0, sizeof(active_build_hooks));
    return ok;
}

bool rb_game_build(RbGame *g, const RbEdit *edits, unsigned edit_count,
                   char *message, size_t message_cap)
{
    return rb_game_build_ex(g, edits, edit_count, NULL, message, message_cap);
}
