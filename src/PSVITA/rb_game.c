#define _FILE_OFFSET_BITS 64
#include "rb_game.h"
#include "game_data.h"
#include "log.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* Vita newlib's stdio off_t is 32-bit while package.rdp is >2 GiB.  Random
 * resource reads therefore use SceUID descriptors with 64-bit SceOff. */
#ifdef __vita__
#include <psp2/io/fcntl.h>
#endif
#define RB_FSEEK64 fseeko
#define RB_FTELL64 ftello

#ifndef PATCH_NEXT
#define PATCH_NEXT PATCH_OUTPUT_DIR "/patch.rdp.next"
#define SYSTEM_NEXT PATCH_OUTPUT_DIR "/system_update.res.next"
#define PATCH_PREV PATCH_OUTPUT_DIR "/patch.rdp.prev"
#define SYSTEM_PREV PATCH_OUTPUT_DIR "/system_update.res.prev"
#endif

static bool read_file_range(RbGame *g, uint32_t tag, uint64_t offset, void *buf, size_t size)
{
#ifdef __vita__
    int fd = tag == 4 ? g->package_fd : tag == 6 ? g->patch_fd : -1;
    if (fd >= 0) {
        if (sceIoLseek(fd, (SceOff)offset, SCE_SEEK_SET) != (SceOff)offset) return false;
        size_t done = 0;
        while (done < size) {
            unsigned part = (unsigned)(size - done > 0x100000 ? 0x100000 : size - done);
            SceSSize n = sceIoRead(fd, (uint8_t *)buf + done, part);
            if (n <= 0) return false;
            done += (size_t)n;
        }
        return true;
    }
#endif
    FILE *f = tag == 4 ? g->package : tag == 6 ? g->patch : NULL;
    if (!f) return false;
    if (fseeko(f, (off_t)offset, SEEK_SET)) return false;
    return fread(buf, 1, size, f) == size;
}

typedef struct { uint8_t *data; size_t size, cap; } Buf;
static RbLoadProgressFn load_progress_fn;
static void *load_progress_user;
void rb_game_set_load_progress(RbLoadProgressFn fn, void *user) { load_progress_fn = fn; load_progress_user = user; }
static void report_load(const char *phase, unsigned current, unsigned total)
{
    if (load_progress_fn) load_progress_fn(load_progress_user, phase, current, total);
}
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
    if (RB_FSEEK64(f, 0, SEEK_END)) return false;
    off_t end = RB_FTELL64(f);
    if (end < 0 || end > 64 * 1024 * 1024) return false;
    if (RB_FSEEK64(f, 0, SEEK_SET)) return false;
    uint8_t *data = malloc((size_t)end ? (size_t)end : 1);
    if (!data) return false;
    if (fread(data, 1, (size_t)end, f) != (size_t)end) { free(data); return false; }
    *out = data; *out_size = (size_t)end;
    return true;
}
static uint8_t *read_entry_bytes(RbGame *g, const RbEntry *e, size_t *out_size)
{
    uint32_t tag = e->location >> 28;
    if (tag != 4 && tag != 6) return NULL;
    uint64_t offset = (uint64_t)(e->location & 0x0FFFFFFFu) * 2048u;
    size_t size = e->group == 5 ? (size_t)e->units * 4u :
                  (e->units ? e->units : e->expanded);
    if (!size || size > 32 * 1024 * 1024) return NULL;
    uint8_t *data = malloc(size);
    if (!data) return NULL;
    if (!read_file_range(g, tag, offset, data, size)) { free(data); return NULL; }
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
static uint16_t rd16g(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static uint32_t rd32g(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void wr32g(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void wr16g(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static uint8_t *read_res_payload(RbGame *g, const RbRes *res, const RbEntry *e, size_t *out_size);
static uint8_t *read_module_table(RbGame *g, size_t *out_size, char *error, size_t error_cap)
{
    RbEntry e;
    if (!rb_res_find(&g->game_res, 0, 5, "MissionModuleID_tbl", &e)) {
        snprintf(error, error_cap, "MissionModuleID_tbl missing from god_game.res");
        return NULL;
    }
    size_t sz = 0;
    uint8_t *data = read_res_payload(g, &g->game_res, &e, &sz);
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
    uint8_t *buf = read_entry_bytes(g, &me, out_size);
    if (!buf) {
        snprintf(error, error_cap, "Cannot read module slot %u archive", slot);
        return false;
    }
    /* A few module slots (e.g. 561_Training_friar_NormalRank01.res) are
     * master-linked patch envelopes whose payload lives in package.rdp.
     * Editing such a partial envelope and appending inline selector-C
     * entries would make the loader resolve those offsets through the
     * original master, so detach a private full copy of the master module
     * before preview/build edits. */
    if (*out_size >= 0x20 && !memcmp(buf, "Pres", 4)) {
        uint32_t link_loc = rd32g(buf + 0x14), link_size = rd32g(buf + 0x18);
        uint32_t mtag = link_loc >> 28;
        if (link_loc && link_size && (mtag == 4 || mtag == 6)) {
            uint8_t *full = malloc(link_size);
            if (!full) { free(buf); snprintf(error, error_cap, "Out of memory"); return false; }
            uint64_t at = (uint64_t)(link_loc & 0x0FFFFFFFu) * 2048u;
            if (!read_file_range(g, mtag, at, full, link_size) ||
                link_size < 0x20 || memcmp(full, "Pres", 4)) {
                free(full); free(buf);
                snprintf(error, error_cap, "Cannot read master module archive for slot %u", slot);
                return false;
            }
            free(buf);
            buf = full;
            *out_size = link_size;
            log_write("Detached master-linked module slot %u (%u bytes standalone)", slot, (unsigned)link_size);
        }
    }
    *out_buf = buf;
    return true;
}
static bool load_child_entry(RbGame *g, const RbRes *parent, const char *label, int group,
                             uint8_t **out_buf, size_t *out_size);
bool rb_game_open(RbGame *g, char *error, size_t error_cap)
{
    memset(g, 0, sizeof(*g));
    g->package_fd = -1; g->patch_fd = -1;
    report_load("Mounting game data...", 0, 8);
    if (!game_data_mount(error, (unsigned)error_cap)) return false;
    char package_path[512] = "", patch_path[512] = "";
    if (!game_data_open_read("package.rdp", &g->package, package_path, sizeof(package_path)) ||
        !game_data_open_read("patch.rdp", &g->patch, patch_path, sizeof(patch_path))) {
        snprintf(error, error_cap, "Cannot open package.rdp/patch.rdp from installed PCSE00789");
        rb_game_close(g); return false;
    }
#ifdef __vita__
    if (package_path[0]) g->package_fd = sceIoOpen(package_path, SCE_O_RDONLY, 0);
    if (patch_path[0]) g->patch_fd = sceIoOpen(patch_path, SCE_O_RDONLY, 0);
#endif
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
    report_load("Opening god_menu.res...", 1, 8);
    if (!load_child_entry(g, &g->sys_res, "god_menu.res", 0, &g->menu_buf, &g->menu_size) ||
        !rb_res_parse(g->menu_buf, g->menu_size, &g->menu_res)) {
        snprintf(error, error_cap, "Cannot follow active PCSE00789 resource chain (god_menu.res)");
        rb_game_close(g); return false;
    }
    report_load("Opening god_game.res...", 3, 8);
    if (!load_child_entry(g, &g->menu_res, "god_game.res", 0, &g->game_buf, &g->game_size) ||
        !rb_res_parse(g->game_buf, g->game_size, &g->game_res)) {
        snprintf(error, error_cap, "Cannot follow active PCSE00789 resource chain (god_game.res)");
        rb_game_close(g); return false;
    }
    report_load("Opening god_g999_Base.res...", 5, 8);
    if (!load_child_entry(g, &g->game_res, "god_g999_Base.res", 0, &g->base_buf, &g->base_size) ||
        !rb_res_parse(g->base_buf, g->base_size, &g->base_res)) {
        snprintf(error, error_cap, "Cannot follow active PCSE00789 resource chain (god_g999_Base.res)");
        rb_game_close(g); return false;
    }
    report_load("Opening default_db.res...", 7, 8);
    if (!load_child_entry(g, &g->base_res, "default_db.res", 4, &g->db_buf, &g->db_size) ||
        !rb_res_parse(g->db_buf, g->db_size, &g->db_res)) {
        snprintf(error, error_cap, "Cannot follow active PCSE00789 resource chain");
        rb_game_close(g); return false;
    }
    report_load("Game resources ready", 8, 8);
    g->opened = true;
    log_write("Game chain opened: menu=%u game=%u base=%u db=%u bytes",
              (unsigned)g->menu_size, (unsigned)g->game_size, (unsigned)g->base_size, (unsigned)g->db_size);
    return true;
}
void rb_game_close(RbGame *g)
{
    if (!g) return;
    free(g->sys_buf); free(g->menu_buf); free(g->game_buf); free(g->base_buf); free(g->db_buf);
#ifdef __vita__
    if (g->package_fd >= 0) sceIoClose(g->package_fd);
    if (g->patch_fd >= 0) sceIoClose(g->patch_fd);
#endif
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
    int model_col = -1;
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
            model_col = rb_tr2_column(&out->tr2[0], "en_base_res_name");
            if (internal_col < 0) internal_col = model_col;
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
            if (model_col >= 0) rb_tr2_text(&out->tr2[0], model_col, r, out->model[r], 64);
            else snprintf(out->model[r], 64, "%s", out->internal[r]);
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
/* geometry_volume.gmvl stores null-separated ASCII names after a binary
 * header. The last header byte can be printable (for example 'F' or 'E'),
 * so naive printable-run tokenizing prefixes junk onto the first volume.
 * Normalize to the two stock name families used by mission entry volumes. */
static const char *volume_name_start(const char *token)
{
    const char *fix = strstr(token, "FIX_Enemy_Entry_");
    if (fix) return fix;
    for (const char *p = token; (p = strstr(p, "EP")) != NULL; ++p) {
        const char *d = p + 2;
        while (*d >= '0' && *d <= '9') ++d;
        if (d > p + 2 && !strncmp(d, "_Enemy_Entry_", 13)) return p;
    }
    return NULL;
}

static bool volume_token_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static void parse_entry_point_names(const uint8_t *data, size_t size, RbEncounter *out)
{
    out->entry_point_count = 0;
    out->entry_points_present = false;
    if (!data || !size) return;
    size_t i = 0;
    while (i < size) {
        while (i < size && volume_token_space(data[i])) ++i;
        if (i >= size || data[i] == 0) break;
        size_t start = i;
        while (i < size && data[i] != 0 && !volume_token_space(data[i])) ++i;
        size_t len = i - start;
        if (!len || len >= RB_SPAWN_NAME || out->entry_point_count >= RB_SPAWN_POINTS) {
            out->entry_point_count = 0;
            memset(out->entry_points, 0, sizeof(out->entry_points));
            return;
        }
        memcpy(out->entry_points[out->entry_point_count], data + start, len);
        out->entry_points[out->entry_point_count][len] = 0;
        ++out->entry_point_count;
    }
    out->entry_points_present = out->entry_point_count > 0;
}

static bool encounter_load_slot(RbGame *g, uint32_t slot, uint16_t mission_id, RbEncounter *out,
                                char *error, size_t error_cap)
{
    memset(out, 0, sizeof(*out));
    report_load("Loading mission module...", 0, 1);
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
        int model = rb_tr2_column(t, "en_base_res_name");
        out->class_count = t->count < RB_MAX_ENEMIES ? t->count : RB_MAX_ENEMIES;
        for (unsigned r = 0; r < out->class_count; ++r) {
            if (disp >= 0) rb_tr2_text(t, disp, r, out->class_display[r], 64);
            if (name >= 0) rb_tr2_text(t, name, r, out->class_internal[r], 64);
            if (model >= 0) rb_tr2_text(t, model, r, out->class_model[r], 64);
            else snprintf(out->class_model[r], 64, "%s", out->class_internal[r]);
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
                    const char *name = token[0] ? volume_name_start(token) : NULL;
                    if (name) {
                        bool dup = false;
                        for (unsigned v = 0; v < out->volume_count; ++v)
                            if (!strcmp(out->volumes[v], name)) dup = true;
                        if (!dup && out->volume_count < 48 && strlen(name) < 64)
                            snprintf(out->volumes[out->volume_count++], 64, "%s", name);
                    }
                }
            }
            free(vdata);
        }
    }
    RbEntry pte;
    if (rb_res_find(&out->res, 0, 5, "Parameter_tbl", &pte)) {
        size_t psz = 0;
        uint8_t *pdata = rb_res_read_inline(&out->res, &pte, &psz);
        if (pdata && psz >= 8) {
            uint32_t divisor = rd32g(pdata + 4);
            if (divisor && divisor <= 16 && 48u % divisor == 0)
                out->reserve_points = 48u / divisor;
        }
        free(pdata);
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
    RbEntry sve;
    if (rb_res_find(&out->res, 0, 6, "StartVolumeName_str", &sve)) {
        size_t ssz = 0;
        uint8_t *sdata = rb_res_read_inline(&out->res, &sve, &ssz);
        if (sdata) {
            parse_entry_point_names(sdata, ssz, out);
            free(sdata);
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

typedef struct {
    uint8_t *payload;
    size_t size;
    char names[3][64];
    unsigned name_count;
} NewModuleEntry;

/* Read a resource entry, resolving inline selectors that live in the linked
 * master envelope (a patch Pres envelope only stores directory tables). */
static uint8_t *read_res_payload(RbGame *g, const RbRes *res, const RbEntry *e, size_t *out_size)
{
    uint32_t tag = e->location >> 28;
    if (tag == 11 || tag == 12 || tag == 13) {
        uint32_t rel = e->location & 0x0FFFFFFFu;
        size_t stored = e->group == 5 ? (size_t)e->units * 4u :
                        (e->units ? e->units : e->expanded);
        if ((uint64_t)rel + stored <= res->size)
            return rb_res_read_inline(res, e, out_size);
        if (!res->link_loc) return NULL;
        uint32_t mtag = res->link_loc >> 28;
        if (mtag != 6 && mtag != 4) return NULL;
        uint64_t at = (uint64_t)(res->link_loc & 0x0FFFFFFFu) * 2048u + rel;
        if (rel + stored > res->link_size) return NULL;
        uint8_t *raw = malloc(stored ? stored : 1);
        if (!raw) return NULL;
        if (!read_file_range(g, mtag, at, raw, stored)) {
            free(raw); return NULL;
        }
        if (rb_blz4_is(raw, stored)) {
            uint8_t *dec = rb_blz4_decode(raw, stored, e->expanded);
            free(raw);
            if (!dec) return NULL;
            if (out_size) *out_size = e->expanded;
            return dec;
        }
        if (out_size) *out_size = stored;
        return raw;
    }
    return read_entry_bytes(g, e, out_size);
}

static bool load_child_entry(RbGame *g, const RbRes *parent, const char *label, int group,
                             uint8_t **out_buf, size_t *out_size)
{
    RbEntry e;
    if (!rb_res_find(parent, 0, group, label, &e)) return false;
    uint8_t *buf = read_res_payload(g, parent, &e, out_size);
    if (!buf) return false;
    *out_buf = buf;
    return true;
}
static uint8_t *read_module_payload(RbGame *g, const RbRes *res, const RbEntry *e, size_t *out_size)
{
    return read_res_payload(g, res, e, out_size);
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
    if (header_size < 0x18 || header_size > old_data_start) {
        snprintf(error, error_cap, "Invalid module header size"); return false;
    }
    Buf nb = {0};
    if (!buf_append(&nb, old, header_size)) { snprintf(error, error_cap, "Out of memory"); return false; }
    const unsigned max_inline = 8192;
    uint32_t *inline_toc = malloc(max_inline * sizeof(uint32_t));
    uint32_t *inline_loc = malloc(max_inline * sizeof(uint32_t));
    uint32_t *pre_toc = malloc(max_inline * sizeof(uint32_t));
    uint32_t *pre_rel = malloc(max_inline * sizeof(uint32_t));
    uint32_t *pre_size = malloc(max_inline * sizeof(uint32_t));
    uint32_t *pre_tag = malloc(max_inline * sizeof(uint32_t));
    uint32_t *new_toc = calloc((size_t)add_count * res->stored_tables, sizeof(uint32_t));
    if (!inline_toc || !inline_loc || !pre_toc || !pre_rel || !pre_size || !pre_tag || !new_toc) {
        free(inline_toc); free(inline_loc); free(pre_toc); free(pre_rel);
        free(pre_size); free(pre_tag); free(new_toc); free(nb.data);
        snprintf(error, error_cap, "Out of memory"); return false;
    }
    unsigned inline_count = 0, pre_count = 0;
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
                uint32_t names_at = 0;
                if (parts) {
                    names_at = (uint32_t)nb.size;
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
                }
                if (!ok) break;
                uint32_t toc_new = dir_new[g] + slot * 32;
                memcpy(nb.data + toc_new, otoc, 32);
                wr32g(nb.data + toc_new + 8, names_at);
                (void)expanded;
                uint32_t tag = loc >> 28;
                if (tag == 11 || tag == 12 || tag == 13) {
                    uint32_t rel = loc & 0x0FFFFFFFu;
                    size_t stored = g == 5 ? (size_t)units * 4u : (size_t)units;
                    if (rel < old_data_start) {
                        /* Pres modules store group-5/6 inline payloads inside
                         * the old directory region (before data_start), often
                         * interleaved with TOC/name data.  The directory must
                         * be rebuilt, so relocate every such payload slice
                         * instead of leaving its old relative offset dangling
                         * in the rewritten directory (otherwise Parameter_tbl,
                         * FieldBgm_tbl, EventScript_tbl, ScriptTr2Field_str
                         * and similar tables become corrupt). */
                        if (pre_count >= max_inline || rel + stored > old_size) { ok = false; break; }
                        pre_toc[pre_count] = toc_new;
                        pre_rel[pre_count] = rel;
                        pre_size[pre_count] = (uint32_t)stored;
                        pre_tag[pre_count] = tag;
                        ++pre_count;
                    } else if (inline_count < max_inline) {
                        inline_toc[inline_count] = toc_new;
                        inline_loc[inline_count] = loc;
                        ++inline_count;
                    }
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
        /* Relocate payload slices that lived inside the old directory region. */
        for (unsigned i = 0; i < pre_count && ok; ++i) {
            if (!buf_pad(&nb, 16)) { ok = false; break; }
            uint32_t at = (uint32_t)nb.size;
            if (!buf_append(&nb, old + pre_rel[i], pre_size[i])) { ok = false; break; }
            wr32g(nb.data + pre_toc[i], (pre_tag[i] << 28) | (at & 0x0FFFFFFFu));
        }
        if (ok) {
            /* Old payload area (everything at/after old_data_start) follows. */
            uint32_t old_payload_new_at = (uint32_t)nb.size;
            if (!buf_append(&nb, old + old_data_start, payload_len)) ok = false;
            if (ok) {
                int64_t delta = (int64_t)old_payload_new_at - (int64_t)old_data_start;
                for (unsigned i = 0; i < inline_count; ++i) {
                    uint32_t loc = inline_loc[i];
                    uint32_t rel = loc & 0x0FFFFFFFu;
                    uint32_t new_rel = (uint32_t)((int64_t)rel + delta);
                    wr32g(nb.data + inline_toc[i], (loc & 0xF0000000u) | (new_rel & 0x0FFFFFFFu));
                }
            }
        }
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
    free(inline_toc); free(inline_loc); free(pre_toc); free(pre_rel);
    free(pre_size); free(pre_tag); free(new_toc);
    if (!ok) { free(nb.data); snprintf(error, error_cap, "Cannot extend mission module directory"); return false; }
    free(mod->data);
    mod->data = nb.data; mod->size = nb.size; mod->cap = nb.cap;
    return true;
}

typedef struct {
    uint32_t toc_new, old_rel, extra_off;
    uint8_t tag, in_extra;
} RepackGroup2Loc;

typedef struct {
    uint32_t group, slot;
    char label[160];
} RepackNameOverride;

/* The engine loader copies only the selected locale's directory-table region
 * (header + one table described at 0x20/0x24) into memory.  Group-5 word
 * tables and group-6 strings are inline selector-C/D payloads that must live
 * inside that same table region; group-2 local bodies live in the payload
 * region after data_start and are loaded on demand from file offsets.
 * Earlier editing helpers append replacement group-5 blobs to the end of the
 * module (past data_start), which makes the loader compute pointers outside
 * its allocated directory buffer.  Repack every modified module so inline
 * group-5/6 payloads sit inside each locale table region again and all local
 * group-2 offsets remain valid after the payload shift. */
static bool module_repack_inline(Buf *mod, const RbRes *res,
                                 const RepackNameOverride *name_ov, unsigned name_ov_n,
                                 char *error, size_t error_cap)
{
    if (!mod || !res || !mod->data || res->size > mod->size) {
        snprintf(error, error_cap, "Invalid module for inline repack"); return false;
    }
    const uint8_t *old = mod->data;
    size_t old_size = mod->size;
    uint32_t old_data_start = res->data_start;
    if (old_data_start > old_size) {
        snprintf(error, error_cap, "Invalid module directory bounds"); return false;
    }
    uint32_t tables = res->shared ? 1u : res->stored_tables;
    if (tables < 1 || tables > 6) {
        snprintf(error, error_cap, "Unsupported module table count"); return false;
    }
    uint32_t header_size = res->shared ? 0x20u : res->table_off[0];
    if (header_size < 0x20 || header_size > old_data_start ||
        (res->shared ? 0 : 0x20u + tables * 8u > header_size)) {
        snprintf(error, error_cap, "Invalid module header size"); return false;
    }
    Buf nb = {0}, extra = {0};
    RepackGroup2Loc *g2 = NULL;
    size_t g2_n = 0, g2_cap = 0;
    bool ok = true;
    if (!buf_append(&nb, old, header_size)) { ok = false; }
    for (uint32_t li = 0; li < tables && ok; ++li) {
        uint32_t tab_off_old = res->table_off[li];
        uint32_t tab_off_new = (uint32_t)nb.size;
        uint8_t zeros64[64]; memset(zeros64, 0, sizeof(zeros64));
        if (!buf_append(&nb, zeros64, 64)) { ok = false; break; }
        uint32_t dir_old[8] = {0}, count_old[8] = {0}, dir_new[8] = {0};
        for (int g = 0; g < 8; ++g) {
            if (tab_off_old + (uint32_t)(g + 1) * 8u > old_data_start) { ok = false; break; }
            dir_old[g] = rd32g(old + tab_off_old + (uint32_t)g * 8);
            count_old[g] = rd32g(old + tab_off_old + (uint32_t)g * 8 + 4);
            dir_new[g] = (uint32_t)nb.size;
            size_t bytes = (size_t)count_old[g] * 32u;
            if (bytes && !buf_reserve(&nb, bytes)) { ok = false; break; }
            if (bytes) { memset(nb.data + nb.size, 0, bytes); nb.size += bytes; }
        }
        if (!ok) break;
        for (int g = 0; g < 8 && ok; ++g) {
            for (uint32_t slot = 0; slot < count_old[g] && ok; ++slot) {
                uint64_t toco = (uint64_t)dir_old[g] + (uint64_t)slot * 32u;
                if (toco + 32 > old_data_start) { ok = false; break; }
                const uint8_t *otoc = old + toco;
                uint32_t loc = rd32g(otoc);
                uint32_t units = rd32g(otoc + 4);
                uint32_t names_ptr = rd32g(otoc + 8);
                uint32_t parts = rd32g(otoc + 12);
                if (parts > 16) { ok = false; break; }
                const RepackNameOverride *nov = NULL;
                for (unsigned oi = 0; oi < name_ov_n; ++oi)
                    if (name_ov[oi].group == (uint32_t)g && name_ov[oi].slot == slot) {
                        nov = &name_ov[oi];
                        break;
                    }
                uint32_t new_parts = parts;
                uint32_t names_at = 0;
                if (nov) {
                    char temp[160];
                    snprintf(temp, sizeof(temp), "%s", nov->label);
                    char *part_str[4] = {0};
                    unsigned np = 0;
                    char *p = temp;
                    while (np < 4) {
                        part_str[np++] = p;
                        char *dot = strchr(p, '.');
                        if (!dot) break;
                        *dot = 0;
                        p = dot + 1;
                    }
                    new_parts = np;
                    names_at = (uint32_t)nb.size;
                    uint8_t name_zeros[16]; memset(name_zeros, 0, sizeof(name_zeros));
                    if (!buf_append(&nb, name_zeros, np * 4u)) { ok = false; break; }
                    for (unsigned k = 0; k < np && ok; ++k) {
                        size_t len = strlen(part_str[k]);
                        uint32_t str_at = (uint32_t)nb.size;
                        if (!buf_append(&nb, part_str[k], len + 1)) { ok = false; break; }
                        wr32g(nb.data + names_at + k * 4u, str_at);
                    }
                } else if (parts) {
                    if (names_ptr + parts * 4u > old_data_start) { ok = false; break; }
                    names_at = (uint32_t)nb.size;
                    uint8_t name_zeros[64]; memset(name_zeros, 0, sizeof(name_zeros));
                    if (!buf_append(&nb, name_zeros, parts * 4u)) { ok = false; break; }
                    for (uint32_t k = 0; k < parts && ok; ++k) {
                        uint32_t ptr = rd32g(old + names_ptr + k * 4u);
                        if (ptr >= old_data_start) { ok = false; break; }
                        size_t len = 0;
                        while (ptr + len < old_data_start && old[ptr + len]) ++len;
                        if (ptr + len >= old_data_start) { ok = false; break; }
                        uint32_t str_at = (uint32_t)nb.size;
                        if (!buf_append(&nb, old + ptr, len + 1)) { ok = false; break; }
                        wr32g(nb.data + names_at + k * 4u, str_at);
                    }
                }
                if (!ok) break;
                uint32_t toc_new = dir_new[g] + slot * 32u;
                memcpy(nb.data + toc_new, otoc, 32);
                wr32g(nb.data + toc_new + 8, names_at);
                wr32g(nb.data + toc_new + 12, new_parts);
                uint32_t tag = loc >> 28;
                bool inline_payload = (tag == 11 || tag == 12 || tag == 13);
                if (!inline_payload) continue;
                uint32_t rel = loc & 0x0FFFFFFFu;
                size_t stored = g == 5 ? (size_t)units * 4u : (size_t)units;
                if (rel > old_size || stored > old_size - rel) { ok = false; break; }
                if (g == 2) {
                    /* Group-2 local bodies belong in the payload area. */
                    if (g2_n == g2_cap) {
                        size_t ncap = g2_cap ? g2_cap * 2 : 64;
                        RepackGroup2Loc *ng = realloc(g2, ncap * sizeof(*ng));
                        if (!ng) { ok = false; break; }
                        g2 = ng; g2_cap = ncap;
                    }
                    RepackGroup2Loc *r = &g2[g2_n];
                    memset(r, 0, sizeof(*r));
                    r->toc_new = toc_new; r->old_rel = rel; r->tag = (uint8_t)tag;
                    if (rel < old_data_start) {
                        r->extra_off = (uint32_t)extra.size;
                        if (!buf_append(&extra, old + rel, stored)) { ok = false; break; }
                        r->in_extra = 1;
                    }
                    ++g2_n;
                } else if (g == 5 || g == 6) {
                    /* Group-5/6 inline tables must remain in the directory region. */
                    if (!buf_pad(&nb, 16)) { ok = false; break; }
                    uint32_t at = (uint32_t)nb.size;
                    if (!buf_append(&nb, old + rel, stored)) { ok = false; break; }
                    if (!buf_pad(&nb, 16)) { ok = false; break; }
                    wr32g(nb.data + toc_new, (tag << 28) | (at & 0x0FFFFFFFu));
                } else {
                    snprintf(error, error_cap, "Unexpected inline resource in group %d", g);
                    ok = false; break;
                }
            }
        }
        if (!ok) break;
        if (!buf_pad(&nb, 16)) { ok = false; break; }
        uint32_t tab_size_new = (uint32_t)nb.size - tab_off_new;
        for (int g = 0; g < 8; ++g) {
            wr32g(nb.data + tab_off_new + (uint32_t)g * 8u, dir_new[g]);
            wr32g(nb.data + tab_off_new + (uint32_t)g * 8u + 4u, count_old[g]);
        }
        if (!res->shared) {
            wr32g(nb.data + 0x20 + li * 8u, tab_off_new);
            wr32g(nb.data + 0x20 + li * 8u + 4u, tab_size_new);
        }
    }
    if (ok && !buf_pad(&nb, 16)) ok = false;
    uint32_t new_data_start = (uint32_t)nb.size;
    if (ok) {
        wr32g(nb.data + 0x10, new_data_start);
        if (!buf_append(&nb, extra.data, extra.size)) ok = false;
        uint32_t old_payload_new_at = (uint32_t)nb.size;
        if (ok && old_size > old_data_start &&
            !buf_append(&nb, old + old_data_start, old_size - old_data_start)) ok = false;
        int64_t delta = (int64_t)old_payload_new_at - (int64_t)old_data_start;
        for (size_t i = 0; i < g2_n && ok; ++i) {
            RepackGroup2Loc *r = &g2[i];
            uint32_t new_rel;
            if (r->in_extra) {
                new_rel = new_data_start + r->extra_off;
            } else {
                new_rel = (uint32_t)((int64_t)r->old_rel + delta);
            }
            wr32g(nb.data + r->toc_new, ((uint32_t)r->tag << 28) | (new_rel & 0x0FFFFFFFu));
        }
    }
    free(extra.data); free(g2);
    if (!ok) { free(nb.data); snprintf(error, error_cap, "Cannot repack module inline data"); return false; }
    free(mod->data);
    mod->data = nb.data; mod->size = nb.size; mod->cap = nb.cap;
    return true;
}

static bool module_finalize_inline(Buf *mod, char *error, size_t error_cap)
{
    RbRes fresh;
    if (!rb_res_parse(mod->data, mod->size, &fresh)) {
        snprintf(error, error_cap, "Cannot parse module for inline repack");
        return false;
    }
    return module_repack_inline(mod, &fresh, NULL, 0, error, error_cap);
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

static bool built_rows_add_values(BuiltRows *b, uint32_t id, uint32_t fields,
                                  const uint8_t *const *cells, const uint32_t *lens)
{
    if (!b->fields) b->fields = fields;
    if (b->fields != fields) return false;
    if (b->count == b->cap) {
        uint32_t cap = b->cap ? b->cap * 2 : 16;
        BuiltRow *rows = realloc(b->rows, (size_t)cap * sizeof(*rows));
        if (!rows) return false;
        b->rows = rows; b->cap = cap;
    }
    BuiltRow *row = &b->rows[b->count];
    memset(row, 0, sizeof(*row));
    row->id = id;
    for (uint32_t c = 0; c < fields; ++c) {
        uint32_t len = lens ? lens[c] : 0;
        row->len[c] = len;
        if (len) {
            row->cell[c] = malloc(len);
            if (!row->cell[c]) {
                for (uint32_t k = 0; k < c; ++k) free(row->cell[k]);
                return false;
            }
            if (cells && cells[c]) memcpy(row->cell[c], cells[c], len);
            else memset(row->cell[c], 0, len);
        }
    }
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

static const char *const quest_col_names[20] = {
    "quest_flow_start_elapse_time", "quest_flow_start_condition",
    "quest_flow_start_reaching_quest_ids", "quest_flow_start_reaching_quest_states",
    "quest_flow_climax_elapse_time", "quest_flow_climax_condition",
    "quest_flow_climax_enemy_vitality", "quest_flow_end_elapse_time",
    "quest_flow_end_condition", "quest_flow_end_enemy_defeat_number",
    "quest_flow_end_enemy_defeat_family_id", "quest_flow_enemy_entry_delay",
    "quest_flow_enemy_entry_class_id", "quest_flow_enemy_entry_number",
    "quest_flow_enemy_entry_volume", "quest_flow_is_mission_goal",
    "quest_flow_enemy_entry_is_reserve", "quest_flow_is_no_entry_notice",
    "quest_flow_release_reserve", "quest_flow_enemy_entry_state"
};

static bool built_row_set(BuiltRow *row, int col, const void *data, uint32_t len)
{
    if (!row || col < 0 || col >= RB_TR2_MAX_COLUMNS) return false;
    uint8_t *copy = NULL;
    if (len) {
        copy = malloc(len);
        if (!copy) return false;
        memcpy(copy, data, len);
    }
    free(row->cell[col]);
    row->cell[col] = copy;
    row->len[col] = len;
    return true;
}

static bool built_row_set_num(BuiltRow *row, const RbTr2 *t, int col, uint64_t value, unsigned width)
{
    if (col < 0 || col >= (int)t->fields) return true;
    uint8_t bytes[4] = {(uint8_t)value, (uint8_t)(value >> 8),
                        (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
    return built_row_set(row, col, bytes, width);
}

static bool built_rows_add_quest(BuiltRows *rows, const RbTr2 *t, uint32_t id,
                                 const RbQuestRowDef *q, const uint8_t *prereq_ids,
                                 const uint8_t *prereq_states, uint32_t prereq_count,
                                 char *error, size_t error_cap)
{
    if (!rows || !t || !q) {
        snprintf(error, error_cap, "Cannot add quest row without a table template"); return false;
    }
    if (prereq_count > 6) { snprintf(error, error_cap, "Quest prerequisites exceed six"); return false; }
    uint32_t idx = 0;
    if (t->count) {
        if (!built_rows_add(rows, id, t, 0, &idx)) {
            snprintf(error, error_cap, "Cannot allocate quest row"); return false;
        }
    } else {
        idx = rows->count;
        if (!built_rows_add_values(rows, id, t->fields, NULL, NULL)) {
            snprintf(error, error_cap, "Cannot allocate quest row"); return false;
        }
    }
    BuiltRow *row = &rows->rows[idx];
    int c;
    #define QCOL(i) rb_tr2_column(t, quest_col_names[i])
    bool ok = true;
    c = QCOL(0);
    ok = ok && built_row_set_num(row, t, c, q->start_time, c >= 0 ? t->col[c].width : 4);
    c = QCOL(1); ok = ok && built_row_set_num(row, t, c, q->start_cond, c >= 0 ? t->col[c].width : 2);
    c = QCOL(2); ok = ok && built_row_set(row, c, prereq_ids, prereq_count);
    c = QCOL(3); ok = ok && built_row_set(row, c, prereq_states, prereq_count);
    c = QCOL(4); ok = ok && built_row_set_num(row, t, c, q->climax_time, c >= 0 ? t->col[c].width : 4);
    c = QCOL(5); ok = ok && built_row_set_num(row, t, c, q->climax_cond, c >= 0 ? t->col[c].width : 2);
    c = QCOL(6); ok = ok && built_row_set_num(row, t, c, q->climax_vitality, c >= 0 ? t->col[c].width : 1);
    c = QCOL(7); ok = ok && built_row_set_num(row, t, c, q->end_time, c >= 0 ? t->col[c].width : 4);
    c = QCOL(8); ok = ok && built_row_set_num(row, t, c, q->end_cond, c >= 0 ? t->col[c].width : 2);
    c = QCOL(9); ok = ok && built_row_set_num(row, t, c, q->defeat_number, c >= 0 ? t->col[c].width : 1);
    c = QCOL(10); ok = ok && built_row_set_num(row, t, c, q->defeat_family, c >= 0 ? t->col[c].width : 1);
    c = QCOL(11); ok = ok && built_row_set_num(row, t, c, q->delay, c >= 0 ? t->col[c].width : 1);
    c = QCOL(12); ok = ok && built_row_set_num(row, t, c, q->class_id, c >= 0 ? t->col[c].width : 1);
    c = QCOL(13); ok = ok && built_row_set_num(row, t, c, q->number, c >= 0 ? t->col[c].width : 1);
    c = QCOL(14); ok = ok && built_row_set(row, c, q->volume, (uint32_t)strlen(q->volume) + 1);
    c = QCOL(15); ok = ok && built_row_set_num(row, t, c, q->goal, c >= 0 ? t->col[c].width : 1);
    c = QCOL(16); ok = ok && built_row_set_num(row, t, c, q->reserve, c >= 0 ? t->col[c].width : 1);
    c = QCOL(17); ok = ok && built_row_set_num(row, t, c, q->no_notice, c >= 0 ? t->col[c].width : 1);
    c = QCOL(18); ok = ok && built_row_set_num(row, t, c, q->release, c >= 0 ? t->col[c].width : 1);
    c = QCOL(19); ok = ok && built_row_set_num(row, t, c, q->state, c >= 0 ? t->col[c].width : 1);
    #undef QCOL
    if (!ok) { snprintf(error, error_cap, "Cannot build quest row cells"); return false; }
    return true;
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
                                      unsigned member_count, int locale,
                                      uint16_t donor_mission, uint16_t donor_class,
                                      char *error, size_t error_cap)
{
    for (unsigned mi = 0; mi < member_count; ++mi) {
        const RbEdit *ed = &edits[members[mi]];
        bool any = false;
        for (unsigned o = 0; o < ed->override_count; ++o) {
            const RbOverride *ov = &ed->overrides[o];
            if (ov->table == k && ov->donor_mission == donor_mission &&
                ov->donor_class == donor_class) { any = true; break; }
        }
        if (!any) continue;
        if (!rb_tr2_apply_overrides(td, tsz, k, ed->overrides, ed->override_count,
                                    locale, donor_mission, donor_class, error, error_cap)) return false;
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
    uint32_t ids_pos = 64 + t.fields * 20 + 4;
    for (uint32_t r = 0; r < t.count; ++r) {
        rb_tr2_text(&t, disp_col, r, names[r], sizeof(names[r]));
        uint32_t rid = rd32g(t.data + ids_pos + r * 4);
        bool explicit_override = false;
        for (unsigned mi = 0; mi < member_count && !explicit_override; ++mi) {
            const RbEdit *ed = &edits[members[mi]];
            for (unsigned o = 0; o < ed->override_count; ++o) {
                const RbOverride *ov = &ed->overrides[o];
                if (ov->donor_mission == 0 && ov->table == RB_TAB_EN_BASE && ov->row == rid &&
                    ov->column == disp_col && (ov->locale == 0xFF || ov->locale == locale))
                    explicit_override = true;
            }
        }
        if (!explicit_override) {
            for (unsigned mi = 0; mi < member_count; ++mi) {
                const RbEdit *ed = &edits[members[mi]];
                if (ed->enemy_count && r < ed->enemy_count)
                    snprintf(names[r], sizeof(names[r]), "%s", ed->enemy[r][locale]);
            }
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
    uint8_t kind;            /* 0 = original target class, 1 = donor module class */
    uint8_t old_class;       /* original target class ID for kind 0 */
    uint8_t target_old;      /* replaced/deleted target class ID for kind 1/0 */
    uint16_t donor_mission;
    uint16_t donor_class;
} ClassDest;

typedef struct {
    uint8_t active;
    uint8_t has_delete;
    uint8_t old_count;
    uint8_t new_count;
    uint8_t map[13];         /* old class -> new destination (0 deleted) */
    uint8_t action[13];      /* 1 replace, 2 delete */
    uint16_t donor_mission[13];
    uint16_t donor_class[13];
    ClassDest dest[13];      /* index dest-1 */
    ClassDest adds[13];
    uint8_t add_count;
} ClassPlan;

static bool class_plan_add_edit(ClassPlan *plan, const RbEdit *ed, uint32_t count,
                               char *error, size_t error_cap)
{
    for (unsigned i = 0; i < ed->class_op_count && i < RB_MAX_CLASS_OPS; ++i) {
        const RbClassOp *op = &ed->class_ops[i];
        if (!op->action) continue;
        if (op->action > 3) {
            snprintf(error, error_cap, "Invalid enemy class operation"); return false;
        }
        if (op->action == 3) {
            if (!op->donor_mission || !op->donor_class || plan->add_count >= 12) {
                snprintf(error, error_cap, "Enemy addition donor is missing or class list full"); return false;
            }
            ClassDest *d = &plan->adds[plan->add_count++];
            memset(d, 0, sizeof(*d));
            d->kind = 1; d->target_old = 0;
            d->donor_mission = op->donor_mission; d->donor_class = op->donor_class;
            plan->active = 1;
            continue;
        }
        if (!op->target || op->target > count) {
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
    if (!plan->active) { plan->new_count = (uint8_t)count; return true; }
    unsigned dest = 0;
    for (unsigned c = 1; c <= count; ++c) {
        if (plan->action[c] == 2) { plan->map[c] = 0; continue; }
        if (dest >= 12) {
            snprintf(error, error_cap, "Enemy class list exceeds %u entries", (unsigned)RB_MAX_ENEMIES);
            return false;
        }
        ClassDest *d = &plan->dest[dest];
        memset(d, 0, sizeof(*d));
        d->target_old = (uint8_t)c;
        if (plan->action[c] == 1) {
            d->kind = 1; d->old_class = 0;
            d->donor_mission = plan->donor_mission[c];
            d->donor_class = plan->donor_class[c];
        } else {
            d->kind = 0; d->old_class = (uint8_t)c;
        }
        ++dest;
        plan->map[c] = (uint8_t)dest;
    }
    for (unsigned a = 0; a < plan->add_count; ++a) {
        if (dest >= 12) {
            snprintf(error, error_cap, "Enemy class list exceeds %u entries", (unsigned)RB_MAX_ENEMIES);
            return false;
        }
        plan->dest[dest++] = plan->adds[a];
    }
    if (!dest) {
        snprintf(error, error_cap, "Cannot delete every enemy class"); return false;
    }
    plan->new_count = (uint8_t)dest;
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
    char suffix[64];
    snprintf(suffix, sizeof(suffix), "%s.tr2", rb_table_names[k]);
    /* Snapshot every affected locale TOC entry before appending: mod->data
     * may be reallocated, and a localized table must update exactly its own
     * language TOC while a shared/global table updates all three TOCs. */
    RbEntry entries[RB_LOCALES]; bool present[RB_LOCALES];
    memset(entries, 0, sizeof(entries)); memset(present, 0, sizeof(present));
    for (int l = 0; l < RB_LOCALES; ++l) {
        if (localized && l != locale) continue;
        if (rb_res_find_endswith(&enc->res, (uint32_t)l, 2, suffix, &entries[l])) {
            present[l] = true;
            if (enc->res.shared && l > 0) break;
        } else if (localized) {
            snprintf(error, error_cap, "Localized %s missing in locale %d", rb_table_names[k], l);
            return false;
        }
    }
    size_t blob_len = 0;
    uint8_t *blob = rb_blz4_encode(td, tsz, &blob_len);
    if (!blob) { snprintf(error, error_cap, "Cannot compress %s", rb_table_names[k]); return false; }
    if (!buf_pad(mod, 16)) { free(blob); snprintf(error, error_cap, "Out of memory"); return false; }
    uint32_t new_at = (uint32_t)mod->size;
    if (!buf_append(mod, blob, blob_len)) {
        free(blob); snprintf(error, error_cap, "Out of memory"); return false;
    }
    free(blob);
    for (int l = 0; l < RB_LOCALES; ++l) {
        if (!present[l]) continue;
        rb_res_patch(mod->data, &entries[l], (12u << 28) | new_at,
                     (uint32_t)blob_len, (uint32_t)tsz);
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
        if (!apply_overrides_for_table(&td, &tsz, k, edits, members, member_count,
                                       localized ? l : 0, 0, 0, error, error_cap)) {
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
        for (unsigned i = 0; i < plan->new_count && ok; ++i) {
            const ClassDest *d = &plan->dest[i];
            uint32_t dest = i + 1;
            if (d->kind == 1) {
                DonorSlot *ds = &donors[i];
                if (!load_donor_slot(g, d->donor_mission, d->donor_class, ds,
                                     error, error_cap)) { ok = false; break; }
                RbEntry de;
                size_t dsz = 0;
                uint8_t *dd = load_class_table(g, &ds->enc, k, localized ? l : 0, &de, &dsz);
                if (!dd) {
                    snprintf(error, error_cap, "Donor %s missing from enemy module", rb_table_names[k]);
                    ok = false; break;
                }
                if (!apply_overrides_for_table(&dd, &dsz, k, edits, members, member_count,
                                               localized ? l : 0, d->donor_mission, d->donor_class,
                                               error, error_cap)) {
                    free(dd); ok = false; break;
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
                ok = extract_class_rows(k, &dt, d->donor_class, dest, &rows, g, error, error_cap);
                free(dd);
            } else {
                ok = extract_class_rows(k, &tmpl, d->old_class, dest, &rows, g, error, error_cap);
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
                                       member_count, localized ? l : 0, 0, 0,
                                       error, error_cap)) { free(td); return false; }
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

static bool quest_class_explicit(uint32_t row_id, const RbEdit *edits, const unsigned *members,
                                 unsigned member_count)
{
    for (unsigned mi = 0; mi < member_count; ++mi) {
        const RbEdit *ed = &edits[members[mi]];
        for (unsigned o = 0; o < ed->override_count; ++o) {
            const RbOverride *ov = &ed->overrides[o];
            if (ov->table == RB_TAB_QUEST_FLOW && ov->row == row_id && ov->column == 12 &&
                ov->offset == 0 && ov->size == 1) return true;
        }
    }
    return false;
}

static bool preview_quest_class_explicit(const RbEdit *edit, uint32_t row_id)
{
    if (!edit) return false;
    for (unsigned i = 0; i < edit->override_count && i < RB_MAX_OVERRIDES; ++i) {
        const RbOverride *ov = &edit->overrides[i];
        if (ov->table == RB_TAB_QUEST_FLOW && ov->row == row_id && ov->column == 12 &&
            ov->offset == 0 && ov->size == 1) return true;
    }
    return false;
}

static bool quest_value_in(unsigned v, const unsigned *choices, unsigned n)
{
    for (unsigned i = 0; i < n; ++i) if (choices[i] == v) return true;
    return false;
}

static bool validate_quest_override(const RbEncounter *enc, const RbTr2 *tmpl,
                                    const RbEdit *ed, const RbOverride *o,
                                    unsigned new_class_count, char *error, size_t error_cap)
{
    if (o->table != RB_TAB_QUEST_FLOW) return true;
    if (o->column == RB_QUEST_ADD_COLUMN) {
        RbQuestRowDef q;
        if (o->offset != 0 || !o->row || o->row > 255 ||
            !rb_quest_row_decode(o->value, o->size, &q) || q.id != o->row) {
            snprintf(error, error_cap, "Invalid synthetic added quest row Q%u", o->row);
            return false;
        }
        return true;
    }
    if (o->column == 2 || o->column == 3) {
        if (o->offset != 0 || o->size < 1 || o->size > 6) {
            snprintf(error, error_cap, "Quest prerequisite arrays must be 1..6 bytes");
            return false;
        }
        return true;
    }
    if (o->column == 14) {
        if (o->offset != 0 || o->size < 1 || o->size > RB_OVERRIDE_BYTES ||
            o->value[o->size - 1] != 0 || memchr(o->value, 0, o->size - 1)) {
            snprintf(error, error_cap, "Invalid spawn volume string override"); return false;
        }
        for (unsigned i = 0; i + 1 < o->size; ++i)
            if (o->value[i] < 0x20 || o->value[i] >= 0x7f) {
                snprintf(error, error_cap, "Spawn volume must be printable ASCII"); return false;
            }
        if (enc->volume_count) {
            bool found = false;
            for (unsigned v = 0; v < enc->volume_count; ++v)
                if (!strcmp((const char *)o->value, enc->volumes[v])) { found = true; break; }
            if (!found) {
                snprintf(error, error_cap, "Spawn volume '%s' does not exist in this field's geometry_volume.gmvl",
                         (const char *)o->value);
                return false;
            }
        }
        return true;
    }
    if (o->column >= tmpl->fields) {
        snprintf(error, error_cap, "Quest override column out of range"); return false;
    }
    uint32_t width = tmpl->col[o->column].width;
    if (!width || o->size != width || o->offset != 0) {
        snprintf(error, error_cap, "Quest override for %s must be a complete scalar value",
                 tmpl->col[o->column].name);
        return false;
    }
    uint32_t v = 0;
    for (unsigned i = 0; i < width; ++i) v |= (uint32_t)o->value[i] << (8 * i);
    const char *name = tmpl->col[o->column].name;
    uint32_t max_ticks = (ed->time ? ed->time : 5999u) * 30u;
    static const unsigned start_cond[] = {0,1,2,4,6};
    static const unsigned climax_cond[] = {0,1,2,4,6};
    static const unsigned end_cond[] = {1,2,4,8};
    if (!strcmp(name, "quest_flow_start_elapse_time") ||
        !strcmp(name, "quest_flow_climax_elapse_time") ||
        !strcmp(name, "quest_flow_end_elapse_time")) {
        if (v > max_ticks) {
            snprintf(error, error_cap, "%s exceeds mission timer", name); return false;
        }
    } else if (!strcmp(name, "quest_flow_start_condition")) {
        if (!quest_value_in(v, start_cond, 5)) goto bad_choice;
    } else if (!strcmp(name, "quest_flow_climax_condition")) {
        if (!quest_value_in(v, climax_cond, 5)) goto bad_choice;
    } else if (!strcmp(name, "quest_flow_end_condition")) {
        if (!quest_value_in(v, end_cond, 4)) goto bad_choice;
    } else if (!strcmp(name, "quest_flow_enemy_entry_delay")) {
        if (v < 1 || v > 6) { snprintf(error, error_cap, "Entry delay must be 1..6"); return false; }
    } else if (!strcmp(name, "quest_flow_enemy_entry_class_id")) {
        if (v < 1 || v > new_class_count) {
            snprintf(error, error_cap, "Spawn class %u is outside the mission roster", v); return false;
        }
    } else if (!strcmp(name, "quest_flow_enemy_entry_number")) {
        if (v > 16) { snprintf(error, error_cap, "Spawn count must be 0..16"); return false; }
    } else if (!strcmp(name, "quest_flow_is_mission_goal") ||
               !strcmp(name, "quest_flow_enemy_entry_is_reserve") ||
               !strcmp(name, "quest_flow_is_no_entry_notice")) {
        if (v > 1) { snprintf(error, error_cap, "%s must be 0 or 1", name); return false; }
    } else if (!strcmp(name, "quest_flow_climax_enemy_vitality")) {
        if (v > 100) { snprintf(error, error_cap, "Climax vitality threshold must be 0..100"); return false; }
    } else if (!strcmp(name, "quest_flow_release_reserve")) {
        if (v > 16) { snprintf(error, error_cap, "Reserve release must be 0..16"); return false; }
    } else if (!strcmp(name, "quest_flow_enemy_entry_state")) {
        if (v > 2) { snprintf(error, error_cap, "Spawn state must be 0..2"); return false; }
    } else if (!strcmp(name, "quest_flow_end_enemy_defeat_number")) {
        if (v > 127) { snprintf(error, error_cap, "Defeat count must be 0..127"); return false; }
    } else if (!strcmp(name, "quest_flow_end_enemy_defeat_family_id")) {
        if (v > 255) { snprintf(error, error_cap, "Family ID out of range"); return false; }
    }
    return true;
bad_choice:
    snprintf(error, error_cap, "Unsupported choice %u for %s", v, name);
    return false;
}

static void class_entry_info(const RbEncounter *enc, const ClassPlan *plan, DonorSlot *donors,
                             uint8_t limits[13], uint8_t families[13], unsigned count)
{
    memset(limits, 0, 13); memset(families, 0, 13);
    const RbTr2 *eb = enc->tab[RB_TAB_EN_BASE].present ? &enc->tab[RB_TAB_EN_BASE].tr2 : NULL;
    for (unsigned i = 0; i < count && i < 13; ++i) {
        const RbTr2 *base = NULL; uint32_t cls = 0;
        if (plan->active) {
            const ClassDest *d = &plan->dest[i];
            if (d->kind == 1 && donors) {
                base = donors[i].enc.tab[RB_TAB_EN_BASE].present ? &donors[i].enc.tab[RB_TAB_EN_BASE].tr2 : NULL;
                cls = d->donor_class;
            } else if (d->kind == 0) {
                base = eb; cls = d->old_class;
            }
        } else if (eb) {
            base = eb; cls = (uint32_t)(i + 1);
        }
        uint8_t limit = 0, family = 0;
        if (base) {
            int row = rb_tr2_row_index(base, cls);
            if (row >= 0) {
                int cl = rb_tr2_column(base, "en_base_entry_limit");
                int cf = rb_tr2_column(base, "en_base_family_id");
                uint32_t len = 0; const uint8_t *p;
                if (cl >= 0) { p = rb_tr2_cell(base, cl, (uint32_t)row, &len); if (p && len) limit = p[0]; }
                if (cf >= 0) { p = rb_tr2_cell(base, cf, (uint32_t)row, &len); if (p && len) family = p[0]; }
            }
        }
        limits[i] = limit; families[i] = family;
    }
}

static bool built_row_get_num(const BuiltRow *row, int col, uint32_t width, uint32_t *out)
{
    if (!row || col < 0 || col >= RB_TR2_MAX_COLUMNS || row->len[col] < width) return false;
    uint32_t v = 0;
    for (uint32_t i = 0; i < width; ++i) v |= (uint32_t)row->cell[col][i] << (8 * i);
    *out = v;
    return true;
}

static bool quest_row_has_id(const BuiltRows *rows, uint32_t id)
{
    for (uint32_t i = 0; i < rows->count; ++i) if (rows->rows[i].id == id) return true;
    return false;
}

static bool apply_quest_flow_edits(RbGame *g, RbEncounter *enc, Buf *mod, const ClassPlan *plan,
                                   DonorSlot *donors,
                                   const RbEdit *edits, const unsigned *members, unsigned member_count,
                                   bool has_override, char *error, size_t error_cap, bool *changed)
{
    if (!enc->tab[RB_TAB_QUEST_FLOW].present) return true;
    if (has_override && enc->tab[RB_TAB_QUEST_FLOW].present) {
        const RbTr2 *tmpl = &enc->tab[RB_TAB_QUEST_FLOW].tr2;
        for (unsigned mi = 0; mi < member_count; ++mi) {
            const RbEdit *ed = &edits[members[mi]];
            for (unsigned o = 0; o < ed->override_count; ++o) {
                const RbOverride *ov = &ed->overrides[o];
                if (ov->table != RB_TAB_QUEST_FLOW) continue;
                if (!validate_quest_override(enc, tmpl, ed, ov, plan->new_count, error, error_cap))
                    return false;
            }
        }
    }
    char suffix[64];
    bool localized = table_is_localized(enc, RB_TAB_QUEST_FLOW, suffix, sizeof(suffix));
    int locales = localized ? RB_LOCALES : 1;
    unsigned class_count = plan->new_count ? plan->new_count : plan->old_count;
    uint8_t class_limits[13], class_families[13];
    class_entry_info(enc, plan, donors, class_limits, class_families, class_count);
    unsigned reserve_points = enc->reserve_points;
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
                                       member_count, localized ? l : 0, 0, 0,
                                       error, error_cap)) { free(td); return false; }
        RbTr2 t;
        if (!rb_tr2_parse(td, tsz, &t)) {
            free(td); snprintf(error, error_cap, "Cannot parse quest_flow"); return false;
        }
        int qc[20];
        for (int qi = 0; qi < 20; ++qi) qc[qi] = rb_tr2_column(&t, quest_col_names[qi]);
        int c_cls = qc[12], c_req = qc[2], c_st = qc[3];
        bool del_ref[256]; memset(del_ref, 0, sizeof(del_ref));
        for (uint32_t r = 0; r < t.count; ++r) {
            uint32_t id = tr2_row_id(&t, r);
            if (id >= 256) continue;
            if (quest_id_deleted((uint16_t)id, edits, members, member_count)) {
                del_ref[id] = true; continue;
            }
            if (plan->active && c_cls >= 0 && !quest_class_explicit(id, edits, members, member_count)) {
                uint32_t len = 0; const uint8_t *p = rb_tr2_cell(&t, c_cls, r, &len);
                if (p && len >= 1 && p[0] >= 1 && p[0] <= plan->old_count && !plan->map[p[0]])
                    del_ref[id] = true;
            }
        }
        /* Decode synthetic added rows from all member drafts. */
        RbQuestRowDef adds[RB_MAX_QUEST_ADDS];
        uint32_t add_ids[RB_MAX_QUEST_ADDS];
        unsigned add_n = 0;
        for (unsigned mi = 0; mi < member_count; ++mi) {
            const RbEdit *ed = &edits[members[mi]];
            for (unsigned oi = 0; oi < ed->override_count && oi < RB_MAX_OVERRIDES; ++oi) {
                const RbOverride *ov = &ed->overrides[oi];
                if (ov->table != RB_TAB_QUEST_FLOW || ov->column != RB_QUEST_ADD_COLUMN ||
                    ov->donor_mission || ov->donor_class) continue;
                uint32_t id = ov->row;
                if (!id || id > 255) {
                    snprintf(error, error_cap, "Added quest row ID %u is outside 1..255", id);
                    free(td); return false;
                }
                if (rb_tr2_row_index(&t, id) >= 0) {
                    snprintf(error, error_cap, "Added quest Q%u collides with an existing row", id);
                    free(td); return false;
                }
                bool dup = false;
                for (unsigned ai = 0; ai < add_n; ++ai) if (add_ids[ai] == id) dup = true;
                if (dup) continue;
                if (add_n >= RB_MAX_QUEST_ADDS) {
                    snprintf(error, error_cap, "Too many added quest rows"); free(td); return false;
                }
                RbQuestRowDef q;
                if (!rb_quest_row_decode(ov->value, ov->size, &q) || q.id != id) {
                    snprintf(error, error_cap, "Invalid added quest row Q%u", id); free(td); return false;
                }
                adds[add_n] = q; add_ids[add_n++] = id;
            }
        }
        for (unsigned a = 0; a < add_n; ++a)
            for (unsigned b = a + 1; b < add_n; ++b)
                if (add_ids[b] < add_ids[a]) {
                    uint32_t ti = add_ids[a]; add_ids[a] = add_ids[b]; add_ids[b] = ti;
                    RbQuestRowDef tq = adds[a]; adds[a] = adds[b]; adds[b] = tq;
                }
        /* Build final ID map, preserving stock IDs unless rows were removed. */
        uint8_t id_map[256]; memset(id_map, 0, sizeof(id_map));
        bool any_del = false;
        for (uint32_t r = 0; r < t.count; ++r) {
            uint32_t id = tr2_row_id(&t, r);
            if (id < 256 && del_ref[id]) any_del = true;
        }
        unsigned next_id = 1;
        if (any_del) {
            for (uint32_t r = 0; r < t.count; ++r) {
                uint32_t id = tr2_row_id(&t, r);
                if (id < 256 && del_ref[id]) continue;
                if (next_id > 255) { snprintf(error, error_cap, "Too many quest rows"); free(td); return false; }
                if (id < 256) id_map[id] = (uint8_t)next_id;
                ++next_id;
            }
            for (unsigned a = 0; a < add_n; ++a) {
                if (next_id > 255) { snprintf(error, error_cap, "Too many quest rows"); free(td); return false; }
                id_map[add_ids[a]] = (uint8_t)next_id++;
            }
        } else {
            for (uint32_t r = 0; r < t.count; ++r) {
                uint32_t id = tr2_row_id(&t, r);
                if (id < 256) id_map[id] = (uint8_t)id;
            }
            for (unsigned a = 0; a < add_n; ++a) id_map[add_ids[a]] = (uint8_t)add_ids[a];
        }
        bool row_overridden[256], row_added[256];
        uint32_t row_ov_cols[256];
        memset(row_overridden, 0, sizeof(row_overridden));
        memset(row_added, 0, sizeof(row_added));
        memset(row_ov_cols, 0, sizeof(row_ov_cols));
        for (unsigned mi = 0; mi < member_count; ++mi) {
            const RbEdit *ed = &edits[members[mi]];
            for (unsigned oi = 0; oi < ed->override_count && oi < RB_MAX_OVERRIDES; ++oi) {
                const RbOverride *ov = &ed->overrides[oi];
                if (ov->table != RB_TAB_QUEST_FLOW || ov->donor_mission || ov->donor_class) continue;
                if (ov->column == RB_QUEST_ADD_COLUMN) continue;
                if (ov->row < 256) {
                    uint32_t mapped = id_map[ov->row];
                    if (mapped) {
                        row_overridden[mapped] = true;
                        if (ov->column < 20) row_ov_cols[mapped] |= 1u << ov->column;
                    }
                }
            }
        }
        for (unsigned a = 0; a < add_n; ++a) {
            uint32_t mapped = id_map[add_ids[a]];
            if (mapped) row_added[mapped] = true;
        }
        BuiltRows rows; memset(&rows, 0, sizeof(rows));
        bool ok = true;
        unsigned goal_count = 0, spawn_count = 0;
        for (uint32_t r = 0; r < t.count && ok; ++r) {
            uint32_t id = tr2_row_id(&t, r);
            if (id < 256 && del_ref[id]) continue;
            uint32_t old_cls = 0;
            if (c_cls >= 0) {
                uint32_t len = 0; const uint8_t *p = rb_tr2_cell(&t, c_cls, r, &len);
                if (p && len >= 1) old_cls = p[0];
            }
            bool explicit_cls = quest_class_explicit(id, edits, members, member_count);
            if (plan->active && !explicit_cls && old_cls >= 1 && old_cls <= plan->old_count &&
                !plan->map[old_cls]) { ok = false; snprintf(error, error_cap, "Quest row references a deleted class"); break; }
            uint32_t new_id = any_del ? (id < 256 ? id_map[id] : 0) : id;
            if (!new_id) { ok = false; snprintf(error, error_cap, "Quest row ID out of range"); break; }
            uint32_t idx = 0;
            if (!built_rows_add(&rows, new_id, &t, r, &idx)) { ok = false; break; }
            BuiltRow *row = &rows.rows[idx];
            if (plan->has_delete && c_cls >= 0 && row->len[c_cls] >= 1 &&
                !explicit_cls && old_cls >= 1 && old_cls <= plan->old_count)
                row->cell[c_cls][0] = plan->map[old_cls];
            if ((c_req >= 0 && c_req < (int)rows.fields) && (c_st >= 0 && c_st < (int)rows.fields) &&
                row->len[c_req] && row->len[c_st] &&
                row->len[c_req] == row->len[c_st] && row->len[c_req] <= 6) {
                uint8_t req[6], st[6]; uint32_t n = 0;
                for (uint32_t k = 0; k < row->len[c_req] && k < 6; ++k) {
                    uint32_t qid = row->cell[c_req][k];
                    if (!qid) continue;
                    if (qid >= 256) continue;
                    if (del_ref[qid] || !id_map[qid]) continue;
                    qid = id_map[qid];
                    if (qid == new_id) continue;
                    req[n] = (uint8_t)qid; st[n] = row->cell[c_st][k]; ++n;
                }
                if (n != row->len[c_req] || any_del) {
                    if (!built_row_set(row, c_req, req, n) || !built_row_set(row, c_st, st, n)) { ok = false; break; }
                }
            }
        }
        /* Append synthetic added rows. */
        for (unsigned a = 0; a < add_n && ok; ++a) {
            const RbQuestRowDef *q = &adds[a];
            uint32_t new_id = id_map[add_ids[a]];
            if (!new_id) { ok = false; snprintf(error, error_cap, "Added quest row has no destination ID"); break; }
            uint8_t req[6], st[6]; uint32_t n = 0;
            for (unsigned k = 0; k < q->prereq_count && k < 6; ++k) {
                uint32_t qid = q->prereq_ids[k];
                if (!qid) continue;
                if (qid >= 256) {
                    ok = false;
                    snprintf(error, error_cap, "Added quest Q%u has invalid prerequisite Q%u", add_ids[a], qid);
                    break;
                }
                if (del_ref[qid]) continue;
                if (!id_map[qid]) {
                    ok = false;
                    snprintf(error, error_cap, "Added quest Q%u references missing prerequisite Q%u", add_ids[a], qid);
                    break;
                }
                uint32_t mapped = id_map[qid];
                if (mapped == new_id) continue;
                req[n] = (uint8_t)mapped; st[n] = q->prereq_states[k]; ++n;
            }
            if (!ok) break;
            if (!built_rows_add_quest(&rows, &t, new_id, q, req, st, n, error, error_cap)) { ok = false; break; }
        }
        /* Validate final rows (including added rows and modified inherited rows). */
        if (ok) {
            for (uint32_t ri = 0; ri < rows.count && ok; ++ri) {
                BuiltRow *row = &rows.rows[ri];
                uint32_t row_id = row->id;
                uint32_t start = 0, start_t = 0, climax = 0, climax_t = 0, vitality = 0;
                uint32_t end = 0, end_t = 0, defeat_n = 0, defeat_f = 0;
                uint32_t delay = 0, cls = 0, num = 0, goal = 0, reserve = 0, release = 0, state = 0, no_notice = 0;
                built_row_get_num(row, qc[0], 4, &start_t);
                built_row_get_num(row, qc[1], 2, &start);
                built_row_get_num(row, qc[4], 4, &climax_t);
                built_row_get_num(row, qc[5], 2, &climax);
                built_row_get_num(row, qc[6], 1, &vitality);
                built_row_get_num(row, qc[7], 4, &end_t);
                built_row_get_num(row, qc[8], 2, &end);
                built_row_get_num(row, qc[9], 1, &defeat_n);
                built_row_get_num(row, qc[10], 1, &defeat_f);
                built_row_get_num(row, qc[11], 1, &delay);
                built_row_get_num(row, qc[12], 1, &cls);
                built_row_get_num(row, qc[13], 1, &num);
                built_row_get_num(row, qc[15], 1, &goal);
                built_row_get_num(row, qc[16], 1, &reserve);
                built_row_get_num(row, qc[17], 1, &no_notice);
                built_row_get_num(row, qc[18], 1, &release);
                built_row_get_num(row, qc[19], 1, &state);
                bool added = row_id < 256 && row_added[row_id];
                bool touched = added || (row_id < 256 && row_overridden[row_id]);
                uint32_t ovmask = row_id < 256 ? row_ov_cols[row_id] : 0;
                if (cls > class_count) {
                    snprintf(error, error_cap, "Quest row %u spawns class %u outside roster %u",
                             row_id, cls, class_count); ok = false; break;
                }
                if (touched) {
                    uint32_t disabled = 0;
                    if (!((start & 2) && !(start & 1))) disabled |= 1u << 0;
                    if (!((start & 4) && !(start & 1))) disabled |= (1u << 2) | (1u << 3);
                    if (!((climax & 2) && !(climax & 1))) disabled |= 1u << 4;
                    if (!((climax & 4) && !(climax & 1))) disabled |= 1u << 6;
                    if (end != 2) disabled |= 1u << 7;
                    if (end != 8) disabled |= (1u << 9) | (1u << 10);
                    if (!reserve_points || !cls || !num) disabled |= 1u << 16;
                    if (!cls || !num) disabled |= (1u << 17) | (1u << 19);
                    if (!reserve_points) disabled |= 1u << 18;
                    for (int ci = 0; ci < 20 && ok; ++ci) {
                        if (!(disabled & (1u << ci))) continue;
                        bool has_value = false;
                        if (ci == 2) has_value = row->len[qc[2]] > 0;
                        else if (ci == 3) has_value = row->len[qc[3]] > 0;
                        else {
                            uint32_t w = t.col[qc[ci]].width;
                            uint32_t v = 0;
                            if (w && built_row_get_num(row, qc[ci], w, &v)) has_value = v != 0;
                        }
                        if (!has_value) continue;
                        bool explicit_col = (ovmask & (1u << ci)) != 0;
                        if (added || explicit_col) {
                            snprintf(error, error_cap,
                                     "Quest row %u column %s is inactive under its current condition/entry pool",
                                     row_id, quest_col_names[ci]);
                            ok = false; break;
                        }
                    }
                    if (!ok) break;
                    if ((added || (ovmask & (1u << 12))) && (cls < 1 || cls > class_count)) {
                        snprintf(error, error_cap, "Quest row %u enemy class %u is outside roster %u",
                                 row_id, cls, class_count); ok = false; break;
                    }
                    if ((added || (ovmask & (1u << 12))) && cls >= 1 && cls <= class_count &&
                        (class_families[cls - 1] == 113 || class_families[cls - 1] == 118)) {
                        snprintf(error, error_cap, "Quest row %u uses a linked companion class that cannot spawn alone", row_id);
                        ok = false; break;
                    }
                    if ((added || (ovmask & (1u << 13))) && cls >= 1 && cls <= class_count) {
                        unsigned lim = class_limits[cls - 1] ? class_limits[cls - 1] : 16;
                        if (lim > 16) lim = 16;
                        if (num > lim) {
                            snprintf(error, error_cap, "Quest row %u spawn count %u exceeds class %u limit %u",
                                     row_id, num, cls, lim);
                            ok = false; break;
                        }
                    }
                    uint32_t max_ticks = (edits[members[0]].time ? edits[members[0]].time : 5999u) * 30u;
                    static const uint32_t sc_ok[] = {0,1,2,4,6};
                    static const uint32_t cc_ok[] = {0,1,2,4,6};
                    static const uint32_t ec_ok[] = {1,2,4,8};
                    bool sc_valid = false, cc_valid = false, ec_valid = false;
                    for (unsigned k = 0; k < 5; ++k) { if (start == sc_ok[k]) sc_valid = true; if (climax == cc_ok[k]) cc_valid = true; }
                    for (unsigned k = 0; k < 4; ++k) if (end == ec_ok[k]) ec_valid = true;
                    if (!sc_valid || !cc_valid || !ec_valid) {
                        snprintf(error, error_cap, "Quest row %u has an unsupported start/climax/end condition", row_id);
                        ok = false; break;
                    }
                    if (start_t > max_ticks || climax_t > max_ticks || end_t > max_ticks) {
                        snprintf(error, error_cap, "Quest row %u timer exceeds mission timer", row_id);
                        ok = false; break;
                    }
                    if (vitality > 100 || defeat_n > 127 || state > 2 || goal > 1 || reserve > 1 ||
                        no_notice > 1 || release > 16) {
                        snprintf(error, error_cap, "Quest row %u has a value outside its allowed range", row_id);
                        ok = false; break;
                    }
                    if ((added || (ovmask & (1u << 14))) && cls && num) {
                        uint32_t vlen = row->len[qc[14]];
                        const uint8_t *vb = row->cell[qc[14]];
                        if (!vlen || !vb || vb[vlen - 1] != 0 || memchr(vb, 0, vlen - 1)) {
                            snprintf(error, error_cap, "Quest row %u spawn volume is malformed", row_id);
                            ok = false; break;
                        }
                        if (added && !vb[0]) {
                            snprintf(error, error_cap, "Added quest row %u needs a spawn entry volume", row_id);
                            ok = false; break;
                        }
                        if (enc->volume_count) {
                            bool found = false;
                            for (unsigned vi = 0; vi < enc->volume_count; ++vi)
                                if (!strcmp((const char *)vb, enc->volumes[vi])) found = true;
                            if (vb[0] && !found) {
                                snprintf(error, error_cap, "Quest row %u spawn volume '%s' does not exist in this field",
                                         row_id, (const char *)vb);
                                ok = false; break;
                            }
                        }
                    }
                    if (end == 8) {
                        bool valid_family = false;
                        for (unsigned ci = 0; ci < class_count; ++ci)
                            if (class_families[ci] && class_families[ci] == defeat_f) valid_family = true;
                        if (!valid_family) {
                            snprintf(error, error_cap, "Quest row %u quota family %u is not in the enemy roster",
                                     row_id, defeat_f);
                            ok = false; break;
                        }
                        if (!defeat_n) {
                            snprintf(error, error_cap, "Quest row %u family quota needs a defeat count", row_id);
                            ok = false; break;
                        }
                    }
                }
                if (end == 8 && defeat_f) {
                    bool valid_family = false;
                    for (unsigned ci = 0; ci < class_count; ++ci)
                        if (class_families[ci] && class_families[ci] == defeat_f) valid_family = true;
                    if (!valid_family) {
                        snprintf(error, error_cap, "Quest row %u quota family %u is not in the enemy roster",
                                 row_id, defeat_f);
                        ok = false; break;
                    }
                }
                if (!delay || delay > 6) {
                    snprintf(error, error_cap, "Quest row %u entry delay must be 1..6", row_id);
                    ok = false; break;
                }
                if (row->len[qc[2]] != row->len[qc[3]] || row->len[qc[2]] > 6) {
                    snprintf(error, error_cap, "Quest row %u prerequisite/state arrays disagree", row_id);
                    ok = false; break;
                }
                if ((start == 4 || start == 6) && row->len[qc[2]] == 0) {
                    snprintf(error, error_cap, "Quest row %u needs at least one prerequisite for its start mode", row_id);
                    ok = false; break;
                }
                for (uint32_t k = 0; k < row->len[qc[2]]; ++k) {
                    uint32_t qid = row->cell[qc[2]][k], qst = row->cell[qc[3]][k];
                    if (qst > 4) { snprintf(error, error_cap, "Quest row %u prerequisite state %u is invalid", row_id, qst); ok=false; break; }
                    if (qid == row_id) { snprintf(error, error_cap, "Quest row %u references itself", row_id); ok=false; break; }
                    if (qid && (!quest_row_has_id(&rows, qid) || qid > 255)) {
                        snprintf(error, error_cap, "Quest row %u prerequisite Q%u does not exist", row_id, qid); ok=false; break;
                    }
                }
                if (goal) ++goal_count;
                if (cls && num) ++spawn_count;
                if (reserve > 1 || release > 16) {
                    snprintf(error, error_cap, "Quest row %u reserve flags out of range", row_id);
                    ok = false; break;
                }
                if (reserve && (!reserve_points || !cls || !num)) {
                    snprintf(error, error_cap, "Quest row %u uses reserved entry without a reserve pool", row_id);
                    ok = false; break;
                }
                if (release && !reserve_points) {
                    snprintf(error, error_cap, "Quest row %u releases reserve without a reserve pool", row_id);
                    ok = false; break;
                }
            }
        }
        if (ok && rows.count == 0) { snprintf(error, error_cap, "Cannot delete every spawn row"); ok = false; }
        if (ok && !goal_count) { snprintf(error, error_cap, "Mission must keep at least one goal spawn row"); ok = false; }
        if (ok && !spawn_count) { snprintf(error, error_cap, "Mission must keep at least one enemy spawn"); ok = false; }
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
    RbEntry entries[RB_LOCALES]; bool present[RB_LOCALES];
    memset(entries, 0, sizeof(entries)); memset(present, 0, sizeof(present));
    for (int l = 0; l < RB_LOCALES; ++l) {
        if (rb_res_find(&enc->res, (uint32_t)l, 5, name, &entries[l])) {
            present[l] = true;
            if (enc->res.shared && l > 0) break;
        }
    }
    bool any = false;
    for (int l = 0; l < RB_LOCALES; ++l) if (present[l]) any = true;
    if (!any) { snprintf(error, error_cap, "%s missing from module", name); return false; }
    uint8_t *raw = malloc((size_t)(count ? count : 1) * 4);
    if (!raw) { snprintf(error, error_cap, "Out of memory"); return false; }
    for (unsigned i = 0; i < count; ++i) wr32g(raw + (size_t)i * 4, words[i]);
    if (!buf_pad(mod, 16)) { free(raw); snprintf(error, error_cap, "Out of memory"); return false; }
    uint32_t at = (uint32_t)mod->size;
    if (!buf_append(mod, raw, (size_t)count * 4)) {
        free(raw); snprintf(error, error_cap, "Out of memory"); return false;
    }
    free(raw);
    for (int l = 0; l < RB_LOCALES; ++l) {
        if (!present[l]) continue;
        rb_res_patch(mod->data, &entries[l], (12u << 28) | at, count, 0);
    }
    return true;
}

static bool patch_group6_text(Buf *mod, const RbRes *res, const char *name,
                              const uint8_t *data, size_t data_size,
                              char *error, size_t error_cap)
{
    RbEntry entries[RB_LOCALES]; bool present[RB_LOCALES];
    memset(entries, 0, sizeof(entries)); memset(present, 0, sizeof(present));
    uint32_t tables = res->shared ? 1u : RB_LOCALES;
    for (uint32_t l = 0; l < tables; ++l) {
        if (rb_res_find(res, l, 6, name, &entries[l])) present[l] = true;
    }
    for (uint32_t l = 0; l < tables; ++l) {
        if (!present[l]) {
            if (res->shared || l == 0)
                snprintf(error, error_cap, "%s missing from module", name);
            else
                snprintf(error, error_cap, "%s missing from locale %u", name, (unsigned)l);
            return false;
        }
    }
    if (!buf_pad(mod, 16)) { snprintf(error, error_cap, "Out of memory"); return false; }
    uint32_t at = (uint32_t)mod->size;
    if (!buf_append(mod, data, data_size)) {
        snprintf(error, error_cap, "Out of memory"); return false;
    }
    for (uint32_t l = 0; l < tables; ++l)
        rb_res_patch(mod->data, &entries[l], (12u << 28) | at,
                     (uint32_t)data_size, 0);
    return true;
}

typedef struct {
    char name[32];
    uint8_t *data;
    size_t size;
} FieldRoute;

typedef struct {
    uint8_t ident;
    uint8_t *a, *b;
    size_t alen, blen;
    uint32_t acount, bcount;
    char aname[32], bname[32];
} FieldPoint;

typedef struct {
    int built, ok;
    char err[160];
    FieldRoute routes[4];
    FieldPoint points[32];
    unsigned point_count;
} FieldCache;

static FieldCache g_field_cache[128];
static const RbKst *g_build_kst;
static const uint32_t *g_build_modules;
static uint32_t g_build_module_count;

static void field_cache_clear(void)
{
    for (unsigned f = 0; f < 128; ++f) {
        FieldCache *c = &g_field_cache[f];
        for (unsigned r = 0; r < 4; ++r) { free(c->routes[r].data); c->routes[r].data = NULL; }
        for (unsigned p = 0; p < c->point_count; ++p) { free(c->points[p].a); free(c->points[p].b); }
        memset(c, 0, sizeof(*c));
    }
    g_build_kst = NULL;
    g_build_modules = NULL;
    g_build_module_count = 0;
}

static unsigned model_profile_ident(const char *label)
{
    if (strstr(label, "MS_001N_ravan")) return 20;
    if (strstr(label, "MS_012N_asurb")) return 21;
    if (strstr(label, "MS_013E_marduk") || strstr(label, "MS_013S_marduk")) return 22;
    if (!strncmp(label, "MS_", 3) && label[3] >= '0' && label[3] <= '9') {
        unsigned v = 0;
        for (int i = 3; i < 6 && label[i] >= '0' && label[i] <= '9'; ++i)
            v = v * 10 + (unsigned)(label[i] - '0');
        return v;
    }
    return 0;
}

static int field_route_index(const char *name)
{
    if (strstr(name, "Common.fpth")) return 0;
    if (strstr(name, "Zako.fpth")) return 1;
    if (strstr(name, "Boss.fpth")) return 2;
    if (strstr(name, "WaniAngry.fpth")) return 3;
    return -1;
}

static FieldRoute *field_cache_route(FieldCache *c, int idx)
{
    return idx >= 0 && idx < 4 && c->routes[idx].data ? &c->routes[idx] : NULL;
}

static FieldPoint *field_cache_point(FieldCache *c, unsigned ident)
{
    for (unsigned i = 0; i < c->point_count; ++i)
        if (c->points[i].ident == ident) return &c->points[i];
    return NULL;
}

static FieldPoint *field_cache_any_point(FieldCache *c)
{
    FieldPoint *first = NULL;
    for (unsigned i = 0; i < c->point_count; ++i) {
        if (c->points[i].ident != 0) return &c->points[i];
        if (!first) first = &c->points[i];
    }
    return first;
}

static bool stbl_valid(const uint8_t *data, size_t size, uint32_t *count_out)
{
    if (!data || size < 16 || memcmp(data, "StRtAbLe", 8) || rd32g(data + 8) != 1) return false;
    uint32_t count = rd32g(data + 12);
    if ((uint64_t)16u + (uint64_t)count * 4u > size) return false;
    if (count_out) *count_out = count;
    return true;
}

static bool cache_field_assets(RbGame *g, uint32_t field, FieldCache **out,
                               char *error, size_t error_cap)
{
    if (field >= 128) { snprintf(error, error_cap, "Field ID %u outside cache", field); return false; }
    FieldCache *c = &g_field_cache[field];
    if (c->built) {
        if (!c->ok) { snprintf(error, error_cap, "%s", c->err); return false; }
        *out = c; return true;
    }
    memset(c, 0, sizeof(*c));
    c->built = 1;
    if (!g_build_kst || !g_build_modules) {
        snprintf(c->err, sizeof(c->err), "Field resource lookup unavailable");
        snprintf(error, error_cap, "%s", c->err); return false;
    }
    uint32_t seen_slots[256];
    unsigned seen_count = 0;
    bool ok = true;
    uint32_t rows = g_build_kst->count;
    for (uint32_t r = 0; r < rows && ok; ++r) {
        const uint8_t *row = g_build_kst->data + g_build_kst->rows_off + (size_t)r * g_build_kst->stride;
        if (row[7] != (uint8_t)field) continue;
        uint16_t idx = rd16g(row + 0xe0);
        if (idx >= g_build_module_count) continue;
        uint32_t slot = g_build_modules[idx];
        bool dup = false;
        for (unsigned s = 0; s < seen_count; ++s) if (seen_slots[s] == slot) dup = true;
        if (dup) continue;
        if (seen_count >= 256) break;
        seen_slots[seen_count++] = slot;
        RbEncounter *mod = calloc(1, sizeof(*mod));
        if (!mod) { ok = false; break; }
        char e2[128] = "";
        if (!encounter_load_slot(g, slot, 0, mod, e2, sizeof(e2))) { free(mod); continue; }
        uint32_t g2 = res_group_count(&mod->res, 2);
        for (uint32_t s = 0; s < g2; ++s) {
            RbEntry me;
            if (!rb_res_get_entry(&mod->res, 0, 2, s, &me)) break;
            char label[160];
            if (!rb_res_label(&mod->res, &me, label, sizeof(label))) continue;
            if (strncmp(label, "MS_", 3) || !strstr(label, ".res")) continue;
            size_t msz = 0;
            uint8_t *md = read_module_payload(g, &mod->res, &me, &msz);
            if (!md || msz < 64) { free(md); continue; }
            RbRes mr;
            if (!rb_res_parse(md, msz, &mr)) { free(md); continue; }
            uint32_t mg2 = res_group_count(&mr, 2);
            /* Cache every available *.fpth route by its resource name, not by
             * a single Path_tbl-selected slot.  Vita models store either one
             * route plus stbl at slot 1, two routes at slots 0/1, or duplicate
             * route names/data (e.g. Common.fpth, Common.fpth). */
            for (uint32_t si = 0; si < mg2; ++si) {
                RbEntry re;
                if (!rb_res_get_entry(&mr, 0, 2, si, &re)) break;
                char rlabel[160];
                if (!rb_res_label(&mr, &re, rlabel, sizeof(rlabel))) continue;
                if (!strstr(rlabel, ".fpth")) continue;
                int ri = field_route_index(rlabel);
                if (ri < 0 || c->routes[ri].data) continue;
                size_t rsz = 0;
                uint8_t *rd = read_module_payload(g, &mr, &re, &rsz);
                if (!rd) continue;
                if (rsz < 10 || memcmp(rd, "PaThMaTrIx", 10)) { free(rd); continue; }
                c->routes[ri].data = rd; c->routes[ri].size = rsz;
                snprintf(c->routes[ri].name, sizeof(c->routes[ri].name), "%.31s", rlabel);
            }
            char ignored[128] = "";
            unsigned point_n = 0;
            uint32_t *points = load_group5_words(g, &mr, "PointNameList_tbl", &point_n,
                                                  ignored, sizeof(ignored));
            if (points && point_n >= 2 && c->point_count < 32) {
                unsigned ident = model_profile_ident(label);
                if (!field_cache_point(c, ident)) {
                    uint8_t *pa = NULL, *pb = NULL; size_t alen = 0, blen = 0;
                    char aname[160] = "", bname[160] = "";
                    RbEntry ea, eb;
                    if (rb_res_get_entry(&mr, 0, 2, points[0], &ea) &&
                        rb_res_get_entry(&mr, 0, 2, points[1], &eb)) {
                        rb_res_label(&mr, &ea, aname, sizeof(aname));
                        rb_res_label(&mr, &eb, bname, sizeof(bname));
                        pa = read_module_payload(g, &mr, &ea, &alen);
                        pb = read_module_payload(g, &mr, &eb, &blen);
                    }
                    uint32_t ac = 0, bc = 0;
                    if (pa && pb && stbl_valid(pa, alen, &ac) && stbl_valid(pb, blen, &bc)) {
                        FieldPoint *fp = &c->points[c->point_count++];
                        memset(fp, 0, sizeof(*fp));
                        fp->ident = (uint8_t)ident; fp->a = pa; fp->b = pb;
                        fp->alen = alen; fp->blen = blen;
                        fp->acount = ac; fp->bcount = bc;
                        snprintf(fp->aname, sizeof(fp->aname), "%.31s", aname);
                        snprintf(fp->bname, sizeof(fp->bname), "%.31s", bname);
                    } else { free(pa); free(pb); }
                }
            }
            free(points);
            free(md);
        }
        rb_game_encounter_free(mod); free(mod);
    }
    if (!ok || (!c->routes[0].data && !c->routes[1].data && !c->routes[2].data && !c->routes[3].data)) {
        c->ok = 0;
        snprintf(c->err, sizeof(c->err), "Field %u has no enemy route resources", field);
        snprintf(error, error_cap, "%s", c->err); return false;
    }
    c->ok = 1;
    *out = c;
    return true;
}

static bool model_inline_replace(Buf *mb, const RbRes *mr, uint32_t slot,
                                 const uint8_t *payload, size_t size,
                                 char *error, size_t error_cap)
{
    RbEntry e;
    if (!rb_res_get_entry(mr, 0, 2, slot, &e)) {
        snprintf(error, error_cap, "Model resource slot %u missing", slot); return false;
    }
    if (!buf_pad(mb, 16)) { snprintf(error, error_cap, "Out of memory"); return false; }
    uint32_t at = (uint32_t)mb->size;
    if (!buf_append(mb, payload, size)) { snprintf(error, error_cap, "Out of memory"); return false; }
    if (!rb_res_patch_slot_all(mb->data, mr, 2, slot, (12u << 28) | at,
                               (uint32_t)size, (uint32_t)size)) {
        snprintf(error, error_cap, "Cannot patch model resource slot %u", slot); return false;
    }
    return true;
}

static void add_model_name_override(RepackNameOverride *ov, unsigned *ov_n,
                                    uint32_t slot, const char *label)
{
    if (!ov || !ov_n || *ov_n >= 16 || !label) return;
    for (unsigned i = 0; i < *ov_n; ++i)
        if (ov[i].group == 2 && ov[i].slot == slot) {
            snprintf(ov[i].label, sizeof(ov[i].label), "%s", label); return;
        }
    ov[*ov_n].group = 2; ov[*ov_n].slot = slot;
    snprintf(ov[*ov_n].label, sizeof(ov[*ov_n].label), "%s", label);
    ++*ov_n;
}

static int choose_destination_route(FieldCache *cache, uint32_t target_field,
                                    unsigned ident, const char *old_label)
{
    if (field_cache_route(cache, 0)) return 0; /* Common fields use Common for all paths */
    int same = field_route_index(old_label);
    if (same >= 0 && field_cache_route(cache, same)) return same;
    int preferred;
    if (ident == 4 || ident == 15)
        preferred = field_cache_route(cache, 3) ? 3 : 1;
    else if (ident >= 101 || ident == 9 || ident == 11 || ident == 18 || ident == 19)
        preferred = 1;
    else
        preferred = 2;
    if (preferred == 1 && target_field == 14 && !field_cache_route(cache, 1))
        preferred = 2;
    if (field_cache_route(cache, preferred)) return preferred;
    for (int cand = 0; cand < 4; ++cand)
        if (field_cache_route(cache, cand)) return cand;
    return -1;
}

static bool adapt_model_to_field(RbGame *g, uint8_t **payload, size_t *psize,
                                 const char *model_label, uint32_t target_field,
                                 char *error, size_t error_cap)
{
    FieldCache *cache = NULL;
    if (!cache_field_assets(g, target_field, &cache, error, error_cap)) return false;
    RbRes mr;
    if (!rb_res_parse(*payload, *psize, &mr)) {
        snprintf(error, error_cap, "Invalid donor model archive for %s", model_label); return false;
    }
    char ignored[128] = "";
    unsigned point_n = 0;
    uint32_t *points = load_group5_words(g, &mr, "PointNameList_tbl", &point_n,
                                          ignored, sizeof(ignored));
    if (!points || point_n < 2) {
        free(points);
        snprintf(error, error_cap, "Donor model %s lacks route tables", model_label); return false;
    }
    uint32_t g2 = res_group_count(&mr, 2);
    Buf mb = {0};
    if (!buf_append(&mb, *payload, *psize)) {
        free(points); snprintf(error, error_cap, "Out of memory"); return false;
    }
    bool ok = true;
    unsigned ident = model_profile_ident(model_label);
    RepackNameOverride ov[16];
    unsigned ov_n = 0;
    /* Replace every existing *.fpth slot with a route supplied by the
     * destination field.  Match by name first (Zako overwritten with Zako,
     * Boss with Boss), fall back to Common/profile selection, and rename the
     * TOC entry so stale donor names such as Boss.fpth do not survive in a
     * field that only provides Common.fpth. */
    for (uint32_t slot = 0; slot < g2 && ok; ++slot) {
        RbEntry e;
        if (!rb_res_get_entry(&mr, 0, 2, slot, &e)) break;
        char label[160];
        if (!rb_res_label(&mr, &e, label, sizeof(label))) continue;
        if (!strstr(label, ".fpth")) continue;
        int ri = choose_destination_route(cache, target_field, ident, label);
        FieldRoute *fr = field_cache_route(cache, ri);
        if (!fr) {
            snprintf(error, error_cap, "Destination field %u has no usable enemy route resource",
                     target_field);
            ok = false; break;
        }
        if (!model_inline_replace(&mb, &mr, slot, fr->data, fr->size, error, error_cap)) {
            ok = false; break;
        }
        if (strcmp(label, fr->name)) add_model_name_override(ov, &ov_n, slot, fr->name);
    }
    unsigned rel = 0;
    if (ident == 20) rel = 1;
    else if (ident == 12) rel = 21;
    else if (ident == 22) rel = 13;
    else if (ident == 13) rel = 22;
    else if (ident == 15) rel = 4;
    unsigned fallback = 0;
    switch (target_field) {
    case 1: fallback = 15; break; case 3: fallback = 12; break; case 4: fallback = 101; break;
    case 5: fallback = 14; break; case 6: fallback = 15; break; case 7: fallback = 13; break;
    case 13: fallback = 101; break; case 14: fallback = 6; break; case 15: fallback = 6; break;
    default: break;
    }
    bool feeds = ident < 102 && ident != 8 && ident != 18 && ident != 19;
    unsigned standard = target_field == 19 ? 104 : 106;
    unsigned candidates[4] = {ident, rel, feeds ? fallback : standard, standard};
    FieldPoint *fp = NULL;
    for (unsigned i = 0; i < 4 && !fp; ++i)
        if (candidates[i]) fp = field_cache_point(cache, candidates[i]);
    if (!fp) fp = field_cache_any_point(cache);
    if (!fp) {
        free(points); free(mb.data);
        snprintf(error, error_cap, "Destination field %u has no usable patrol/feeding list",
                 target_field);
        return false;
    }
    if (ok && (points[0] >= g2 || points[1] >= g2)) {
        snprintf(error, error_cap, "Model %s has invalid PointNameList_tbl", model_label);
        ok = false;
    }
    char old_labels[2][160] = {{0}};
    if (ok) {
        for (int i = 0; i < 2; ++i) {
            RbEntry e;
            if (!rb_res_get_entry(&mr, 0, 2, points[i], &e) ||
                !rb_res_label(&mr, &e, old_labels[i], sizeof(old_labels[i]))) {
                snprintf(error, error_cap, "Model %s patrol-list entry missing", model_label);
                ok = false; break;
            }
        }
    }
    bool old_nil0 = old_labels[0][0] && !strncmp(old_labels[0], "nil_", 4);
    bool old_nil1 = old_labels[1][0] && !strncmp(old_labels[1], "nil_", 4);
    if (ok && ((old_nil0 && fp->acount != 0) || (old_nil1 && fp->bcount != 0))) {
        FieldPoint *compatible = NULL;
        for (unsigned ci = 0; ci < cache->point_count; ++ci) {
            FieldPoint *cp = &cache->points[ci];
            if ((!old_nil0 || cp->acount == 0) && (!old_nil1 || cp->bcount == 0)) {
                compatible = cp; break;
            }
        }
        if (!compatible) {
            snprintf(error, error_cap,
                     "Feeding capability mismatch for model %s in field %u",
                     model_label, target_field);
            ok = false;
        } else fp = compatible;
    }
    if (ok) {
        for (int i = 0; i < 2 && ok; ++i) {
            uint32_t slot = points[i];
            const uint8_t *sd = i == 0 ? fp->a : fp->b;
            size_t ss = i == 0 ? fp->alen : fp->blen;
            const char *sname = i == 0 ? fp->aname : fp->bname;
            uint32_t scount = i == 0 ? fp->acount : fp->bcount;
            bool old_nil = !strncmp(old_labels[i], "nil_", 4);
            if (!model_inline_replace(&mb, &mr, slot, sd, ss, error, error_cap)) {
                ok = false; break;
            }
            if (!(old_nil && scount == 0) && strcmp(old_labels[i], sname))
                add_model_name_override(ov, &ov_n, slot, sname);
        }
    }
    free(points);
    if (ok) {
        RbRes mcur;
        if (!rb_res_parse(mb.data, mb.size, &mcur)) {
            snprintf(error, error_cap, "Cannot parse adapted model %s", model_label);
            ok = false;
        } else if (!module_repack_inline(&mb, &mcur, ov, ov_n, error, error_cap)) {
            snprintf(error, error_cap, "Cannot repack adapted model %s", model_label);
            ok = false;
        }
    }
    if (!ok) { free(mb.data); return false; }
    free(*payload);
    *payload = mb.data; *psize = mb.size;
    log_write("Adapted model %s: routes/stbl -> field %u", model_label, (unsigned)target_field);
    return true;
}

static bool label_is_field_asset(const char *label)
{
    if (!strcmp(label, "col.ml") || !strcmp(label, "NPC.fpth") ||
        !strcmp(label, "geometry_volume.gmvl") || !strcmp(label, "npc_hub.tr2") ||
        !strcmp(label, "dig.tr2")) return true;
    return !strncmp(label, "Field_", 6) && strstr(label, ".ixo") != NULL;
}
static bool apply_clone_reference_defaults(RbGame *g, const RbKst *kst,
                                           const uint32_t *module_words,
                                           uint32_t module_count, const RbEdit *ed,
                                           RbEncounter *enc, Buf *mod,
                                           char *error, size_t error_cap)
{
    if (!g || !kst || !module_words || !ed || !ed->is_clone) return true;
    uint16_t donor_id = ed->donor ? ed->donor : ed->id;
    const uint8_t *donor_row = NULL;
    if (!donor_id || !rb_kst_row(kst, donor_id, &donor_row, NULL)) return true;
    /* A free-mission donor already has clean free-mission defaults; only a
     * story-version donor needs free-twin module defaults. */
    if (donor_id >= 20000 && donor_id < 30000 && donor_row[0xea] == 0) {
        log_write("Clone %u: donor %u is already a free mission; keeping its module defaults",
                  (unsigned)ed->id, (unsigned)donor_id);
        return true;
    }
    /* Prefer the free-mission twin in the same module slot; never copy story
     * mission module defaults when a free version exists. */
    uint16_t ref_id = rb_kst_free_reference_id(kst, donor_id);
    if (!ref_id) {
        log_warn("Clone %u: no free-mission reference for donor %u; keeping module defaults",
                 (unsigned)ed->id, (unsigned)donor_id);
        return true;
    }
    const uint8_t *ref_row = NULL;
    if (!rb_kst_row(kst, ref_id, &ref_row, NULL)) return true;
    uint16_t ref_index = rd16g(ref_row + 0xe0);
    if (ref_index >= module_count) return true;
    uint32_t ref_slot = module_words[ref_index];
    uint8_t *ref_buf = NULL; size_t ref_size = 0;
    char local_err[160] = "";
    if (!load_module_for_slot(g, ref_slot, &ref_buf, &ref_size, local_err, sizeof(local_err))) {
        log_warn("Clone %u: cannot read free reference %u module slot %u: %s",
                 (unsigned)ed->id, (unsigned)ref_id, (unsigned)ref_slot, local_err);
        return true;
    }
    RbRes ref_res;
    if (!rb_res_parse(ref_buf, ref_size, &ref_res)) { free(ref_buf); return true; }
    log_write("Clone %u: applying free reference %u (slot %u) module defaults",
              (unsigned)ed->id, (unsigned)ref_id, (unsigned)ref_slot);
    /* Story-only defaults live in FieldBgm_tbl (story BGM) and Parameter_tbl
     * (story mission parameter flags); copy the free-mission reference values
     * before per-clone edits are applied. */
    static const char *const reset_tables[] = {"FieldBgm_tbl", "Parameter_tbl"};
    bool ok = true;
    for (unsigned ti = 0; ti < sizeof(reset_tables) / sizeof(reset_tables[0]) && ok; ++ti) {
        const char *tname = reset_tables[ti];
        if (!strcmp(tname, "FieldBgm_tbl") && ed->bgm_dirty) continue;
        unsigned rn = 0; char te[128] = "";
        uint32_t *rw = load_group5_words(g, &ref_res, tname, &rn, te, sizeof(te));
        if (!rw) continue;
        if (!strcmp(tname, "Parameter_tbl") && rn >= 1 && ed->time) rw[0] = ed->time;
        if (!patch_group5_words(mod, enc, tname, rw, rn, error, error_cap)) ok = false;
        free(rw);
    }
    free(ref_buf);
    return ok;
}
static bool find_field_template_slot(RbGame *g, uint32_t field, uint32_t exclude_slot,
                                     uint32_t *slot_out, char *error, size_t cap)
{
    if (!g_build_kst || !g_build_modules) {
        snprintf(error, cap, "Field template lookup unavailable"); return false;
    }
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t r = 0; r < g_build_kst->count; ++r) {
            const uint8_t *row = g_build_kst->data + g_build_kst->rows_off + (size_t)r * g_build_kst->stride;
            if (row[7] != (uint8_t)field) continue;
            uint16_t id = rd16g(row);
            uint16_t cat = rd16g(row + 0xf0);
            bool free_ref = id < 10000 && cat >= 1 && cat <= 15;
            if (pass == 0 && !free_ref) continue;
            if (pass == 1 && free_ref) continue;
            uint16_t idx = rd16g(row + 0xe0);
            if (idx >= g_build_module_count) continue;
            uint32_t slot = g_build_modules[idx];
            if (slot == exclude_slot) continue;
            RbEntry me;
            if (!rb_res_get_entry(&g->game_res, 0, 0, slot, &me)) continue;
            char label[160];
            if (!rb_res_label(&g->game_res, &me, label, sizeof(label))) continue;
            if (strstr(label, "_Custom")) continue;
            *slot_out = slot;
            return true;
        }
    }
    snprintf(error, cap, "No stock module found for field %u", field);
    return false;
}
static bool swap_field_assets(RbGame *g, RbEncounter *enc, Buf *mod, uint32_t target_field,
                              char *error, size_t error_cap, bool *changed)
{
    unsigned fn = 0;
    uint32_t *fw = load_group5_words(g, &enc->res, "FieldID_tbl", &fn, error, error_cap);
    if (!fw) return false;
    uint32_t old_field = fn ? fw[0] : 0;
    free(fw);
    if (old_field == target_field) return true;
    uint32_t templ_slot = 0;
    if (!find_field_template_slot(g, target_field, 0xFFFFFFFFu, &templ_slot, error, error_cap)) return false;
    uint8_t *tbuf = NULL; size_t tsize = 0;
    if (!load_module_for_slot(g, templ_slot, &tbuf, &tsize, error, error_cap)) return false;
    RbRes tres;
    if (!rb_res_parse(tbuf, tsize, &tres)) {
        free(tbuf); snprintf(error, error_cap, "Invalid field template module"); return false;
    }
    uint32_t g2 = res_group_count(&enc->res, 2);
    for (uint32_t slot = 0; slot < g2; ++slot) {
        RbEntry te;
        if (!rb_res_get_entry(&enc->res, 0, 2, slot, &te)) continue;
        char tlabel[160];
        if (!rb_res_label(&enc->res, &te, tlabel, sizeof(tlabel))) continue;
        if (!label_is_field_asset(tlabel)) continue;
        RbEntry tme; char mlabel[160] = "";
        bool found = false;
        uint32_t tg2 = res_group_count(&tres, 2);
        for (uint32_t s = 0; s < tg2; ++s) {
            if (!rb_res_get_entry(&tres, 0, 2, s, &tme)) continue;
            if (!rb_res_label(&tres, &tme, mlabel, sizeof(mlabel))) continue;
            if (!strcmp(tlabel, mlabel) ||
                (!strncmp(tlabel, "Field_", 6) && !strncmp(mlabel, "Field_", 6))) { found = true; break; }
        }
        if (!found) continue;
        size_t psz = 0;
        uint8_t *payload = read_res_payload(g, &tres, &tme, &psz);
        if (!payload) { free(tbuf); snprintf(error, error_cap, "Cannot read field asset %s", mlabel); return false; }
        if (!buf_pad(mod, 16)) { free(payload); free(tbuf); snprintf(error, error_cap, "Out of memory"); return false; }
        uint32_t at = (uint32_t)mod->size;
        if (!buf_append(mod, payload, psz)) { free(payload); free(tbuf); snprintf(error, error_cap, "Out of memory"); return false; }
        free(payload);
        RbRes fresh;
        if (!rb_res_parse(mod->data, mod->size, &fresh)) {
            free(tbuf); snprintf(error, error_cap, "Cannot parse module after field asset %s", tlabel); return false;
        }
        if (!rb_res_patch_slot_all(mod->data, &fresh, 2, slot, (12u << 28) | at,
                                   (uint32_t)psz, (uint32_t)psz)) {
            free(tbuf); snprintf(error, error_cap, "Cannot patch field asset %s", tlabel); return false;
        }
        if (strcmp(tlabel, mlabel)) {
            char rerr[96] = "";
            if (!rb_res_rename_label(mod->data, &fresh, tlabel, mlabel, rerr, sizeof(rerr))) {
                free(tbuf); snprintf(error, error_cap, "Cannot rename field asset %s: %s",
                                     tlabel, rerr[0] ? rerr : "missing label"); return false;
            }
        }
        enc->res = fresh;
        *changed = true;
    }
    /* Update FieldID_tbl and adapt embedded enemy model route lists to target field. */
    uint32_t nf = 1; uint32_t *nwords = calloc(1, sizeof(uint32_t));
    if (!nwords) { free(tbuf); snprintf(error, error_cap, "Out of memory"); return false; }
    nwords[0] = target_field;
    if (!patch_group5_words(mod, enc, "FieldID_tbl", nwords, nf, error, error_cap)) {
        free(nwords); free(tbuf); return false;
    }
    free(nwords);
    {
        RbRes fresh;
        if (!rb_res_parse(mod->data, mod->size, &fresh)) {
            free(tbuf); snprintf(error, error_cap, "Cannot parse module after FieldID_tbl"); return false;
        }
        enc->res = fresh;
    }
    /* Field BGM defaults follow the destination field; an explicit user BGM
     * edit is applied later in apply_clone_reference_defaults and overrides
     * this copy. */
    {
        unsigned bnum = 0;
        uint32_t *bw = load_group5_words(g, &tres, "FieldBgm_tbl", &bnum, error, error_cap);
        if (bw) {
            if (!patch_group5_words(mod, enc, "FieldBgm_tbl", bw, bnum, error, error_cap)) {
                free(bw); free(tbuf); return false;
            }
            free(bw);
            RbRes fresh;
            if (!rb_res_parse(mod->data, mod->size, &fresh)) {
                free(tbuf); snprintf(error, error_cap, "Cannot parse module after FieldBgm_tbl"); return false;
            }
            enc->res = fresh;
        }
    }
    /* Adapt only models referenced by the current class roster; unreferenced
     * donor models must not be copied/adapted (and pending imported classes
     * were already adapted by update_class_resources). */
    unsigned model_n = 0;
    uint32_t *model_slots = load_group5_words(g, &enc->res, "EnemyList_tbl", &model_n, error, error_cap);
    if (!model_slots) { free(tbuf); return false; }
    for (unsigned mi = 0; mi < model_n; ++mi) {
        uint32_t slot = model_slots[mi];
        if (slot >= g2) continue; /* pending appended class entry */
        RbEntry me; char ml[160];
        if (!rb_res_get_entry(&enc->res, 0, 2, slot, &me)) continue;
        if (!rb_res_label(&enc->res, &me, ml, sizeof(ml))) continue;
        if (strncmp(ml, "MS_", 3) || !strstr(ml, ".res")) continue;
        size_t msz = 0;
        uint8_t *md = read_res_payload(g, &enc->res, &me, &msz);
        if (!md) continue;
        if (!adapt_model_to_field(g, &md, &msz, ml, target_field, error, error_cap)) {
            free(md); free(model_slots); free(tbuf); return false;
        }
        if (!buf_pad(mod, 16)) { free(md); free(model_slots); free(tbuf); snprintf(error, error_cap, "Out of memory"); return false; }
        uint32_t at = (uint32_t)mod->size;
        if (!buf_append(mod, md, msz)) { free(md); free(model_slots); free(tbuf); snprintf(error, error_cap, "Out of memory"); return false; }
        free(md);
        RbRes fresh;
        if (!rb_res_parse(mod->data, mod->size, &fresh)) {
            free(model_slots); free(tbuf); snprintf(error, error_cap, "Cannot parse module after field model %s", ml); return false;
        }
        if (!rb_res_patch_slot_all(mod->data, &fresh, 2, slot, (12u << 28) | at,
                                   (uint32_t)msz, (uint32_t)msz)) {
            free(model_slots); free(tbuf); snprintf(error, error_cap, "Cannot patch field model %s", ml); return false;
        }
        enc->res = fresh;
        *changed = true;
    }
    free(model_slots);
    free(tbuf);
    return true;
}

static bool update_class_resources(RbGame *g, RbEncounter *enc, Buf *mod, const ClassPlan *plan,
                                   DonorSlot *donors, NewModuleEntry **pending_out,
                                   unsigned *pending_count_out, uint32_t target_field_hint,
                                   char *error, size_t error_cap, bool *changed)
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
    for (unsigned i = 0; i < plan->new_count && ok; ++i) {
        const ClassDest *d = &plan->dest[i];
        uint32_t dest = i + 1;
        if (d->kind == 1) {
            DonorSlot *ds = &donors[i];
            if (!load_donor_slot(g, d->donor_mission, d->donor_class, ds,
                                 error, error_cap)) { ok = false; break; }
            unsigned d_model_n = 0, d_smi_n = 0;
            uint32_t *d_model = load_group5_words(g, &ds->enc.res, "EnemyList_tbl", &d_model_n, error, error_cap);
            uint32_t *d_smi = load_group5_words(g, &ds->enc.res, "Smi_tbl", &d_smi_n, error, error_cap);
            if (!d_model || !d_smi) { free(d_model); free(d_smi); ok = false; break; }
            uint16_t donor_cls = d->donor_class;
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
            unsigned tf_n = 0, df_n = 0;
            uint32_t *tf = load_group5_words(g, &enc->res, "FieldID_tbl", &tf_n, NULL, 0);
            uint32_t *df = load_group5_words(g, &ds->enc.res, "FieldID_tbl", &df_n, NULL, 0);
            uint32_t target_field = target_field_hint ? target_field_hint : (tf_n ? tf[0] : 0);
            uint32_t donor_field = df_n ? df[0] : 0;
            free(tf); free(df);
            if (target_field && donor_field != target_field) {
                char ml[160] = "";
                rb_res_label(&ds->enc.res, &me, ml, sizeof(ml));
                if (!adapt_model_to_field(g, &md, &msz, ml, target_field, error, error_cap)) {
                    free(md); free(sd); ok = false; break;
                }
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
            new_model[dest - 1] = t_model[d->old_class - 1];
            new_smi[dest - 1] = t_smi[d->old_class - 1];
        }
    }
    bool arrays_patched = false;
    if (ok) {
        if (!patch_group5_words(mod, enc, "EnemyList_tbl", new_model, plan->new_count, error, error_cap) ||
            !patch_group5_words(mod, enc, "Smi_tbl", new_smi, plan->new_count, error, error_cap)) ok = false;
        else arrays_patched = true;
    }
    if (ok) {
        /* Retire old model/Smi entries that are no longer in the roster.
         * The game scans group-2 resources, so leaving a donor-field model
         * active can load it against the destination field. Keep expanded
         * nonzero (the loader asserts if a names_ptr==0 group-2 entry has a
         * zero expanded size) and clear the name pointer so it is marked
         * unused like the stock g2:0 placeholder. */
        RbRes fresh;
        if (!rb_res_parse(mod->data, mod->size, &fresh)) ok = false;
        else {
            enc->res = fresh;
            uint8_t *used = calloc(group2_count ? group2_count : 1, 1);
            if (!used) ok = false;
            else {
                for (unsigned i = 0; i < plan->new_count; ++i) {
                    if (new_model[i] < group2_count) used[new_model[i]] = 1;
                    if (new_smi[i] < group2_count) used[new_smi[i]] = 1;
                }
                for (unsigned pass = 0; pass < 2 && ok; ++pass) {
                    const uint32_t *old = pass ? t_smi : t_model;
                    unsigned old_n = pass ? t_smi_n : t_model_n;
                    for (unsigned i = 0; i < old_n && ok; ++i) {
                        uint32_t slot = old[i];
                        if (slot >= group2_count || used[slot]) continue;
                        RbEntry re;
                        if (!rb_res_get_entry(&enc->res, 0, 2, slot, &re)) continue;
                        uint32_t expanded = rd32g(enc->res.data + re.toc_off + 28);
                        if (!expanded) expanded = 1;
                        for (uint32_t off = 0; off < 32; off += 4)
                            wr32g(mod->data + re.toc_off + off, 0);
                        wr32g(mod->data + re.toc_off + 28, expanded);
                    }
                }
                free(used);
            }
        }
        if (ok) { *changed = true; }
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
    for (unsigned i = 0; i < plan->new_count; ++i) {
        const ClassDest *d = &plan->dest[i];
        if (d->kind != 1) continue;
        if (!load_donor_slot(g, d->donor_mission, d->donor_class, &donors[i], error, error_cap))
            return false;
    }
    char names[13][64];
    for (unsigned i = 0; i < plan->new_count; ++i) {
        const ClassDest *d = &plan->dest[i];
        const RbTr2 *base;
        uint32_t class_id;
        if (d->kind == 1) {
            base = &donors[i].enc.tab[RB_TAB_EN_BASE].tr2;
            class_id = d->donor_class;
        } else {
            base = &enc->tab[RB_TAB_EN_BASE].tr2;
            class_id = d->old_class;
        }
        int row = rb_tr2_row_index(base, class_id);
        if (row < 0) { snprintf(error, error_cap, "Enemy class %u missing", class_id); return false; }
        int col = rb_tr2_column(base, "en_base_name");
        if (col < 0) col = rb_tr2_column(base, "en_base_res_name");
        names[i][0] = 0;
        if (col >= 0) rb_tr2_text(base, col, (uint32_t)row, names[i], sizeof(names[i]));
        for (unsigned prev = 0; prev < i; ++prev) {
            if (names[prev][0] && !strcmp(names[prev], names[i])) {
                snprintf(error, error_cap, "Duplicate enemy behavior '%.40s' in replacement roster",
                         names[i]);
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
    const RbEdit *first_edit = &edits[members[0]];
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
                                          first_edit->field, error, error_cap, changed)) ok = false;
        if (ok && plan.has_delete) {
            if (remap_enemy_entry_table(g, enc, mod, &plan, edits, members, member_count,
                                        error, error_cap, changed)) {
                class_table_done[RB_TAB_ENEMY_ENTRY] = true;
            } else if (error[0]) ok = false;
        }
    }
    if (ok && (has_quest_override || has_deleted_quests || plan.has_delete)) {
        if (!apply_quest_flow_edits(g, enc, mod, &plan, donors, edits, members, member_count,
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
            if (!apply_overrides_for_table(&td, &tsz, k, edits, members, member_count,
                                           localized ? l : 0, 0, 0, error, error_cap)) {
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
    if (ok && first_edit->field) {
        unsigned field_n = 0;
        uint32_t *field_words = load_group5_words(g, &enc->res, "FieldID_tbl", &field_n, error, error_cap);
        if (!field_words) ok = false;
        else {
            if (field_n >= 1 && field_words[0] != first_edit->field) {
                if (!swap_field_assets(g, enc, mod, first_edit->field, error, error_cap, changed))
                    ok = false;
            }
            free(field_words);
        }
    }
    if (ok) {
        const RbEdit *first_ed = &edits[members[0]];
        bool is_clone = first_ed->is_clone != 0;
        const RbEdit *time_edit = NULL;
        for (unsigned mi = 0; mi < member_count; ++mi)
            if (is_clone || edits[members[mi]].meta_dirty) time_edit = &edits[members[mi]];
        if (time_edit && time_edit->time) {
            unsigned pcount = 0;
            uint32_t *pwords = load_group5_words(g, &enc->res, "Parameter_tbl", &pcount, error, error_cap);
            if (!pwords) ok = false;
            else {
                if (pcount < 1) pcount = 1;
                if (pwords[0] != time_edit->time) {
                    pwords[0] = time_edit->time;
                    if (!patch_group5_words(mod, enc, "Parameter_tbl", pwords, pcount, error, error_cap))
                        ok = false;
                    else *changed = true;
                }
                free(pwords);
            }
        }
    }
    if (ok) {
        const RbEdit *first_ed = &edits[members[0]];
        if (first_ed->is_clone) {
            /* Clear donor event script hook and stamp the clone's own module
             * version (the DLC extension table is updated to match version 4). */
            unsigned en = 0;
            uint32_t *ew = load_group5_words(g, &enc->res, "EventScript_tbl", &en, error, error_cap);
            if (ew) {
                if (en >= 1 && ew[0] != 0xFFFFFFFFu) {
                    ew[0] = 0xFFFFFFFFu;
                    if (!patch_group5_words(mod, enc, "EventScript_tbl", ew, en, error, error_cap))
                        ok = false;
                    else *changed = true;
                }
                free(ew);
            }
            if (ok) {
                uint8_t vstr[2] = {'4', 0};
                bool any = false;
                for (int l = 0; l < RB_LOCALES && ok; ++l) {
                    RbEntry ve;
                    if (!rb_res_find(&enc->res, (uint32_t)l, 6, "Version_str", &ve)) continue;
                    if (enc->res.shared && l > 0) break;
                    if (!buf_pad(mod, 16)) { snprintf(error, error_cap, "Out of memory"); ok = false; break; }
                    uint32_t at = (uint32_t)mod->size;
                    if (!buf_append(mod, vstr, sizeof(vstr))) { snprintf(error, error_cap, "Out of memory"); ok = false; break; }
                    rb_res_patch(mod->data, &ve, (12u << 28) | at, 2, 0);
                    any = true;
                }
                if (ok && any) *changed = true;
            }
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
    if (ok) {
        const RbEdit *spawn_edit = NULL;
        for (unsigned mi = 0; mi < member_count; ++mi)
            if (edits[members[mi]].spawn_dirty) spawn_edit = &edits[members[mi]];
        if (spawn_edit) {
            uint8_t payload[RB_SPAWN_POINTS * RB_SPAWN_NAME + RB_SPAWN_POINTS];
            size_t plen = 0;
            bool valid = true;
            for (unsigned pi = 0; pi < RB_SPAWN_POINTS && valid; ++pi) {
                const char *name = spawn_edit->spawn_points[pi];
                size_t nl = strnlen(name, RB_SPAWN_NAME);
                if (!nl || nl >= RB_SPAWN_NAME) {
                    snprintf(error, error_cap, "Entry point %u is empty or too long", pi + 1);
                    valid = false; break;
                }
                for (size_t ci = 0; ci < nl; ++ci) {
                    unsigned char c = (unsigned char)name[ci];
                    if (c <= 0x20 || c >= 0x7f) {
                        snprintf(error, error_cap,
                                 "Entry point %u contains whitespace or non-ASCII text", pi + 1);
                        valid = false; break;
                    }
                }
                if (!valid) break;
                if (pi) payload[plen++] = ' ';
                memcpy(payload + plen, name, nl);
                plen += nl;
            }
            if (valid) {
                payload[plen++] = 0;
                if (!patch_group6_text(mod, &enc->res, "StartVolumeName_str",
                                       payload, plen, error, error_cap)) ok = false;
                else *changed = true;
            } else ok = false;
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
    for (unsigned i = 0; i < plan->new_count && ok; ++i) {
        const ClassDest *d = &plan->dest[i];
        uint32_t dest = i + 1;
        uint8_t old_c = d->kind == 0 ? d->old_class : d->target_old;
        if (!old_c) continue;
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

static void quest_mapping_identity(RbEncounter *enc)
{
    memset(enc->quest_view_to_source, 0, sizeof(enc->quest_view_to_source));
    memset(enc->quest_source_to_view, 0, sizeof(enc->quest_source_to_view));
    memset(enc->quest_source_present, 0, sizeof(enc->quest_source_present));
    if (!enc->tab[RB_TAB_QUEST_FLOW].present) return;
    const RbTr2 *t = &enc->tab[RB_TAB_QUEST_FLOW].tr2;
    for (uint32_t r = 0; r < t->count; ++r) {
        uint32_t id = tr2_row_id(t, r);
        if (!id || id > 255) continue;
        enc->quest_source_present[id] = 1;
        enc->quest_view_to_source[id] = (uint8_t)id;
        enc->quest_source_to_view[id] = (uint8_t)id;
    }
}

uint32_t rb_game_quest_source_id(const RbEncounter *enc, uint32_t view_id)
{
    if (!enc || !view_id || view_id > 255) return 0;
    return enc->quest_view_to_source[view_id];
}

uint32_t rb_game_quest_view_id(const RbEncounter *enc, uint32_t source_id)
{
    if (!enc || !source_id || source_id > 255) return 0;
    return enc->quest_source_to_view[source_id];
}

uint32_t rb_game_quest_next_source_id(const RbEncounter *enc)
{
    if (!enc) return 1;
    for (unsigned id = 255; id >= 1; --id)
        if (enc->quest_source_present[id]) return id < 255 ? id + 1 : 0;
    return 1;
}

static void preview_filter_quest_flow(RbEncounter *enc, const RbEdit *edit, const ClassPlan *plan)
{
    if (!enc->tab[RB_TAB_QUEST_FLOW].present) return;
    memset(enc->quest_view_to_source, 0, sizeof(enc->quest_view_to_source));
    memset(enc->quest_source_to_view, 0, sizeof(enc->quest_source_to_view));
    memset(enc->quest_source_present, 0, sizeof(enc->quest_source_present));
    char err[128] = "";
    RbTr2 t = enc->tab[RB_TAB_QUEST_FLOW].tr2;
    int c_cls = rb_tr2_column(&t, "quest_flow_enemy_entry_class_id");
    int c_req = rb_tr2_column(&t, "quest_flow_start_reaching_quest_ids");
    int c_st = rb_tr2_column(&t, "quest_flow_start_reaching_quest_states");
    bool del_ref[256]; memset(del_ref, 0, sizeof(del_ref));
    for (uint32_t r = 0; r < t.count; ++r) {
        uint32_t id = tr2_row_id(&t, r);
        if (id && id < 256) enc->quest_source_present[id] = 1;
        if (id >= 256) continue;
        if (edit->deleted_quests[id]) { del_ref[id] = true; continue; }
        if (plan->active && c_cls >= 0 && !preview_quest_class_explicit(edit, id)) {
            uint32_t len = 0; const uint8_t *p = rb_tr2_cell(&t, c_cls, r, &len);
            if (p && len >= 1 && p[0] >= 1 && p[0] <= plan->old_count && !plan->map[p[0]])
                del_ref[id] = true;
        }
    }
    /* Decode synthetic added rows from override column 254. */
    RbQuestRowDef adds[RB_MAX_QUEST_ADDS];
    uint32_t add_ids[RB_MAX_QUEST_ADDS];
    unsigned add_n = 0;
    for (unsigned oi = 0; oi < edit->override_count && oi < RB_MAX_OVERRIDES; ++oi) {
        const RbOverride *ov = &edit->overrides[oi];
        if (ov->table != RB_TAB_QUEST_FLOW || ov->column != RB_QUEST_ADD_COLUMN ||
            ov->donor_mission || ov->donor_class) continue;
        uint32_t id = ov->row;
        if (!id || id > 255) continue;
        if (rb_tr2_row_index(&t, id) >= 0) continue;
        bool dup = false;
        for (unsigned ai = 0; ai < add_n; ++ai) if (add_ids[ai] == id) dup = true;
        if (dup || add_n >= RB_MAX_QUEST_ADDS) continue;
        RbQuestRowDef q;
        if (!rb_quest_row_decode(ov->value, ov->size, &q) || q.id != id) continue;
        adds[add_n] = q; add_ids[add_n++] = id;
    }
    for (unsigned a = 0; a < add_n; ++a)
        for (unsigned b = a + 1; b < add_n; ++b)
            if (add_ids[b] < add_ids[a]) {
                uint32_t ti = add_ids[a]; add_ids[a] = add_ids[b]; add_ids[b] = ti;
                RbQuestRowDef tq = adds[a]; adds[a] = adds[b]; adds[b] = tq;
            }
    for (unsigned a = 0; a < add_n; ++a) enc->quest_source_present[add_ids[a]] = 1;
    bool any_del = false;
    for (uint32_t r = 0; r < t.count; ++r) {
        uint32_t id = tr2_row_id(&t, r);
        if (id < 256 && del_ref[id]) any_del = true;
    }
    uint8_t id_map[256]; memset(id_map, 0, sizeof(id_map));
    unsigned next_id = 1;
    if (any_del) {
        for (uint32_t r = 0; r < t.count; ++r) {
            uint32_t id = tr2_row_id(&t, r);
            if (id < 256 && del_ref[id]) continue;
            if (next_id > 255) { quest_mapping_identity(enc); return; }
            if (id < 256) id_map[id] = (uint8_t)next_id;
            ++next_id;
        }
        for (unsigned a = 0; a < add_n; ++a) {
            if (next_id > 255) { quest_mapping_identity(enc); return; }
            id_map[add_ids[a]] = (uint8_t)next_id++;
        }
    } else {
        for (uint32_t r = 0; r < t.count; ++r) {
            uint32_t id = tr2_row_id(&t, r);
            if (id < 256) id_map[id] = (uint8_t)id;
        }
        for (unsigned a = 0; a < add_n; ++a) id_map[add_ids[a]] = (uint8_t)add_ids[a];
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
        bool explicit_cls = preview_quest_class_explicit(edit, id);
        uint32_t new_id = any_del ? (id < 256 ? id_map[id] : 0) : id;
        if (!new_id) { ok = false; break; }
        uint32_t idx = 0;
        if (!built_rows_add(&rows, new_id, &t, r, &idx)) { ok = false; break; }
        BuiltRow *row = &rows.rows[idx];
        if (id && id < 256 && new_id < 256) {
            enc->quest_source_to_view[id] = (uint8_t)new_id;
            enc->quest_view_to_source[new_id] = (uint8_t)id;
        }
        if (plan->has_delete && c_cls >= 0 && row->len[c_cls] >= 1 && !explicit_cls &&
            old_cls >= 1 && old_cls <= plan->old_count)
            row->cell[c_cls][0] = plan->map[old_cls];
        if (c_req >= 0 && c_st >= 0 && c_req < (int)rows.fields && c_st < (int)rows.fields &&
            row->len[c_req] && row->len[c_req] == row->len[c_st] && row->len[c_req] <= 6) {
            uint8_t req[6], st[6]; uint32_t n = 0;
            for (uint32_t k2 = 0; k2 < row->len[c_req] && k2 < 6; ++k2) {
                uint32_t qid = row->cell[c_req][k2];
                if (!qid) continue;
                if (qid >= 256) continue;
                if (del_ref[qid] || !id_map[qid]) continue;
                qid = id_map[qid];
                if (qid == new_id) continue;
                req[n] = (uint8_t)qid; st[n] = row->cell[c_st][k2]; ++n;
            }
            if (n != row->len[c_req] || any_del) {
                if (!built_row_set(row, c_req, req, n) || !built_row_set(row, c_st, st, n)) {
                    ok = false; break;
                }
            }
        }
    }
    for (unsigned a = 0; a < add_n && ok; ++a) {
        const RbQuestRowDef *q = &adds[a];
        uint32_t new_id = id_map[add_ids[a]];
        if (!new_id) { ok = false; break; }
        uint8_t ids[6], st[6]; uint32_t n = 0;
        for (unsigned k = 0; k < q->prereq_count && k < 6; ++k) {
            uint32_t qid = q->prereq_ids[k];
            if (!qid) continue;
            if (qid >= 256) { ok = false; break; }
            if (del_ref[qid]) continue;
            if (!id_map[qid]) { ok = false; break; }
            uint32_t mapped = id_map[qid];
            if (mapped == new_id) continue;
            ids[n] = (uint8_t)mapped; st[n] = q->prereq_states[k]; ++n;
        }
        if (!ok) break;
        if (!built_rows_add_quest(&rows, &t, new_id, q, ids, st, n, err, sizeof(err))) {
            ok = false; break;
        }
        if (new_id < 256) {
            enc->quest_source_to_view[add_ids[a]] = (uint8_t)new_id;
            enc->quest_view_to_source[new_id] = (uint8_t)add_ids[a];
        }
    }
    uint8_t *out = NULL; size_t out_len = 0;
    if (ok) ok = built_rows_build(&rows, &t, &out, &out_len);
    built_rows_free(&rows);
    if (!ok || !out) {
        free(out);
        quest_mapping_identity(enc);
        return;
    }
    free(enc->tab[RB_TAB_QUEST_FLOW].data);
    enc->tab[RB_TAB_QUEST_FLOW].data = out;
    enc->tab[RB_TAB_QUEST_FLOW].size = out_len;
    if (!rb_tr2_parse(out, out_len, &enc->tab[RB_TAB_QUEST_FLOW].tr2)) {
        free(out); enc->tab[RB_TAB_QUEST_FLOW].data = NULL; enc->tab[RB_TAB_QUEST_FLOW].size = 0;
        enc->tab[RB_TAB_QUEST_FLOW].present = false;
        memset(enc->quest_view_to_source, 0, sizeof(enc->quest_view_to_source));
        memset(enc->quest_source_to_view, 0, sizeof(enc->quest_source_to_view));
    }
}

bool rb_game_class_options(RbGame *g, uint16_t module_mission, const RbEdit *edit,
                           RbClassOption *out, unsigned capacity, unsigned *count,
                           char *error, size_t error_cap)
{
    if (!g || !edit || !out || !count || !capacity) return false;
    *count = 0;
    RbEncounter *enc = calloc(1, sizeof(*enc));
    if (!enc) { snprintf(error, error_cap, "Out of memory"); return false; }
    if (!rb_game_encounter_load(g, module_mission, enc, error, error_cap)) { free(enc); return false; }
    ClassPlan plan; memset(&plan, 0, sizeof(plan));
    uint32_t base_count = enc->tab[RB_TAB_EN_BASE].present ? enc->tab[RB_TAB_EN_BASE].tr2.count : 0;
    plan.old_count = (uint8_t)base_count;
    for (unsigned c = 1; c <= base_count; ++c) plan.map[c] = (uint8_t)c;
    bool ok = base_count <= RB_MAX_ENEMIES &&
        class_plan_add_edit(&plan, edit, base_count, error, error_cap) &&
        class_plan_finish(&plan, base_count, error, error_cap);
    if (!ok) { rb_game_encounter_free(enc); free(enc); return false; }
    if (!plan.active) {
        plan.new_count = (uint8_t)base_count;
        for (unsigned c = 1; c <= base_count; ++c) {
            ClassDest *d = &plan.dest[c - 1];
            memset(d, 0, sizeof(*d)); d->kind = 0; d->old_class = (uint8_t)c;
        }
    }
    DonorSlot *donors = calloc(13, sizeof(*donors));
    if (!donors) { rb_game_encounter_free(enc); free(enc); snprintf(error, error_cap, "Out of memory"); return false; }
    for (unsigned i = 0; i < plan.new_count && i < capacity && ok; ++i) {
        ClassDest *d = &plan.dest[i];
        RbClassOption *o = &out[i];
        memset(o, 0, sizeof(*o));
        o->kind = d->kind;
        o->old_class = d->kind == 0 ? d->old_class : d->target_old;
        o->donor_mission = d->donor_mission; o->donor_class = d->donor_class;
        const RbTr2 *base = NULL;
        uint32_t class_id = 0;
        if (d->kind == 1) {
            if (!load_donor_slot(g, d->donor_mission, d->donor_class, &donors[i], error, error_cap)) { ok = false; break; }
            base = &donors[i].enc.tab[RB_TAB_EN_BASE].tr2;
            class_id = d->donor_class;
        } else {
            base = &enc->tab[RB_TAB_EN_BASE].tr2;
            class_id = d->old_class;
        }
        int row = rb_tr2_row_index(base, class_id);
        if (row >= 0) {
            int ci = rb_tr2_column(base, "en_base_name");
            int cd = rb_tr2_column(base, "en_base_display_name");
            int cm = rb_tr2_column(base, "en_base_res_name");
            if (ci >= 0) rb_tr2_text(base, ci, (uint32_t)row, o->internal, sizeof(o->internal));
            if (cd >= 0) rb_tr2_text(base, cd, (uint32_t)row, o->display, sizeof(o->display));
            if (cm >= 0) rb_tr2_text(base, cm, (uint32_t)row, o->model, sizeof(o->model));
            int cf = rb_tr2_column(base, "en_base_family_id");
            int cl = rb_tr2_column(base, "en_base_entry_limit");
            uint32_t l = 0;
            const uint8_t *cb;
            if (cf >= 0) {
                cb = rb_tr2_cell(base, cf, (uint32_t)row, &l);
                if (cb && l >= 1) o->family = cb[0];
            }
            if (cl >= 0) {
                cb = rb_tr2_cell(base, cl, (uint32_t)row, &l);
                if (cb && l >= 1) o->limit = cb[0];
            }
            if (!o->internal[0]) snprintf(o->internal, sizeof(o->internal), "%s", o->display);
        }
        ++(*count);
    }
    for (unsigned i = 0; i < 13; ++i) if (donors[i].loaded) rb_game_encounter_free(&donors[i].enc);
    free(donors);
    rb_game_encounter_free(enc); free(enc);
    return ok;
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
                                   edit->overrides, edit->override_count, 0, 0, 0,
                                   err, sizeof(err))) {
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
    bool any_del = false, any_add = false;
    for (unsigned q = 0; q < 256; ++q) if (edit->deleted_quests[q]) any_del = true;
    for (unsigned i = 0; i < edit->override_count && i < RB_MAX_OVERRIDES; ++i)
        if (edit->overrides[i].table == RB_TAB_QUEST_FLOW &&
            edit->overrides[i].column == RB_QUEST_ADD_COLUMN &&
            !edit->overrides[i].donor_mission && !edit->overrides[i].donor_class) any_add = true;
    if (any_del || any_add || (plan.active && plan.has_delete))
        preview_filter_quest_flow(enc, edit, &plan);
    else
        quest_mapping_identity(enc);
    if (enc->tab[RB_TAB_EN_BASE].present) {
        RbTr2 *t = &enc->tab[RB_TAB_EN_BASE].tr2;
        int disp = rb_tr2_column(t, "en_base_display_name");
        int name = rb_tr2_column(t, "en_base_name");
        int model = rb_tr2_column(t, "en_base_res_name");
        enc->class_count = t->count < RB_MAX_ENEMIES ? t->count : RB_MAX_ENEMIES;
        for (unsigned r = 0; r < enc->class_count; ++r) {
            if (disp >= 0) rb_tr2_text(t, disp, r, enc->class_display[r], 64);
            if (name >= 0) rb_tr2_text(t, name, r, enc->class_internal[r], 64);
            if (model >= 0) rb_tr2_text(t, model, r, enc->class_model[r], 64);
            else snprintf(enc->class_model[r], 64, "%s", enc->class_internal[r]);
        }
    }
}

void rb_game_encounter_apply_scope(RbEncounter *enc, const RbEdit *edit,
                                   uint16_t donor_mission, uint16_t donor_class)
{
    if (!enc || !edit) return;
    for (int k = 0; k < RB_TABLE_COUNT; ++k) {
        if (!enc->tab[k].present) continue;
        bool any = false;
        for (unsigned i = 0; i < edit->override_count; ++i) {
            const RbOverride *ov = &edit->overrides[i];
            if (ov->table == k && ov->donor_mission == donor_mission &&
                ov->donor_class == donor_class &&
                (ov->locale == 0xFF || ov->locale == 0)) { any = true; break; }
        }
        if (!any) continue;
        char err[128] = "";
        if (rb_tr2_apply_overrides(&enc->tab[k].data, &enc->tab[k].size, k,
                                   edit->overrides, edit->override_count, 0,
                                   donor_mission, donor_class, err, sizeof(err))) {
            rb_tr2_parse(enc->tab[k].data, enc->tab[k].size, &enc->tab[k].tr2);
        } else log_warn("Scoped encounter override: %s", err);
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
    if (RB_FSEEK64(out, (long long)aligned, SEEK_SET)) return false;
    if (fwrite(data, 1, size, out) != size) return false;
    *pos = aligned + size;
    return true;
}
static bool copy_stream(FILE *src, FILE *dst, uint64_t *bytes)
{
    uint8_t *buf = malloc(65536);
    if (!buf) return false;
    if (RB_FSEEK64(src, 0, SEEK_SET)) { free(buf); return false; }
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
/* Some game modes preload their own copies of mission.kst (notably
 * god_m001_Title.res, referenced by PreLoadTr2_Tbl) and the Title archive also
 * carries its own default_db.res reference.  Patch every copy together so the
 * preloaded database never disagrees with default_db.res (otherwise custom
 * missions fail to boot or the game falls back to a previously loaded
 * mission). */
static bool patch_preloaded_kst_copy(RbGame *g, const RbRes *parent, const char *label,
                                     const uint32_t kst_blocks[RB_LOCALES],
                                     const size_t blob_lens[RB_LOCALES],
                                     const size_t new_sizes[RB_LOCALES],
                                     bool repoint_default_db, uint32_t block_db,
                                     size_t new_db_size, uint8_t **out_data, size_t *out_size,
                                     char *error, size_t error_cap)
{
    RbEntry pe;
    if (!rb_res_find(parent, 0, 0, label, &pe)) {
        snprintf(error, error_cap, "%s missing from parent resource", label);
        return false;
    }
    size_t orig_size = 0;
    uint8_t *orig = read_entry_bytes(g, &pe, &orig_size);
    if (!orig) { snprintf(error, error_cap, "Cannot read %s", label); return false; }
    Buf b = {0};
    if (!buf_append(&b, orig, orig_size)) {
        free(orig); snprintf(error, error_cap, "Out of memory"); return false;
    }
    free(orig);
    RbRes cr;
    if (!rb_res_parse(b.data, b.size, &cr)) {
        free(b.data); snprintf(error, error_cap, "Invalid %s Pres header", label); return false;
    }
    uint32_t tables = cr.shared ? 1u : cr.stored_tables;
    if (!tables || tables > RB_LOCALES) {
        free(b.data); snprintf(error, error_cap, "Unsupported %s locale tables", label); return false;
    }
    RbEntry entries[RB_LOCALES];
    memset(entries, 0, sizeof(entries));
    for (uint32_t l = 0; l < tables; ++l) {
        uint32_t lang = cr.shared ? 0 : l;
        if (!rb_res_find(&cr, lang, 2, "mission.kst", &entries[l])) {
            free(b.data); snprintf(error, error_cap, "%s has no mission.kst in locale %u", label, lang);
            return false;
        }
    }
    /* Patch-envelope resources (Title, Demo, Result) carry a master link and
     * selector-C offsets resolve through that master, so appended inline data
     * would be read from the wrong place (blockzip error).  Point the KST
     * entries at dedicated patch.rdp blocks instead. */
    for (uint32_t l = 0; l < tables; ++l) {
        uint32_t lang = cr.shared ? 0 : l;
        rb_res_patch(b.data, &entries[l], (6u << 28) | kst_blocks[lang],
                     (uint32_t)blob_lens[lang], (uint32_t)new_sizes[lang]);
    }
    if (repoint_default_db) {
        if (!rb_res_patch_all(b.data, &cr, 4, "default_db.res",
                              (6u << 28) | block_db, (uint32_t)new_db_size, (uint32_t)new_db_size)) {
            free(b.data); snprintf(error, error_cap, "%s default_db.res reference missing", label);
            return false;
        }
    }
    log_write("Preloaded mission.kst copy %s: %s, %u locale TOC entries -> patch blocks %u/%u/%u",
              label, repoint_default_db ? "3 KST + default_db" : "3 KST",
              (unsigned)tables, (unsigned)kst_blocks[0], (unsigned)kst_blocks[1],
              (unsigned)kst_blocks[2]);
    *out_data = b.data; *out_size = b.size;
    return true;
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


/* ---------------- Link Support Device support ---------------- */
static const char *const lsd_col_names[9] = {
    "lsd_start_time", "lsd_duration_time", "lsd_efficacy_id", "lsd_efficacy_param",
    "lsd_target_id", "lsd_target_param", "lsd_condition_id", "lsd_condition_param",
    "lsd_probability"
};
static bool lsd_columns(const RbTr2 *t, int cols[9])
{
    if (t->fields != 9) return false;
    for (int i = 0; i < 9; ++i) {
        cols[i] = rb_tr2_column(t, lsd_col_names[i]);
        if (cols[i] < 0) return false;
    }
    return true;
}
static int16_t rd16s(const uint8_t *p) { return (int16_t)(p[0] | (uint16_t)p[1] << 8); }
static bool lsd_effect_from_row(const RbTr2 *t, const int cols[9], uint32_t id, RbLsdEffect *e)
{
    memset(e, 0, sizeof(*e));
    int row = rb_tr2_row_index(t, id);
    if (row < 0) return false;
    int16_t v[8];
    for (int i = 0; i < 8; ++i) {
        uint32_t len = 0;
        const uint8_t *c = rb_tr2_cell(t, cols[i], (uint32_t)row, &len);
        if (!c || len < 2) return false;
        v[i] = rd16s(c);
    }
    uint32_t len = 0;
    const uint8_t *pc = rb_tr2_cell(t, cols[8], (uint32_t)row, &len);
    e->start_time = v[0]; e->duration_time = v[1];
    e->efficacy_id = v[2]; e->efficacy_param = v[3];
    e->target_id = v[4]; e->target_param = v[5];
    e->condition_id = v[6]; e->condition_param = v[7];
    e->probability = (pc && len) ? pc[0] : 100;
    return true;
}
static void kst_pool_text(const uint8_t *data, size_t size, uint32_t ptr, char *out, size_t cap)
{
    if (!out || !cap) return;
    out[0] = 0;
    if (ptr + 2 > size) return;
    uint16_t n = rd16g(data + ptr);
    if (ptr + 2 + (size_t)n > size) return;
    size_t copy = n;
    while (copy && data[ptr + 2 + copy - 1] == 0) --copy;
    if (copy >= cap) copy = cap - 1;
    memcpy(out, data + ptr + 2, copy);
    out[copy] = 0;
}
static bool read_result_resource(RbGame *g, uint8_t **out, size_t *out_size)
{
    RbEntry re;
    if (!rb_res_find(&g->game_res, 0, 0, "god_g998_Result.res", &re)) return false;
    *out = read_entry_bytes(g, &re, out_size);
    return *out != NULL;
}
bool rb_game_mission_lsd(RbGame *g, uint16_t mission_id, uint16_t out[2],
                         char *error, size_t error_cap)
{
    if (out) out[0] = out[1] = 0;
    RbEntry ke;
    if (!rb_res_find(&g->db_res, 0, 2, "mission.kst", &ke)) {
        snprintf(error, error_cap, "mission.kst missing");
        return false;
    }
    size_t sz = 0;
    uint8_t *raw = rb_res_read_inline(&g->db_res, &ke, &sz);
    RbKst kst;
    const uint8_t *row = NULL;
    if (!raw || !rb_kst_parse(raw, sz, &kst) || !rb_kst_row(&kst, mission_id, &row, NULL)) {
        free(raw);
        snprintf(error, error_cap, "Mission %u missing from mission.kst", mission_id);
        return false;
    }
    if (out) {
        out[0] = rd16g(row + 0xec);
        out[1] = rd16g(row + 0xee);
    }
    free(raw);
    return true;
}
static int lsd_choice_cmp(const void *a, const void *b)
{
    const RbLsdChoice *x = a, *y = b;
    int c = strcasecmp(x->name, y->name);
    if (c) return c;
    return x->id < y->id ? -1 : x->id > y->id ? 1 : 0;
}
bool rb_game_lsd_devices(RbGame *g, RbLsdChoice **out, unsigned *count,
                         char *error, size_t error_cap)
{
    *out = NULL; *count = 0;
    report_load("Loading Link Support Devices...", 0, 1);
    RbEntry ae;
    if (!rb_res_find(&g->menu_res, 0, 4, "article_nodbg.kst", &ae)) {
        snprintf(error, error_cap, "article_nodbg.kst missing from god_menu.res");
        return false;
    }
    size_t asz = 0;
    uint8_t *araw = read_res_payload(g, &g->menu_res, &ae, &asz);
    RbKst art;
    if (!araw || !rb_kst_parse(araw, asz, &art) || art.stride != 72) {
        free(araw);
        snprintf(error, error_cap, "Cannot parse article_nodbg.kst");
        return false;
    }
    uint8_t *rraw = NULL; size_t rsz = 0;
    if (!read_result_resource(g, &rraw, &rsz)) {
        free(araw);
        snprintf(error, error_cap, "Cannot read god_g998_Result.res");
        return false;
    }
    RbRes rres;
    if (!rb_res_parse(rraw, rsz, &rres)) {
        free(rraw); free(araw);
        snprintf(error, error_cap, "Invalid god_g998_Result.res");
        return false;
    }
    RbEntry le;
    if (!rb_res_find(&rres, 0, 2, "lsd.tr2", &le)) {
        free(rraw); free(araw);
        snprintf(error, error_cap, "lsd.tr2 missing from Result");
        return false;
    }
    size_t lsz = 0;
    uint8_t *lraw = read_res_payload(g, &rres, &le, &lsz);
    RbTr2 ltab; int lcols[9];
    if (!lraw || !rb_tr2_parse(lraw, lsz, &ltab) || !lsd_columns(&ltab, lcols)) {
        free(lraw); free(rraw); free(araw);
        snprintf(error, error_cap, "Cannot parse lsd.tr2");
        return false;
    }
    uint8_t *sraw = NULL; size_t ssz = 0; RbTr2 stab; bool have_str = false; int strcol = -1;
    RbEntry se;
    if (rb_res_find(&rres, 0, 2, "data-GameData-game-db-lsd-Tr2-lsd_str.tr2", &se)) {
        sraw = read_res_payload(g, &rres, &se, &ssz);
        if (sraw && rb_tr2_parse(sraw, ssz, &stab)) {
            strcol = rb_tr2_column(&stab, "lsd_str_text");
            have_str = strcol >= 0;
        }
    }
    unsigned cap = art.count ? art.count : 1;
    RbLsdChoice *list = calloc(cap, sizeof(*list));
    if (!list) {
        free(sraw); free(lraw); free(rraw); free(araw);
        snprintf(error, error_cap, "Out of memory");
        return false;
    }
    unsigned n = 0;
    size_t pool = (size_t)art.rows_off + (size_t)art.count * 72;
    for (uint32_t r = 0; r < art.count; ++r) {
        const uint8_t *row = art.data + art.rows_off + (size_t)r * 72;
        if (rd16g(row + 2) != 21) continue;
        RbLsdChoice *c = &list[n];
        c->id = rd16g(row);
        uint32_t nptr = rd32g(row + 0x1c);
        if (nptr >= pool && nptr < art.size - 2) kst_pool_text(art.data, art.size, nptr, c->name, sizeof(c->name));
        if (!c->name[0]) snprintf(c->name, sizeof(c->name), "Device %u", c->id);
        if (have_str) {
            int sr = rb_tr2_row_index(&stab, c->id);
            if (sr >= 0) rb_tr2_text(&stab, strcol, (uint32_t)sr, c->description, sizeof(c->description));
        }
        for (int j = 0; j < 7; ++j) c->device.attack[j] = rd16s(row + 0x20 + 2 * j);
        c->effect_count = 0;
        for (int j = 0; j < 3; ++j) {
            uint16_t eid = rd16g(row + 0x3e + 2 * j);
            c->effect_id[j] = eid;
            if (eid) {
                lsd_effect_from_row(&ltab, lcols, eid, &c->device.effects[j]);
                c->effect_count = (uint8_t)(j + 1);
            }
        }
        c->device.effect_count = c->effect_count;
        ++n;
    }
    free(sraw); free(lraw); free(rraw); free(araw);
    qsort(list, n, sizeof(*list), lsd_choice_cmp);
    *out = list; *count = n;
    report_load("Link Support Devices ready", 1, 1);
    return true;
}
void rb_game_lsd_devices_free(RbLsdChoice *list) { free(list); }

static bool mission_row_copy(RbGame *g, uint16_t mission_id, uint8_t row_out[312],
                             char *error, size_t error_cap)
{
    RbEntry ke;
    if (!rb_res_find(&g->db_res, 0, 2, "mission.kst", &ke)) {
        snprintf(error, error_cap, "mission.kst missing"); return false;
    }
    size_t sz = 0;
    uint8_t *raw = rb_res_read_inline(&g->db_res, &ke, &sz);
    RbKst kst; const uint8_t *row = NULL;
    if (!raw || !rb_kst_parse(raw, sz, &kst) || !rb_kst_row(&kst, mission_id, &row, NULL)) {
        free(raw); snprintf(error, error_cap, "Mission %u missing from mission.kst", mission_id);
        return false;
    }
    memcpy(row_out, row, 312);
    free(raw);
    return true;
}
bool rb_game_mission_rewards(RbGame *g, uint16_t mission_id, uint16_t ids[32],
                             uint8_t weights[32], uint8_t quantities[32], uint8_t extra[32],
                             char *error, size_t error_cap)
{
    uint8_t row[312];
    if (!mission_row_copy(g, mission_id, row, error, error_cap)) return false;
    for (int i = 0; i < 32; ++i) {
        ids[i] = rd16g(row + 0x1c + i * 2);
        weights[i] = row[0x5c + i];
        quantities[i] = row[0x7c + i];
        extra[i] = row[0x9c + i];
    }
    return true;
}
bool rb_game_mission_icons(RbGame *g, uint16_t mission_id, uint16_t *count,
                           uint16_t icons[RB_MAX_ICONS], char *error, size_t error_cap)
{
    if (count) *count = 0;
    RbEntry ke;
    if (!rb_res_find(&g->db_res, 0, 2, "mission.kst", &ke)) {
        snprintf(error, error_cap, "mission.kst missing"); return false;
    }
    size_t sz = 0;
    uint8_t *raw = rb_res_read_inline(&g->db_res, &ke, &sz);
    RbKst kst; const uint8_t *row = NULL;
    if (!raw || !rb_kst_parse(raw, sz, &kst) || !rb_kst_row(&kst, mission_id, &row, NULL)) {
        free(raw); snprintf(error, error_cap, "Mission %u missing from mission.kst", mission_id);
        return false;
    }
    uint32_t ptr = rd32g(row + 0x11c);
    unsigned n = 0;
    if (ptr + 2 <= sz) {
        n = rd16g(raw + ptr);
        for (unsigned i = 0; i < n && i < RB_MAX_ICONS; ++i)
            if (ptr + 2 + (i + 1) * 2 <= sz)
                icons[i] = rd16g(raw + ptr + 2 + i * 2);
    }
    if (n > RB_MAX_ICONS) n = RB_MAX_ICONS;
    if (count) *count = (uint16_t)n;
    free(raw);
    return true;
}

bool rb_game_mission_enemy_icons(RbGame *g, uint16_t mission_id, uint8_t *count,
                                 uint8_t icons[5], char *error, size_t error_cap)
{
    uint8_t row[312];
    if (!mission_row_copy(g, mission_id, row, error, error_cap)) return false;
    unsigned n = row[0xf8];
    if (n > 5) n = 5;
    if (count) *count = (uint8_t)n;
    for (unsigned i = 0; i < 5; ++i) icons[i] = (i < n && row[0xf9 + i] <= 96) ? row[0xf9 + i] : 0;
    return true;
}

bool rb_game_mission_player_count(RbGame *g, uint16_t mission_id, uint8_t *player_count,
                                  char *error, size_t error_cap)
{
    if (!g || !player_count) return false;
    RbEntry ke;
    if (!rb_res_find(&g->db_res, 0, 2, "mission.kst", &ke)) {
        snprintf(error, error_cap, "mission.kst missing"); return false;
    }
    size_t sz = 0;
    uint8_t *raw = rb_res_read_inline(&g->db_res, &ke, &sz);
    RbKst kst; const uint8_t *row = NULL;
    if (!raw || !rb_kst_parse(raw, sz, &kst) || !rb_kst_row(&kst, mission_id, &row, NULL)) {
        free(raw);
        snprintf(error, error_cap, "Mission %u missing from mission.kst", mission_id);
        return false;
    }
    uint32_t ptr = rd32g(row + 0x11c);
    if (ptr + 2 > sz) {
        free(raw);
        snprintf(error, error_cap, "Mission %u has an invalid support roster pointer", mission_id);
        return false;
    }
    uint16_t roster = rd16g(raw + ptr);
    /* Stock solo missions have an empty +0x11c support roster; populated rows
     * are the 4-player / support-NPC party form. */
    *player_count = roster ? 4 : 1;
    free(raw);
    return true;
}

static int article_cmp(const void *a, const void *b)
{
    const RbArticle *x = a, *y = b;
    return x->id < y->id ? -1 : x->id > y->id ? 1 : 0;
}
bool rb_game_articles(RbGame *g, RbArticle **out, unsigned *count,
                      char *error, size_t error_cap)
{
    *out = NULL; *count = 0;
    report_load("Loading article database...", 0, 2);
    RbEntry ae;
    if (!rb_res_find(&g->menu_res, 0, 4, "article_nodbg.kst", &ae)) {
        snprintf(error, error_cap, "article_nodbg.kst missing from god_menu.res");
        return false;
    }
    size_t asz = 0;
    uint8_t *araw = read_res_payload(g, &g->menu_res, &ae, &asz);
    RbKst art;
    if (!araw || !rb_kst_parse(araw, asz, &art) || art.stride != 72) {
        free(araw);
        snprintf(error, error_cap, "Cannot parse article_nodbg.kst");
        return false;
    }
    RbArticle *list = calloc(art.count ? art.count : 1, sizeof(*list));
    if (!list) { free(araw); snprintf(error, error_cap, "Out of memory"); return false; }
    unsigned n = 0;
    report_load("Loading article database...", 1, 2);
    for (uint32_t r = 0; r < art.count; ++r) {
        const uint8_t *row = art.data + art.rows_off + (size_t)r * 72;
        RbArticle *a = &list[n];
        a->id = rd16g(row);
        a->type = (uint8_t)rd16g(row + 2);
        uint32_t nptr = rd32g(row + 0x1c);
        if (nptr < art.size - 2) kst_pool_text(art.data, art.size, nptr, a->name, sizeof(a->name));
        if (!a->name[0]) snprintf(a->name, sizeof(a->name), "Article %u", a->id);
        ++n;
    }
    free(araw);
    qsort(list, n, sizeof(*list), article_cmp);
    *out = list; *count = n;
    report_load("Loading article database...", 2, 2);
    return true;
}
void rb_game_articles_free(RbArticle *list) { free(list); }
typedef struct {
    unsigned edit_index;
    int slot;
    uint16_t article_id;
    uint16_t lsd_ids[3];
    uint8_t effect_count;
    const RbLsdDevice *dev;
} LsdDevicePlan;

static bool validate_lsd_device(const RbEdit *ed, int slot, char *error, size_t cap)
{
    const RbLsdDevice *d = &ed->lsd[slot];
    if (d->effect_count < 1 || d->effect_count > 3) {
        snprintf(error, cap, "Custom Link Support Device %d needs 1..3 effects", slot + 1);
        return false;
    }
    for (int i = 0; i < 7; ++i) {
        if (d->attack[i] < -1000 || d->attack[i] > 1000) {
            snprintf(error, cap, "Device %d attack value %d is outside -1000..1000", slot + 1, i + 1);
            return false;
        }
    }
    int mission_time = ed->time ? (int)ed->time : 5999;
    for (int i = 0; i < d->effect_count; ++i) {
        const RbLsdEffect *e = &d->effects[i];
        if (e->start_time < 0 || e->start_time >= mission_time) {
            snprintf(error, cap, "Device %d effect %d start must be 0..%d seconds", slot + 1, i + 1, mission_time - 1);
            return false;
        }
        if (e->duration_time != -1 && (e->duration_time < 1 || e->duration_time > 5999)) {
            snprintf(error, cap, "Device %d effect %d duration must be 1..5999 or -1", slot + 1, i + 1);
            return false;
        }
        if (e->efficacy_id < 1 || e->efficacy_id > 26) {
            snprintf(error, cap, "Device %d effect %d efficacy must be 1..26", slot + 1, i + 1);
            return false;
        }
        if (e->efficacy_param < -1000 || e->efficacy_param > 30000) {
            snprintf(error, cap, "Device %d effect %d efficacy parameter must be -1000..30000", slot + 1, i + 1);
            return false;
        }
        if (e->target_id < 1 || e->target_id > 5) {
            snprintf(error, cap, "Device %d effect %d target must be 1..5", slot + 1, i + 1);
            return false;
        }
        if (e->target_param < -1 || e->target_param > 5) {
            snprintf(error, cap, "Device %d effect %d target parameter must be -1..5", slot + 1, i + 1);
            return false;
        }
        if (e->condition_id < 0 || e->condition_id > 11) {
            snprintf(error, cap, "Device %d effect %d condition must be 0..11", slot + 1, i + 1);
            return false;
        }
        if (e->condition_param < -1 || e->condition_param > 100) {
            snprintf(error, cap, "Device %d effect %d condition parameter must be -1..100", slot + 1, i + 1);
            return false;
        }
        if (e->probability < 1 || e->probability > 100) {
            snprintf(error, cap, "Device %d effect %d probability must be 1..100", slot + 1, i + 1);
            return false;
        }
    }
    return true;
}

static bool plan_lsd_edits(RbGame *g, const RbEdit *edits, unsigned edit_count,
                           LsdDevicePlan *plans, unsigned *plan_count,
                           uint16_t overrides[RB_MAX_EDITS][2],
                           char *error, size_t error_cap)
{
    *plan_count = 0;
    for (unsigned i = 0; i < edit_count; ++i) {
        overrides[i][0] = 0xFFFFu; overrides[i][1] = 0xFFFFu;
    }
    bool need_custom = false;
    for (unsigned i = 0; i < edit_count; ++i) {
        if (!edits[i].lsd_dirty) continue;
        for (int s = 0; s < 2; ++s) {
            if (edits[i].lsd_custom[s]) {
                if (!validate_lsd_device(&edits[i], s, error, error_cap)) return false;
                need_custom = true;
            }
        }
    }
    if (need_custom) {
        RbEntry ae;
        if (!rb_res_find(&g->menu_res, 0, 4, "article_nodbg.kst", &ae)) {
            snprintf(error, error_cap, "article_nodbg.kst missing from god_menu.res"); return false;
        }
        size_t asz = 0;
        uint8_t *araw = read_res_payload(g, &g->menu_res, &ae, &asz);
        RbKst art;
        if (!araw || !rb_kst_parse(araw, asz, &art) || art.stride != 72) {
            free(araw); snprintf(error, error_cap, "Cannot parse article_nodbg.kst"); return false;
        }
        uint32_t candidate = art.max_id;
        for (unsigned i = 0; i < edit_count; ++i) {
            if (!edits[i].lsd_dirty) continue;
            for (int s = 0; s < 2; ++s) {
                if (!edits[i].lsd_custom[s]) continue;
                while (candidate && rb_kst_row(&art, (uint16_t)candidate, NULL, NULL)) --candidate;
                if (!candidate) {
                    free(araw); snprintf(error, error_cap, "No free article ID for custom device"); return false;
                }
                LsdDevicePlan *pl = &plans[(*plan_count)++];
                memset(pl, 0, sizeof(*pl));
                pl->edit_index = i; pl->slot = s;
                pl->article_id = (uint16_t)candidate--;
                pl->effect_count = edits[i].lsd[s].effect_count;
                pl->dev = &edits[i].lsd[s];
            }
        }
        free(araw);
    }
    for (unsigned i = 0; i < edit_count; ++i) {
        if (!edits[i].lsd_dirty) continue;
        for (int s = 0; s < 2; ++s) {
            if (!edits[i].lsd_custom[s]) overrides[i][s] = edits[i].lsd_device[s];
            else {
                for (unsigned p = 0; p < *plan_count; ++p)
                    if (plans[p].edit_index == i && plans[p].slot == s) overrides[i][s] = plans[p].article_id;
            }
        }
    }
    return true;
}

typedef struct { uint32_t id; int src_row; int plan_idx; } ArtRowRef;
static int art_row_cmp(const void *a, const void *b)
{
    const ArtRowRef *x = a, *y = b;
    return x->id < y->id ? -1 : x->id > y->id ? 1 : 0;
}
static bool article_kst_add_devices(const uint8_t *orig, size_t orig_size,
                                    const LsdDevicePlan *plans, unsigned plan_count,
                                    uint8_t **out, size_t *out_size,
                                    char *error, size_t error_cap)
{
    *out = NULL; *out_size = 0;
    if (!orig || orig_size < 32 || memcmp(orig, "kst1", 4)) {
        snprintf(error, error_cap, "Invalid article KST header"); return false;
    }
    uint32_t stride = rd32g(orig + 8), count = rd32g(orig + 12);
    uint32_t bm = rd32g(orig + 16), rows_off = rd32g(orig + 20);
    if (stride != 72 || bm < 24 || bm + 8 > rows_off || rows_off > orig_size) {
        snprintf(error, error_cap, "Unexpected article KST layout"); return false;
    }
    uint32_t pages = rd32g(orig + bm), max_id = rd32g(orig + bm + 4);
    size_t pool = (size_t)rows_off + (size_t)count * stride;
    if (pages != 1 + max_id / 256 || bm + 8 + (size_t)pages * 36 > rows_off || pool > orig_size) {
        snprintf(error, error_cap, "Invalid article KST bitmap"); return false;
    }
    uint32_t total = count + plan_count;
    ArtRowRef *refs = calloc(total ? total : 1, sizeof(*refs));
    if (!refs) { snprintf(error, error_cap, "Out of memory"); return false; }
    for (uint32_t r = 0; r < count; ++r) {
        refs[r].id = rd16g(orig + rows_off + (size_t)r * stride);
        refs[r].src_row = (int)r; refs[r].plan_idx = -1;
    }
    for (unsigned p = 0; p < plan_count; ++p) {
        refs[count + p].id = plans[p].article_id;
        refs[count + p].src_row = -1; refs[count + p].plan_idx = (int)p;
        if (plans[p].article_id == 0 || plans[p].article_id > max_id) {
            free(refs); snprintf(error, error_cap, "Custom article ID %u outside KST bitmap", plans[p].article_id); return false;
        }
    }
    qsort(refs, total, sizeof(*refs), art_row_cmp);
    for (uint32_t i = 1; i < total; ++i) {
        if (refs[i].id == refs[i - 1].id) {
            snprintf(error, error_cap, "Duplicate article ID %u", refs[i].id);
            free(refs); return false;
        }
    }
    int tmpl = -1;
    for (uint32_t i = 0; i < total; ++i) {
        if (refs[i].id == 34 && refs[i].src_row >= 0) { tmpl = refs[i].src_row; break; }
    }
    if (tmpl < 0) {
        for (uint32_t r = 0; r < count; ++r) {
            const uint8_t *row = orig + rows_off + (size_t)r * stride;
            if (rd16g(row + 2) == 21) { tmpl = (int)r; break; }
        }
    }
    if (tmpl < 0) {
        free(refs); snprintf(error, error_cap, "No device template article found"); return false;
    }
    const char *name = "Custom Device";
    size_t name_len = strlen(name) + 1;
    size_t delta_rows = (size_t)plan_count * stride;
    size_t name_at = orig_size + delta_rows;
    size_t new_size = name_at + 2 + name_len;
    uint8_t *buf = calloc(1, new_size);
    if (!buf) { free(refs); snprintf(error, error_cap, "Out of memory"); return false; }
    memcpy(buf, orig, rows_off);
    wr32g(buf + 12, total);
    uint8_t *bmout = buf + bm;
    wr32g(bmout, pages); wr32g(bmout + 4, max_id);
    memset(bmout + 8, 0, (size_t)pages * 36);
    uint32_t idx = 0;
    for (uint32_t page = 0; page < pages; ++page) {
        uint8_t *pg = bmout + 8 + (size_t)page * 36;
        wr32g(pg, idx);
        while (idx < total && (refs[idx].id >> 8) == page) {
            uint32_t within = refs[idx].id & 255;
            uint32_t word = within >> 5, bitpos = 31 - (within & 31);
            uint8_t *mp = pg + 4 + word * 4;
            wr32g(mp, rd32g(mp) | (1u << bitpos));
            ++idx;
        }
    }
    if (idx != total) {
        free(buf); free(refs);
        snprintf(error, error_cap, "Article KST bitmap page overflow"); return false;
    }
    memcpy(buf + pool + delta_rows, orig + pool, orig_size - pool);
    wr16g(buf + name_at, (uint16_t)name_len);
    memcpy(buf + name_at + 2, name, name_len);
    const uint8_t *trow = orig + rows_off + (size_t)tmpl * stride;
    for (uint32_t i = 0; i < total; ++i) {
        uint8_t *dst = buf + rows_off + (size_t)i * stride;
        if (refs[i].src_row >= 0) {
            const uint8_t *src = orig + rows_off + (size_t)refs[i].src_row * stride;
            memcpy(dst, src, stride);
            uint32_t p = rd32g(dst + 0x1c);
            if (p < pool || p >= orig_size) {
                snprintf(error, error_cap, "Article row %u has invalid name pointer", refs[i].id);
                free(buf); free(refs); return false;
            }
            wr32g(dst + 0x1c, (uint32_t)(p + delta_rows));
        } else {
            const LsdDevicePlan *pl = &plans[refs[i].plan_idx];
            memcpy(dst, trow, stride);
            wr16g(dst, (uint16_t)refs[i].id);
            wr32g(dst + 0x1c, (uint32_t)name_at);
            for (int j = 0; j < 7; ++j) wr16g(dst + 0x20 + 2 * j, (uint16_t)pl->dev->attack[j]);
            for (int j = 0; j < 3; ++j) {
                uint16_t eid = (j < pl->effect_count) ? pl->lsd_ids[j] : 0;
                wr16g(dst + 0x3e + 2 * j, eid);
            }
        }
    }
    free(refs);
    *out = buf; *out_size = new_size;
    return true;
}

static bool lsd_table_build(const uint8_t *orig, size_t orig_size,
                            LsdDevicePlan *plans, unsigned plan_count,
                            uint8_t **out, size_t *out_size,
                            char *error, size_t error_cap)
{
    *out = NULL; *out_size = 0;
    if (!orig || !orig_size) { snprintf(error, error_cap, "Missing lsd.tr2"); return false; }
    uint8_t *work = malloc(orig_size);
    if (!work) { snprintf(error, error_cap, "Out of memory"); return false; }
    memcpy(work, orig, orig_size);
    RbTr2 t; int cols[9];
    if (!rb_tr2_parse(work, orig_size, &t) || !lsd_columns(&t, cols)) {
        free(work); snprintf(error, error_cap, "Cannot parse lsd.tr2"); return false;
    }
    uint32_t next_id = 1;
    for (uint32_t r = 0; r < t.count; ++r) {
        uint32_t id = tr2_row_id(&t, r);
        if (id >= next_id) next_id = id + 1;
    }
    BuiltRows rows; memset(&rows, 0, sizeof(rows));
    bool ok = true;
    for (uint32_t r = 0; r < t.count && ok; ++r)
        ok = built_rows_add(&rows, tr2_row_id(&t, r), &t, r, NULL);
    for (unsigned p = 0; p < plan_count && ok; ++p) {
        LsdDevicePlan *pl = &plans[p];
        pl->lsd_ids[0] = pl->lsd_ids[1] = pl->lsd_ids[2] = 0;
        for (int j = 0; j < pl->effect_count && ok; ++j) {
            if (next_id > 65535) { ok = false; break; }
            uint32_t row_id = next_id++;
            pl->lsd_ids[j] = (uint16_t)row_id;
            const RbLsdEffect *e = &pl->dev->effects[j];
            uint8_t buf[9][4]; memset(buf, 0, sizeof(buf));
            const uint8_t *cells[RB_TR2_MAX_COLUMNS]; uint32_t lens[RB_TR2_MAX_COLUMNS];
            memset(cells, 0, sizeof(cells)); memset(lens, 0, sizeof(lens));
            for (int c = 0; c < 9; ++c) {
                cells[c] = buf[c];
                if (c == 8) {
                    buf[c][0] = e->probability; lens[c] = 1;
                } else {
                    int16_t v = 0;
                    if (c == 0) v = e->start_time;
                    else if (c == 1) v = e->duration_time;
                    else if (c == 2) v = e->efficacy_id;
                    else if (c == 3) v = e->efficacy_param;
                    else if (c == 4) v = e->target_id;
                    else if (c == 5) v = e->target_param;
                    else if (c == 6) v = e->condition_id;
                    else v = e->condition_param;
                    wr16g(buf[c], (uint16_t)v);
                    lens[c] = 2;
                }
            }
            ok = built_rows_add_values(&rows, row_id, t.fields, cells, lens);
        }
    }
    uint8_t *built = NULL; size_t built_len = 0;
    if (ok) ok = built_rows_build(&rows, &t, &built, &built_len);
    built_rows_free(&rows);
    free(work);
    if (!ok) {
        free(built);
        snprintf(error, error_cap, "Cannot rebuild lsd.tr2"); return false;
    }
    *out = built; *out_size = built_len;
    return true;
}

static bool lsd_str_build(const uint8_t *orig, size_t orig_size,
                          const LsdDevicePlan *plans, unsigned plan_count,
                          uint8_t **out, size_t *out_size,
                          char *error, size_t error_cap)
{
    *out = NULL; *out_size = 0;
    if (!orig || !orig_size) { snprintf(error, error_cap, "Missing lsd_str.tr2"); return false; }
    uint8_t *work = malloc(orig_size);
    if (!work) { snprintf(error, error_cap, "Out of memory"); return false; }
    memcpy(work, orig, orig_size);
    RbTr2 t;
    if (!rb_tr2_parse(work, orig_size, &t)) {
        free(work); snprintf(error, error_cap, "Cannot parse lsd_str.tr2"); return false;
    }
    int col = rb_tr2_column(&t, "lsd_str_text");
    if (col < 0 || t.fields != 1) {
        free(work); snprintf(error, error_cap, "Unexpected lsd_str.tr2 schema"); return false;
    }
    BuiltRows rows; memset(&rows, 0, sizeof(rows));
    bool ok = true;
    for (uint32_t r = 0; r < t.count && ok; ++r)
        ok = built_rows_add(&rows, tr2_row_id(&t, r), &t, r, NULL);
    static const char desc[] = "Custom Link Support Device.";
    for (unsigned p = 0; p < plan_count && ok; ++p) {
        const uint8_t *cells[RB_TR2_MAX_COLUMNS]; uint32_t lens[RB_TR2_MAX_COLUMNS];
        memset(cells, 0, sizeof(cells)); memset(lens, 0, sizeof(lens));
        cells[0] = (const uint8_t *)desc; lens[0] = (uint32_t)sizeof(desc);
        ok = built_rows_add_values(&rows, plans[p].article_id, t.fields, cells, lens);
    }
    uint8_t *built = NULL; size_t built_len = 0;
    if (ok) ok = built_rows_build(&rows, &t, &built, &built_len);
    built_rows_free(&rows);
    free(work);
    if (!ok) {
        free(built); snprintf(error, error_cap, "Cannot rebuild lsd_str.tr2"); return false;
    }
    *out = built; *out_size = built_len;
    return true;
}

static bool kst_row_is_custom_clone(const RbKst *kst, uint16_t id)
{
    const uint8_t *row = NULL;
    if (id > kst->max_id || !rb_kst_row(kst, id, &row, NULL)) return false;
    return row[4] == 2 && row[5] == 4 && rd16g(row + 0xf0) == 7;
}
/* Rewrite MissionModuleID_tbl in every stored language table while inserting
 * new module-slot words directly after its inline array.  god_game.res is a
 * master-linked patch envelope: selectors C/D in groups 5/6 resolve against
 * the local directory-region copy, and that copy is sized by data_start.
 * Appending words past the old directory without growing/rebuilding every
 * table left clone rows pointing at unrelated bytes.  We insert the new words
 * inside each language table, shift the remaining directory bytes, and update
 * all three TOC tables' group/TOC/name pointers plus header descriptors. */
static bool extend_mission_module_table(Buf *game, const uint32_t *orig_words,
                                        uint32_t orig_module_count,
                                        const ClonePlan *clones, unsigned clone_count,
                                        char *error, size_t error_cap)
{
    if (!game || !game->data || !clone_count) return true;
    if (game->size < 0x40 || memcmp(game->data, "Pres", 4)) {
        snprintf(error, error_cap, "Invalid god_game.res Pres header");
        return false;
    }
    RbRes oldres;
    if (!rb_res_parse(game->data, game->size, &oldres)) {
        snprintf(error, error_cap, "Cannot parse god_game.res directory");
        return false;
    }
    if (oldres.shared || oldres.stored_tables < 1 || oldres.stored_tables > 6 ||
        oldres.stored_tables != oldres.total_languages || oldres.data != game->data) {
        /* PCSE00789 stores 3 independent locale tables in god_game.res. */
        if (oldres.shared || oldres.stored_tables != oldres.total_languages) {
            snprintf(error, error_cap, "Unsupported god_game.res multi-language layout");
            return false;
        }
    }
    if (oldres.size != oldres.data_start) {
        snprintf(error, error_cap, "god_game.res is not a directory-only patch envelope");
        return false;
    }
    uint32_t tables = oldres.stored_tables;
    if (tables > 6) { snprintf(error, error_cap, "Too many god_game.res locale tables"); return false; }
    uint32_t desired = orig_module_count + clone_count;
    uint32_t ins[6] = {0}, extra_bytes[6] = {0}, target_toc[6] = {0};
    uint32_t target_rel[6] = {0}, target_tag[6] = {0};
    uint8_t *newdata = NULL;
    bool ok = true;
    for (uint32_t ti = 0; ti < tables && ok; ++ti) {
        RbEntry e;
        if (!rb_res_find(&oldres, ti, 5, "MissionModuleID_tbl", &e)) {
            snprintf(error, error_cap, "MissionModuleID_tbl missing in locale table %u", ti);
            ok = false; break;
        }
        uint32_t tag = e.location >> 28, rel = e.location & 0x0FFFFFFFu;
        if ((tag != 11 && tag != 12 && tag != 13) || rel >= oldres.data_start) {
            snprintf(error, error_cap, "MissionModuleID_tbl locale %u is not an inline group-5 table", ti);
            ok = false; break;
        }
        if (e.units < orig_module_count) {
            snprintf(error, error_cap, "MissionModuleID_tbl locale %u is truncated", ti);
            ok = false; break;
        }
        uint32_t extra_words = desired > e.units ? desired - e.units : 0;
        extra_bytes[ti] = (uint32_t)(((uint64_t)extra_words * 4u + 15u) & ~(uint64_t)15u);
        ins[ti] = rel + e.units * 4u;
        target_toc[ti] = e.toc_off;
        target_rel[ti] = rel;
        target_tag[ti] = tag;
        if ((uint64_t)ins[ti] > oldres.data_start) {
            snprintf(error, error_cap, "MissionModuleID_tbl locale %u extends past directory", ti);
            ok = false; break;
        }
    }
    if (!ok) return false;
    uint64_t total_extra = 0;
    for (uint32_t ti = 0; ti < tables; ++ti) total_extra += extra_bytes[ti];
    if (game->size + total_extra > 64 * 1024 * 1024) {
        snprintf(error, error_cap, "god_game.res directory grew too large");
        return false;
    }
    size_t new_size = game->size + (size_t)total_extra;
    newdata = calloc(1, new_size ? new_size : 1);
    if (!newdata) {
        snprintf(error, error_cap, "Out of memory");
        return false;
    }
    /* Rebuild directory buffer with zeroed insertion gaps at each locale's
     * MissionModuleID_tbl tail (tables are in ascending file order). */
    size_t old_at = 0, new_at = 0;
    for (uint32_t ti = 0; ti < tables && ok; ++ti) {
        if (ins[ti] < old_at || ins[ti] > game->size) { ok = false; break; }
        size_t n = (size_t)ins[ti] - old_at;
        if (n) memcpy(newdata + new_at, game->data + old_at, n);
        new_at += n; old_at = ins[ti];
        new_at += extra_bytes[ti];
    }
    if (ok) {
        if (old_at > game->size) ok = false;
        else {
            size_t n = game->size - old_at;
            if (n) memcpy(newdata + new_at, game->data + old_at, n);
            new_at += n;
        }
    }
    if (!ok || new_at != new_size) {
        free(newdata);
        snprintf(error, error_cap, "Cannot expand god_game.res locale tables");
        return false;
    }
    /* Map an old absolute directory-region offset to its new position. */
    #define MAP_OFF(o) ({ size_t _o = (size_t)(o); uint64_t _sh = 0; \
        for (uint32_t _ti = 0; _ti < tables; ++_ti) \
            if ((uint64_t)_o >= ins[_ti]) _sh += extra_bytes[_ti]; \
        (uint32_t)(_o + _sh); })
    /* Header: growth of directory/payload boundary and table descriptors. */
    wr32g(newdata + 0x10, (uint32_t)(oldres.data_start + total_extra));
    for (uint32_t ti = 0; ti < tables; ++ti) {
        wr32g(newdata + 0x20 + ti * 8, MAP_OFF(oldres.table_off[ti]));
        wr32g(newdata + 0x24 + ti * 8, oldres.table_size[ti] + extra_bytes[ti]);
    }
    for (uint32_t ti = 0; ti < tables && ok; ++ti) {
        uint32_t tab_old = oldres.table_off[ti];
        uint32_t tab_new = MAP_OFF(tab_old);
        for (int g = 0; g < 8 && ok; ++g) {
            uint32_t dir_old = rd32g(game->data + tab_old + (uint32_t)g * 8);
            uint32_t count = rd32g(game->data + tab_old + (uint32_t)g * 8 + 4);
            uint32_t dir_new = dir_old ? MAP_OFF(dir_old) : 0;
            wr32g(newdata + tab_new + (uint32_t)g * 8, dir_new);
            wr32g(newdata + tab_new + (uint32_t)g * 8 + 4, count);
            if (!dir_old) continue;
            for (uint32_t slot = 0; slot < count; ++slot) {
                uint32_t toc_old = dir_old + slot * 32u;
                if ((uint64_t)toc_old + 32 > oldres.data_start) { ok = false; break; }
                uint32_t toc_new = MAP_OFF(toc_old);
                uint32_t loc = rd32g(game->data + toc_old);
                uint32_t names_old = rd32g(game->data + toc_old + 8);
                uint32_t parts = rd32g(game->data + toc_old + 12);
                uint32_t names_new = names_old ? MAP_OFF(names_old) : 0;
                wr32g(newdata + toc_new + 8, names_new);
                if (names_old && parts <= 16) {
                    /* Every TOC entry owns a distinct names-pointer array
                     * (god_game.res has 9546/9546 unique arrays); update its
                     * component name-string pointers after shifting. */
                    for (uint32_t k = 0; k < parts; ++k) {
                        uint32_t sp = rd32g(game->data + names_old + k * 4u);
                        wr32g(newdata + names_new + k * 4u, sp ? MAP_OFF(sp) : 0);
                    }
                }
                uint32_t tag = loc >> 28, rel = loc & 0x0FFFFFFFu;
                if ((tag == 11 || tag == 12 || tag == 13) && rel < oldres.data_start) {
                    if (toc_old == target_toc[ti]) {
                        /* Keep array start; append/replace words in place and
                         * advertise the new word count. */
                        wr32g(newdata + toc_new, (target_tag[ti] << 28) | MAP_OFF(target_rel[ti]));
                        wr32g(newdata + toc_new + 4, desired);
                        wr32g(newdata + toc_new + 28, 0);
                    } else {
                        wr32g(newdata + toc_new, (tag << 28) | MAP_OFF(rel));
                    }
                }
            }
        }
    }
    if (ok) {
        /* Fill the newly-sized MissionModuleID_tbl arrays in every locale. */
        for (uint32_t ti = 0; ti < tables && ok; ++ti) {
            uint32_t at = MAP_OFF(target_rel[ti]);
            if ((uint64_t)at + (uint64_t)desired * 4 > new_size) { ok = false; break; }
            for (uint32_t i = 0; i < orig_module_count; ++i)
                wr32g(newdata + at + i * 4u, orig_words[i]);
            for (unsigned ci = 0; ci < clone_count; ++ci)
                wr32g(newdata + at + (orig_module_count + ci) * 4u, clones[ci].slot);
        }
    }
    if (ok) {
        RbRes check;
        if (!rb_res_parse(newdata, new_size, &check)) {
            snprintf(error, error_cap, "Expanded god_game.res failed validation");
            ok = false;
        } else {
            for (uint32_t ti = 0; ti < tables && ok; ++ti) {
                RbEntry e;
                if (!rb_res_find(&check, ti, 5, "MissionModuleID_tbl", &e) || e.units != desired) {
                    snprintf(error, error_cap, "MissionModuleID_tbl locale %u update failed", ti);
                    ok = false;
                }
            }
        }
    }
    #undef MAP_OFF
    if (!ok) { free(newdata); return false; }
    free(game->data);
    game->data = newdata;
    game->size = new_size;
    game->cap = new_size;
    log_write("MissionModuleID_tbl: %u -> %u words in %u locale TOCs, god_game.res %u bytes",
              orig_module_count, desired, tables, (unsigned)new_size);
    return true;
}

static bool rb_game_build_impl(RbGame *g, const RbEdit *edits, unsigned edit_count,
                               char *message, size_t message_cap)
{
    if (!g->opened) { snprintf(message, message_cap, "Game files not opened."); return false; }
    if (build_cancel_requested()) { snprintf(message, message_cap, "Build cancelled; previous output kept."); return false; }
    build_report("Planning saved drafts...", 0, 1, true);
    bool kst_changed = false;
    for (unsigned i = 0; i < edit_count; ++i) {
        if (edits[i].is_clone || edits[i].kst_dirty || edits[i].lsd_dirty ||
            edits[i].reward_dirty || edits[i].icon_dirty || edits[i].enemy_icon_dirty ||
            edits[i].survival_dirty || edits[i].player_count_dirty) kst_changed = true;
    }
    if (!kst_changed && !edit_count) {
        snprintf(message, message_cap, "No saved changes to build.");
        return false;
    }
    log_write("Build start: drafts=%u kst_rebuild=%s", edit_count, kst_changed ? "yes" : "no");
    for (unsigned i = 0; i < edit_count; ++i) {
        const RbEdit *e = &edits[i];
        log_write("Build draft[%u]: id=%u %s donor=%u field=%u rank=%u time=%u titleEN=\"%s\" titleFR=\"%s\" titleES=\"%s\"",
                  i, (unsigned)e->id, e->is_clone ? "clone" : "stock",
                  (unsigned)e->donor, (unsigned)e->field, (unsigned)e->rank,
                  (unsigned)e->time, e->str[0][0], e->str[1][0], e->str[2][0]);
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
    uint16_t lsd_overrides[RB_MAX_EDITS][2];
    LsdDevicePlan lsd_plans[2 * RB_MAX_EDITS];
    unsigned lsd_plan_count = 0;
    uint8_t *result_pending = NULL;
    size_t result_pending_size = 0;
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
    if (!plan_lsd_edits(g, edits, edit_count, lsd_plans, &lsd_plan_count,
                        lsd_overrides, err, sizeof(err))) {
        snprintf(message, message_cap, "%s", err); goto done;
    }

    module_table = read_module_table(g, &module_table_size, err, sizeof(err));
    if (!module_table) { snprintf(message, message_cap, "%s", err); goto done; }
    orig_module_count = (uint32_t)(module_table_size / 4);
    module_words = malloc(module_table_size);
    if (!module_words) { snprintf(message, message_cap, "Out of memory"); goto done; }
    for (uint32_t i = 0; i < orig_module_count; ++i)
        module_words[i] = rd32g(module_table + (size_t)i * 4);
    /* Drop trailing module-table entries appended for custom clones by an
     * earlier build so rebuilt outputs start from the stock table again. */
    while (orig_module_count > 0) {
        uint32_t w = module_words[orig_module_count - 1];
        RbEntry e; char lbl[160];
        if (!rb_res_get_entry(&g->game_res, 0, 0, w, &e) ||
            !rb_res_label(&g->game_res, &e, lbl, sizeof(lbl)) ||
            !strstr(lbl, "_Custom")) break;
        --orig_module_count;
    }
    g_build_kst = &docs[0];
    g_build_modules = module_words;
    g_build_module_count = orig_module_count;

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
        char *first = strchr(clones[clone_count].old_ident, '_');
        if (!last || !first) {
            snprintf(message, message_cap, "Donor module name has no field separator: %s", dlabel);
            goto done;
        }
        const char *field_start = first + 1;
        size_t field_len = last > field_start ? (size_t)(last - field_start) : 0;
        size_t old_len = strlen(clones[clone_count].old_ident);
        /* Custom modules reuse the XXXX part of the free-mission donor ID
         * (for example donor 21290 -> 1290_Park_Custom01), never the full
         * clone ID or the full stock 2xxxx value. */
        uint16_t free_id = 0;
        if (donor_id >= 20000 && donor_id < 30000 && row[0xea] == 0)
            free_id = donor_id;
        else
            free_id = rb_kst_free_reference_id(&docs[0], donor_id);
        unsigned module_prefix = (unsigned)((free_id ? free_id : donor_id) % 10000u);
        unsigned custom_index = 1;
        for (;; ++custom_index) {
            char candidate[160];
            /* Every clone receives a fresh module identity derived from its
             * free-mission donor prefix; the donor prefix must never survive.
             * Keep it no longer than the donor identifier so existing name
             * buffers and embedded TR2 labels can be rewritten safely. */
            if (field_len && field_len < 48)
                snprintf(candidate, sizeof(candidate), "%u_%.*s_Custom%02u",
                         module_prefix, (int)field_len, field_start, custom_index);
            else
                snprintf(candidate, sizeof(candidate), "%u_Custom%02u",
                         module_prefix, custom_index);
            if (strlen(candidate) > old_len) {
                snprintf(candidate, sizeof(candidate), "%u_Custom%02u",
                         module_prefix, custom_index);
            }
            if (strlen(candidate) > old_len || strlen(candidate) >= sizeof(clones[clone_count].new_ident)) {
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
        char donor_title[96] = "";
        rb_kst_text(&docs[0], donor_id, rb_string_offsets[0], donor_title, sizeof(donor_title));
        log_write("Clone plan %u: draft=%u donor=%u \"%s\" donor_module=%s (slot %u) -> new_module=%s slot=%u table_index=%u free_ref=%u",
                  clone_count + 1, (unsigned)edits[ei].id, (unsigned)donor_id, donor_title,
                  clones[clone_count].old_ident, (unsigned)donor_slot,
                  clones[clone_count].new_ident, (unsigned)clones[clone_count].slot,
                  (unsigned)clones[clone_count].table_index,
                  (unsigned)free_id);
        unused[best] = unused[--unused_count];
        ++clone_count;
    }

    /* Plan stock module edits grouped by their original god_game module slot. */
    for (unsigned ei = 0; ei < edit_count; ++ei) {
        if (edits[ei].is_clone || (!edits[ei].enemy_dirty && !edits[ei].spawn_dirty)) continue;
        bool has_quest_del = false;
        for (unsigned q = 0; q < 256; ++q) if (edits[ei].deleted_quests[q]) has_quest_del = true;
        if (!edits[ei].override_count && !edits[ei].enemy_count &&
            !edits[ei].class_op_count && !edits[ei].bgm_dirty && !edits[ei].spawn_dirty &&
            !has_quest_del && !(edits[ei].meta_dirty && edits[ei].enemy_dirty)) continue;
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

    progress_total = 3 + (kst_changed ? 1u : 0u) + clone_count + stock_count +
                     (clone_count ? 1u : 0u) + (lsd_plan_count ? 1u : 0u);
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
    if (RB_FSEEK64(patch_out, (long long)append_pos, SEEK_SET)) { snprintf(message, message_cap, "Seek failed."); goto done; }

    /* 1. Rebuild the three mission.kst locales, update the default_db.res and
     * god_g998_Result.res mission.kst lookup copies, and link both envelopes. */
    if (kst_changed) {
        build_report("Rebuilding localized mission.kst tables...", progress_done, progress_total, true);
        if (build_cancel_requested()) { snprintf(message, message_cap, "Build cancelled; previous output kept."); goto done; }
        uint8_t *new_kst[RB_LOCALES] = {0};
        size_t new_sizes[RB_LOCALES] = {0};
        uint8_t *blobs[RB_LOCALES] = {0};
        size_t blob_lens[RB_LOCALES] = {0};
        if (!rb_kst_build(docs, edits, edit_count, clone_refs, &lsd_overrides[0][0],
                          new_kst, new_sizes, err, sizeof(err))) {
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
            if (e.location >> 28 != 12 && e.location >> 28 != 13) { db_ok = false; break; }
            rb_res_patch(db.data, &e, (12u << 28) | new_at,
                         (uint32_t)blob_lens[l], (uint32_t)new_sizes[l]);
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

        /* Dedicated patch.rdp blocks for all preloaded/inline mission.kst
         * copies; selector-6 entries read these directly and decompress blz4. */
        uint32_t kst_blocks[RB_LOCALES] = {0};
        for (int l = 0; l < RB_LOCALES; ++l) {
            if (!append_patch(patch_out, &append_pos, blobs[l], blob_lens[l], &kst_blocks[l])) {
                for (int ll = 0; ll < RB_LOCALES; ++ll) free(blobs[ll]);
                snprintf(message, message_cap, "Cannot append mission.kst locale %d", l); goto done;
            }
        }
        log_write("KST rebuilt: locales=%d packed=%u/%u/%u expanded=%u/%u/%u blocks=%u/%u/%u",
                  RB_LOCALES, (unsigned)blob_lens[0], (unsigned)blob_lens[1], (unsigned)blob_lens[2],
                  (unsigned)new_sizes[0], (unsigned)new_sizes[1], (unsigned)new_sizes[2],
                  (unsigned)kst_blocks[0], (unsigned)kst_blocks[1], (unsigned)kst_blocks[2]);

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
            rb_res_patch(result.data, &result_entries[l], (6u << 28) | kst_blocks[l],
                         (uint32_t)blob_lens[l], (uint32_t)new_sizes[l]);
        }
        if (!result_ok) {
            free(result.data);
            for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "Cannot rebuild god_g998_Result.res mission.kst"); goto done;
        }
        result_pending = result.data;
        result_pending_size = result.size;

        /* Update preloaded/inline mission.kst copies in Title, Demo and the
         * mission viewer so every database lookup sees custom rows. */
        uint8_t *child = NULL; size_t child_size = 0; uint32_t child_block = 0;
        if (!patch_preloaded_kst_copy(g, &g->menu_res, "god_m001_Title.res",
                                      kst_blocks, blob_lens, new_sizes, true, block_db, new_db_size,
                                      &child, &child_size, err, sizeof(err))) {
            for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "Cannot rebuild god_m001_Title.res mission.kst: %s", err);
            goto done;
        }
        if (!append_patch(patch_out, &append_pos, child, child_size, &child_block)) {
            free(child); for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "Cannot append god_m001_Title.res"); goto done;
        }
        free(child); child = NULL;
        if (!menu_copy) {
            menu_copy = malloc(g->menu_size);
            if (menu_copy) memcpy(menu_copy, g->menu_buf, g->menu_size);
        }
        if (!menu_copy || !rb_res_patch_all(menu_copy, &g->menu_res, 0, "god_m001_Title.res",
                                            (6u << 28) | child_block, (uint32_t)child_size,
                                            (uint32_t)child_size)) {
            for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "Cannot relink god_m001_Title.res"); goto done;
        }
        menu_changed = true;
        if (!ensure_game_buf(&game, g)) {
            for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
            snprintf(message, message_cap, "Out of memory"); goto done;
        }
        static const char *const cached_children[] = {
            "god_g001_Demo.res", "god_gx000_mission_viewer.res"
        };
        for (unsigned ci = 0; ci < sizeof(cached_children) / sizeof(cached_children[0]); ++ci) {
            child = NULL; child_size = 0; child_block = 0;
            if (!patch_preloaded_kst_copy(g, &g->game_res, cached_children[ci],
                                          kst_blocks, blob_lens, new_sizes, false, 0, 0,
                                          &child, &child_size, err, sizeof(err))) {
                for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
                snprintf(message, message_cap, "Cannot rebuild %s mission.kst: %s",
                         cached_children[ci], err);
                goto done;
            }
            if (!append_patch(patch_out, &append_pos, child, child_size, &child_block)) {
                free(child); for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
                snprintf(message, message_cap, "Cannot append %s", cached_children[ci]); goto done;
            }
            free(child); child = NULL;
            if (!rb_res_patch_all(game.data, &g->game_res, 0, cached_children[ci],
                                  (6u << 28) | child_block, (uint32_t)child_size,
                                  (uint32_t)child_size)) {
                for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
                snprintf(message, message_cap, "Cannot relink %s", cached_children[ci]); goto done;
            }
        }
        game_changed = true;
        for (int l = 0; l < RB_LOCALES; ++l) free(blobs[l]);
    }

    if (kst_changed) ++progress_done;

    /* 1b. Re-identify custom missions in mission_dlc_ext.tr2 (version 4, type 7)
     * and relink default_dlc.res through god_menu.res. */
    if (clone_count) {
        build_report("Updating mission_dlc_ext.tr2 identities...", progress_done, progress_total, true);
        if (build_cancel_requested()) { snprintf(message, message_cap, "Build cancelled; previous output kept."); goto done; }
        uint8_t *dlc_orig = NULL; size_t dlc_size = 0;
        if (!load_child_entry(g, &g->menu_res, "default_dlc.res", 4, &dlc_orig, &dlc_size)) {
            snprintf(message, message_cap, "Cannot read default_dlc.res from god_menu.res"); goto done;
        }
        Buf dlc = {0};
        if (!buf_append(&dlc, dlc_orig, dlc_size)) {
            free(dlc_orig); snprintf(message, message_cap, "Out of memory"); goto done;
        }
        free(dlc_orig);
        RbRes dlc_res;
        if (!rb_res_parse(dlc.data, dlc.size, &dlc_res)) {
            free(dlc.data); snprintf(message, message_cap, "Invalid default_dlc.res header"); goto done;
        }
        RbEntry exte;
        if (!rb_res_find(&dlc_res, 0, 2, "mission_dlc_ext.tr2", &exte)) {
            free(dlc.data); snprintf(message, message_cap, "mission_dlc_ext.tr2 missing in default_dlc.res"); goto done;
        }
        size_t extsz = 0;
        uint8_t *extd = read_module_payload(g, &dlc_res, &exte, &extsz);
        RbTr2 extt;
        if (!extd || !rb_tr2_parse(extd, extsz, &extt)) {
            free(extd); free(dlc.data);
            snprintf(message, message_cap, "Cannot parse mission_dlc_ext.tr2"); goto done;
        }
        int cver = rb_tr2_column(&extt, "mission_dlc_ext_version");
        int ctype = rb_tr2_column(&extt, "mission_dlc_ext_type");
        if (cver < 0 || ctype < 0) {
            free(extd); free(dlc.data);
            snprintf(message, message_cap, "Unsupported mission_dlc_ext.tr2 schema"); goto done;
        }
        BuiltRows rows; memset(&rows, 0, sizeof(rows));
        bool ext_ok = true;
        for (uint32_t r = 0; r < extt.count && ext_ok; ++r) {
            uint32_t rid = tr2_row_id(&extt, r);
            if (rid <= 0xFFFF && kst_row_is_custom_clone(&docs[0], (uint16_t)rid)) continue;
            ext_ok = built_rows_add(&rows, rid, &extt, r, NULL);
        }
        for (unsigned ci = 0; ci < edit_count && ext_ok; ++ci) {
            if (!edits[ci].is_clone) continue;
            uint32_t already = 0;
            for (uint32_t r = 0; r < extt.count; ++r) {
                uint32_t rid = tr2_row_id(&extt, r);
                if (rid <= 0xFFFF && kst_row_is_custom_clone(&docs[0], (uint16_t)rid)) continue;
                if (rid == edits[ci].id) already = 1;
            }
            if (already) {
                snprintf(message, message_cap, "Custom mission ID %u already exists in mission_dlc_ext.tr2", edits[ci].id);
                ext_ok = false; break;
            }
            uint8_t ver[4] = {4, 0, 0, 0};
            uint8_t typ[1] = {7};
            const uint8_t *cells[RB_TR2_MAX_COLUMNS]; uint32_t lens[RB_TR2_MAX_COLUMNS];
            memset(cells, 0, sizeof(cells)); memset(lens, 0, sizeof(lens));
            cells[cver] = ver; lens[cver] = 4;
            cells[ctype] = typ; lens[ctype] = 1;
            /* Fill any other columns with the donor-style empty value. */
            for (int c = 0; c < RB_TR2_MAX_COLUMNS && ext_ok; ++c) {
                if ((uint32_t)c >= extt.fields || c == cver || c == ctype) continue;
                cells[c] = (const uint8_t *)"";
                lens[c] = 0;
            }
            ext_ok = built_rows_add_values(&rows, edits[ci].id, extt.fields, cells, lens);
        }
        uint8_t *newext = NULL; size_t newext_len = 0;
        if (ext_ok) ext_ok = built_rows_build(&rows, &extt, &newext, &newext_len);
        built_rows_free(&rows);
        free(extd);
        if (!ext_ok) {
            free(newext); free(dlc.data);
            snprintf(message, message_cap, "Cannot rebuild mission_dlc_ext.tr2"); goto done;
        }
        size_t blob_len = 0;
        uint8_t *blob = rb_blz4_encode(newext, newext_len, &blob_len);
        free(newext);
        if (!blob) {
            free(dlc.data); snprintf(message, message_cap, "Cannot compress mission_dlc_ext.tr2"); goto done;
        }
        if (!buf_pad(&dlc, 16)) { free(blob); free(dlc.data); snprintf(message, message_cap, "Out of memory"); goto done; }
        uint32_t ext_at = (uint32_t)dlc.size;
        if (!buf_append(&dlc, blob, blob_len)) {
            free(blob); free(dlc.data); snprintf(message, message_cap, "Out of memory"); goto done;
        }
        free(blob);
        RbRes dlc_patch_res;
        if (!rb_res_parse(dlc.data, dlc.size, &dlc_patch_res)) {
            free(dlc.data); snprintf(message, message_cap, "Invalid default_dlc.res after append"); goto done;
        }
        unsigned dlc_patched = 0;
        for (int l = 0; l < RB_LOCALES; ++l) {
            RbEntry ee;
            if (!rb_res_find(&dlc_patch_res, (uint32_t)l, 2, "mission_dlc_ext.tr2", &ee)) continue;
            if (dlc_patch_res.shared && l > 0) break;
            rb_res_patch(dlc.data, &ee, (12u << 28) | ext_at, (uint32_t)blob_len, (uint32_t)newext_len);
            ++dlc_patched;
        }
        unsigned dlc_expected = dlc_patch_res.shared ? 1u : RB_LOCALES;
        if (dlc_patched != dlc_expected) {
            free(dlc.data);
            snprintf(message, message_cap, "mission_dlc_ext.tr2 TOC update failed (%u/%u locales)",
                     dlc_patched, dlc_expected);
            goto done;
        }
        uint32_t block_dlc = 0;
        if (!append_patch(patch_out, &append_pos, dlc.data, dlc.size, &block_dlc)) {
            free(dlc.data); snprintf(message, message_cap, "Cannot append default_dlc.res"); goto done;
        }
        log_write("mission_dlc_ext.tr2 updated for %u clone(s): %u locale TOC entries, block=%u bytes=%u",
                  clone_count, dlc_patched, (unsigned)block_dlc, (unsigned)dlc.size);
        if (!menu_copy) { menu_copy = malloc(g->menu_size); if (menu_copy) memcpy(menu_copy, g->menu_buf, g->menu_size); }
        if (!menu_copy || !rb_res_patch_all(menu_copy, &g->menu_res, 4, "default_dlc.res",
                                            (6u << 28) | block_dlc, (uint32_t)dlc.size, (uint32_t)dlc.size)) {
            free(dlc.data); snprintf(message, message_cap, "Cannot relink default_dlc.res"); goto done;
        }
        free(dlc.data);
        menu_changed = true;
    }

    /* 1c. Link Support Device resources: extend lsd.tr2 / article.kst / lsd_str
     * for custom devices and relink them into Result, Base and Menu. */
    if (lsd_plan_count && result_pending) {
        build_report("Updating Link Support Device resources...", progress_done, progress_total, true);
        if (build_cancel_requested()) { snprintf(message, message_cap, "Build cancelled; previous output kept."); goto done; }
        RbRes rres;
        if (!rb_res_parse(result_pending, result_pending_size, &rres)) {
            snprintf(message, message_cap, "Invalid god_g998_Result.res before LSD patch"); goto done;
        }
        RbEntry le;
        size_t lsz = 0;
        uint8_t *lraw = rb_res_find(&rres, 0, 2, "lsd.tr2", &le)
                            ? read_res_payload(g, &rres, &le, &lsz) : NULL;
        uint8_t *nlsd = NULL; size_t nlsd_len = 0;
        if (!lraw || !lsd_table_build(lraw, lsz, lsd_plans, lsd_plan_count,
                                      &nlsd, &nlsd_len, err, sizeof(err))) {
            free(lraw);
            snprintf(message, message_cap, "LSD build failed: %s", err[0] ? err : "missing lsd.tr2");
            goto done;
        }
        free(lraw);
        size_t lsd_blob_len = 0;
        uint8_t *lsd_blob = rb_blz4_encode(nlsd, nlsd_len, &lsd_blob_len);
        free(nlsd);
        if (!lsd_blob) { snprintf(message, message_cap, "Cannot compress lsd.tr2"); goto done; }
        uint32_t lsd_block = 0;
        if (!append_patch(patch_out, &append_pos, lsd_blob, lsd_blob_len, &lsd_block)) {
            free(lsd_blob); snprintf(message, message_cap, "Cannot append lsd.tr2"); goto done;
        }
        free(lsd_blob);
        uint32_t lsd_loc = (6u << 28) | lsd_block;
        if (!rb_res_patch_all(result_pending, &rres, 2, "lsd.tr2",
                              lsd_loc, (uint32_t)lsd_blob_len, (uint32_t)nlsd_len)) {
            snprintf(message, message_cap, "Cannot patch Result lsd.tr2"); goto done;
        }
        if (!base_copy) {
            base_copy = malloc(g->base_size);
            if (base_copy) memcpy(base_copy, g->base_buf, g->base_size);
        }
        if (!base_copy || !rb_res_patch_all(base_copy, &g->base_res, 2, "lsd.tr2",
                                            lsd_loc, (uint32_t)lsd_blob_len, (uint32_t)nlsd_len)) {
            snprintf(message, message_cap, "Cannot patch Base lsd.tr2"); goto done;
        }
        base_changed = true;

        /* Description table rows keyed by the new article IDs. */
        for (int l = 0; l < RB_LOCALES; ++l) {
            RbEntry se;
            if (!rb_res_find(&rres, (uint32_t)l, 2,
                             "data-GameData-game-db-lsd-Tr2-lsd_str.tr2", &se)) continue;
            size_t ssz = 0;
            uint8_t *sraw = read_res_payload(g, &rres, &se, &ssz);
            uint8_t *ns = NULL; size_t nslen = 0;
            if (!sraw || !lsd_str_build(sraw, ssz, lsd_plans, lsd_plan_count,
                                        &ns, &nslen, err, sizeof(err))) {
                free(sraw);
                snprintf(message, message_cap, "lsd_str build failed: %s", err[0] ? err : "missing table");
                goto done;
            }
            free(sraw);
            size_t blob_len = 0;
            uint8_t *blob = rb_blz4_encode(ns, nslen, &blob_len);
            free(ns);
            if (!blob) { snprintf(message, message_cap, "Cannot compress lsd_str.tr2"); goto done; }
            uint32_t block = 0;
            if (!append_patch(patch_out, &append_pos, blob, blob_len, &block)) {
                free(blob); snprintf(message, message_cap, "Cannot append lsd_str.tr2"); goto done;
            }
            free(blob);
            rb_res_patch(result_pending, &se, (6u << 28) | block,
                         (uint32_t)blob_len, (uint32_t)nslen);
        }

        /* Add device rows to article_nodbg.kst in all three localized menu tables. */
        if (!menu_copy) {
            menu_copy = malloc(g->menu_size);
            if (menu_copy) memcpy(menu_copy, g->menu_buf, g->menu_size);
        }
        if (!menu_copy) { snprintf(message, message_cap, "Out of memory"); goto done; }
        for (int l = 0; l < RB_LOCALES; ++l) {
            RbEntry ae;
            if (!rb_res_find(&g->menu_res, (uint32_t)l, 4, "article_nodbg.kst", &ae)) {
                snprintf(message, message_cap, "article_nodbg.kst missing in locale %d", l); goto done;
            }
            size_t asz = 0;
            uint8_t *araw = read_res_payload(g, &g->menu_res, &ae, &asz);
            uint8_t *na = NULL; size_t nalen = 0;
            if (!araw || !article_kst_add_devices(araw, asz, lsd_plans, lsd_plan_count,
                                                  &na, &nalen, err, sizeof(err))) {
                free(araw);
                snprintf(message, message_cap, "Article build failed: %s", err[0] ? err : "missing table");
                goto done;
            }
            free(araw);
            size_t blob_len = 0;
            uint8_t *blob = rb_blz4_encode(na, nalen, &blob_len);
            free(na);
            if (!blob) { snprintf(message, message_cap, "Cannot compress article_nodbg.kst"); goto done; }
            uint32_t block = 0;
            if (!append_patch(patch_out, &append_pos, blob, blob_len, &block)) {
                free(blob); snprintf(message, message_cap, "Cannot append article_nodbg.kst"); goto done;
            }
            free(blob);
            rb_res_patch(menu_copy, &ae, (6u << 28) | block,
                         (uint32_t)blob_len, (uint32_t)nalen);
        }
        menu_changed = true;
        ++progress_done;
    }

    /* Finalize the modified Result archive after LSD patches are applied. */
    if (result_pending) {
        uint32_t block_result = 0;
        if (!append_patch(patch_out, &append_pos, result_pending, result_pending_size, &block_result)) {
            snprintf(message, message_cap, "Cannot append god_g998_Result.res"); goto done;
        }
        if (!ensure_game_buf(&game, g)) {
            snprintf(message, message_cap, "Out of memory"); goto done;
        }
        if (!rb_res_patch_all(game.data, &g->game_res, 0, "god_g998_Result.res",
                              (6u << 28) | block_result, (uint32_t)result_pending_size,
                              (uint32_t)result_pending_size)) {
            snprintf(message, message_cap, "Cannot relink god_g998_Result.res"); goto done;
        }
        game_changed = true;
        free(result_pending); result_pending = NULL;
    }

    if (kst_changed) ++progress_done;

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
        if (!rb_res_rewrite_names(mod.data, &enc_work->res, clones[ci].old_ident,
                                  clones[ci].new_ident, err, sizeof(err))) {
            free(mod.data); rb_game_encounter_free(enc_work);
            snprintf(message, message_cap, "%s", err); goto done;
        }
        unsigned member = clones[ci].edit_index;
        bool changed = false;
        if (!module_apply_edits(g, enc_work, &mod, edits, &member, 1, err, sizeof(err), &changed)) {
            free(mod.data); rb_game_encounter_free(enc_work);
            snprintf(message, message_cap, "%s", err); goto done;
        }
        /* module_apply_edits may have appended/relocated group-2 entries;
         * reparse the live module directory before appending reference edits. */
        if (!rb_res_parse(mod.data, mod.size, &enc_work->res)) {
            free(mod.data); rb_game_encounter_free(enc_work);
            snprintf(message, message_cap, "Cannot parse patched custom module"); goto done;
        }
        if (!apply_clone_reference_defaults(g, &docs[0], module_words, orig_module_count,
                                            ed, enc_work, &mod, err, sizeof(err))) {
            free(mod.data); rb_game_encounter_free(enc_work);
            snprintf(message, message_cap, "Clone clean defaults failed: %s", err); goto done;
        }
        if (!module_finalize_inline(&mod, err, sizeof(err))) {
            free(mod.data); rb_game_encounter_free(enc_work);
            snprintf(message, message_cap, "Clone module repack failed: %s", err); goto done;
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
        log_write("Clone module %u built: %s -> %s slot=%u table_index=%u bytes=%u block=%u locales=%d",
                  (unsigned)edits[clones[ci].edit_index].id,
                  clones[ci].old_ident, clones[ci].new_ident,
                  (unsigned)clones[ci].slot, (unsigned)clones[ci].table_index,
                  (unsigned)mod.size, (unsigned)block_mod, RB_LOCALES);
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
        if (changed && !module_finalize_inline(&mod, err, sizeof(err))) {
            free(mod.data); rb_game_encounter_free(enc_work);
            snprintf(message, message_cap, "Stock module repack failed: %s", err); goto done;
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
    /* 2c. MissionModuleID_tbl is extended just before god_game.res is staged
     * (after all patches that use the original directory offsets). */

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
    if (game_changed && clone_count) {
        build_report("Updating MissionModuleID_tbl...", progress_done, progress_total, true);
        if (build_cancel_requested()) { snprintf(message, message_cap, "Build cancelled; previous output kept."); goto done; }
        if (!ensure_game_buf(&game, g)) { snprintf(message, message_cap, "Out of memory"); goto done; }
        if (!extend_mission_module_table(&game, module_words, orig_module_count,
                                         clones, clone_count, err, sizeof(err))) {
            snprintf(message, message_cap, "%s", err); goto done;
        }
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
    if (ok) log_write("Build complete: %s (patch bytes=%llu)", message, (unsigned long long)append_pos);
    else log_error("Build failed: %s", message && message[0] ? message : "unknown error");
    if (patch_out) fclose(patch_out);
    if (sys_out) fclose(sys_out);
    if (!ok) { remove(PATCH_NEXT); remove(SYSTEM_NEXT); }
    if (docs_loaded)
        for (int l = 0; l < RB_LOCALES; ++l) free(orig_kst_data[l]);
    field_cache_clear();
    free(module_table); free(module_words); free(clones); free(stocks); free(unused);
    if (enc_work) free(enc_work);
    free(game.data);
    free(base_copy); free(menu_copy); free(sys_copy);
    free(new_db);
    free(result_pending);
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
