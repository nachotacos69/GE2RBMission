#include "ui.h"
#include "log.h"
#include "keyboard.h"
#include "storage.h"
#include "game_data.h"
#include "rb_format.h"
#include "rb_game.h"
#include "catalog.h"
#include "bgm.h"
#include "audio.h"
#include "enemy_db.h"
#include "project_format.h"

#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/types.h>
#include <vitaGL.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>

#define BUILD_VERSION "00.26"
#ifdef __vita__
unsigned int _newlib_heap_size_user = 192 * 1024 * 1024;
/* Several parser structs are large; keep generous main-thread stack headroom
 * (large encounter objects are also heap-allocated in the UI/build paths). */
const SceSize sceUserMainThreadStackSize = 1024 * 1024;
#endif

#define RGBA(r,g,b,a) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | (uint32_t)(a) << 24)
#define TEXT RGBA(233,240,250,255)
#define MUTED RGBA(146,163,187,255)
#define ACCENT RGBA(82,219,192,255)
#define PANEL RGBA(21,31,47,255)
#define SELECTED RGBA(32,54,72,255)
#define GOLD RGBA(255,201,112,255)
#define DIM RGBA(74,91,113,255)
#define INK RGBA(11,17,26,255)

static RcCatalog catalog;
static RbEdit *edits;
static unsigned edit_count;
static RbEdit working;
static bool working_new, working_dirty;
static unsigned active_clone_donor;
static RbGame game;
static bool game_open_tried;
static char status[300] = "Choose a mission to begin.";
static bool controls_ready, done;
static SceUID main_thread_id;
static uint32_t input_prev;
static uint32_t input_repeat_mask;
static uint64_t input_repeat_at;
static bool picture_loaded;
static bool icons_loaded;

typedef enum { RANKS_DIFFICULTY, RANKS_EXTRAS, RANKS_GE2RB } RankKind;
typedef struct {
    const char *name;
    uint8_t type;
    uint8_t custom;
    RankKind rank_kind;
    uint8_t rank_count;
} OrderDef;
static const OrderDef order_defs[] = {
    {"Standard Mission", 0, 0, RANKS_DIFFICULTY, 15},
    {"Hard Mission",     1, 0, RANKS_DIFFICULTY, 15},
    {"Extras",           2, 0, RANKS_EXTRAS,     15},
    {"Special",          3, 0, RANKS_DIFFICULTY, 15},
    {"GE2RB Missions",   4, 0, RANKS_GE2RB,       4},
    {"Special Missions", 5, 0, RANKS_DIFFICULTY, 15},
    {"Custom",           0, 1, RANKS_DIFFICULTY,  1},
};
#define ORDER_COUNT (sizeof(order_defs) / sizeof(order_defs[0]))
enum { VARIANT_ALL, VARIANT_FREE, VARIANT_STORY };
static const char *const variant_names[] = {"ALL", "FREE", "STORY"};
static unsigned variant_filter[ORDER_COUNT];
enum { SCREEN_ORDERS, SCREEN_RANKS, SCREEN_MISSIONS };
static unsigned screen, order_sel, rank_sel;
static unsigned visible_ids[1024], visible_count, selected;
static unsigned browser_scroll;
static unsigned order_rank_counts[ORDER_COUNT][16];
static unsigned order_totals_cached[ORDER_COUNT];
static unsigned catalog_sorted[2048];
static bool catalog_sorted_ready;

static const char *const extras_rank_names[15] = {
    "A Real Promise", "The Black Predator", "Tale of the Operators",
    "Father of the Strasbourgs", "Kate's Wish", "Return of the Defense Unit",
    "Custom Missions", "Category 7", "Category 8", "Category 9",
    "Category 10", "Category 11", "Category 12", "Category 13", "Category 14"
};
static const char *const ge2rb_rank_names[4] = {
    "Cerberus's Wrath", "Spring Pack", "Holiday Pack", "GE Festival Anniversary Pack"
};

enum { ED_TITLE, ED_DESC, ED_FIELDNAME, ED_OBJECTIVE, ED_CONTEXT,
       ED_TIME, ED_RANK, ED_FIELD, ED_PLAYERCOUNT, ED_ENEMIES, ED_SPAWNS,
       ED_ENTRYPOINTS, ED_LINKSUPPORT, ED_REWARDS, ED_ICONS, ED_ENEMYDB,
       ED_AUDIO, ED_SURVIVAL, ED_COUNT };
static unsigned editor_row;

static uint32_t poll_pressed(void)
{
    SceCtrlData pad;
    memset(&pad, 0, sizeof(pad));
    if (sceCtrlPeekBufferPositive(0, &pad, 1) < 0) return 0;
    uint32_t held = pad.buttons;
    if (pad.ly < 40) held |= SCE_CTRL_UP;
    if (pad.ly > 215) held |= SCE_CTRL_DOWN;
    if (pad.lx < 40) held |= SCE_CTRL_LEFT;
    if (pad.lx > 215) held |= SCE_CTRL_RIGHT;
    uint32_t pressed = held & ~input_prev;
    uint32_t repeatable = held & (SCE_CTRL_UP | SCE_CTRL_DOWN);
    uint64_t now = sceKernelGetProcessTimeWide();
    if (repeatable != input_repeat_mask) {
        input_repeat_mask = repeatable;
        input_repeat_at = now + 280000;
    } else if (repeatable && now >= input_repeat_at) {
        pressed |= repeatable;
        input_repeat_at = now + 75000;
    }
    input_prev = held;
    return pressed;
}
static void loading_overlay_cb(void *user, const char *phase, unsigned current, unsigned total)
{
    (void)user;
    /* Only the UI thread may submit GL commands. The build worker also runs
     * encounter/asset loaders which can report load progress; painting the
     * loading overlay from that worker concurrently with the main thread's
     * build-progress screen races SceGxm and aborts with a 0x00030004 dump. */
    if (main_thread_id && sceKernelGetThreadId() != main_thread_id) return;
    ui_begin();
    ui_text_box(28, 14, 900, 32, 23, GOLD, "GOD EATER 2 RAGE BURST — loading");
    ui_text_box(40, 120, 880, 32, 22, TEXT, phase ? phase : "Working...");
    /* Loading bar anchored to the bottom-right corner. */
    ui_fill(620, 480, 330, 48, PANEL);
    ui_text_box(632, 484, 300, 20, 15, ACCENT, phase ? phase : "Loading...");
    float ratio = total ? (float)(current > total ? total : current) / (float)total : 0.0f;
    ui_fill(632, 508, 292, 10, SELECTED);
    if (ratio > 0.0f) ui_fill(632, 508, 292.0f * ratio, 10, ACCENT);
    char pct[24];
    snprintf(pct, sizeof(pct), "%u%%", total ? (current > total ? 100u : current * 100u / total) : 0u);
    ui_text_box(930, 482, 40, 18, 13, TEXT, pct);
    ui_present();
}
static RbEdit *find_edit(uint16_t id);
static void open_editor(uint16_t id, bool clone_new);
static uint16_t catalog_max_mission_id(void);
static const RcMission *catalog_free_twin(const RcCatalog *cat, const RcMission *m);
static const char *rank_label(unsigned order, unsigned rank, char *buf, size_t cap)
{
    const OrderDef *def = &order_defs[order];
    if (def->custom) return "Custom Missions";
    if (def->rank_kind == RANKS_EXTRAS) {
        if (rank >= 1 && rank <= 15) return extras_rank_names[rank - 1];
        return "Special Rank";
    }
    if (def->rank_kind == RANKS_GE2RB) {
        if (rank >= 1 && rank <= 4) return ge2rb_rank_names[rank - 1];
        return "Special Rank";
    }
    snprintf(buf, cap, "Difficulty %u", rank);
    return buf;
}
static bool catalog_is_stale_custom_clone(const RcMission *m)
{
    /* Old builds could leave a clone row in the active input tree, and a
     * catalog generated from that tree would otherwise expose it as a stock
     * mission under Extras > Custom Missions. Custom clones use the free
     * mission 20000..29999 range (old builds used 30000+). */
    return m && m->type == 2 && m->variant == 4 && m->category == 7;
}
static unsigned mission_variant(uint16_t id)
{
    return id >= 20000 && id < 30000 ? VARIANT_FREE : VARIANT_STORY;
}
static void ensure_catalog_sorted(void)
{
    if (catalog_sorted_ready) return;
    for (unsigned i = 0; i < catalog.count && i < 2048; ++i) {
        unsigned j = i;
        while (j) {
            const RcMission *a = &catalog.items[catalog_sorted[j - 1]];
            const RcMission *b = &catalog.items[i];
            if (a->order < b->order || (a->order == b->order && a->id <= b->id)) break;
            catalog_sorted[j] = catalog_sorted[j - 1];
            --j;
        }
        catalog_sorted[j] = i;
    }
    catalog_sorted_ready = true;
}
static bool mission_matches_order(const RcMission *m, const OrderDef *def, unsigned variant)
{
    if (!m || catalog_is_stale_custom_clone(m)) return false;
    if (m->category < 1 || m->category > 15 || m->category > def->rank_count) return false;
    if (m->type != def->type) return false;
    if (variant != VARIANT_ALL && mission_variant(m->id) != variant) return false;
    return true;
}
static unsigned clone_draft_count(void)
{
    unsigned count = 0;
    for (unsigned e = 0; e < edit_count; ++e) if (edits[e].is_clone) ++count;
    return count;
}
static void refresh_order_counts(void)
{
    memset(order_rank_counts, 0, sizeof(order_rank_counts));
    memset(order_totals_cached, 0, sizeof(order_totals_cached));
    for (unsigned o = 0; o < ORDER_COUNT; ++o) {
        const OrderDef *def = &order_defs[o];
        if (def->custom) {
            unsigned count = clone_draft_count();
            if (def->rank_count) order_rank_counts[o][1] = count;
            order_totals_cached[o] = count;
            continue;
        }
        unsigned filter = variant_filter[o];
        for (unsigned i = 0; i < catalog.count; ++i) {
            const RcMission *m = catalog.items + i;
            if (!mission_matches_order(m, def, filter)) continue;
            order_rank_counts[o][m->category]++;
        }
        if (def->type == 2 && def->rank_count >= 7)
            order_rank_counts[o][7] += clone_draft_count();
        unsigned total = 0;
        for (unsigned r = 1; r <= def->rank_count && r < 16; ++r)
            total += order_rank_counts[o][r];
        order_totals_cached[o] = total;
    }
}
static unsigned order_rank_count(unsigned order, unsigned rank)
{
    if (order >= ORDER_COUNT || rank == 0 || rank > 15) return 0;
    return order_rank_counts[order][rank];
}
static unsigned order_total(unsigned order)
{
    return order < ORDER_COUNT ? order_totals_cached[order] : 0;
}
static const char *mission_title(unsigned index)
{
    const RcMission *m = rc_find(&catalog, (uint16_t)visible_ids[index]);
    const RbEdit *e = find_edit((uint16_t)visible_ids[index]);
    return e ? e->str[0][0] : m ? m->str[0][0] : "?";
}
static void rebuild_visible(void)
{
    refresh_order_counts();
    ensure_catalog_sorted();
    visible_count = 0;
    const OrderDef *def = &order_defs[order_sel];
    if (def->custom) {
        for (unsigned e = 0; e < edit_count && visible_count < 1024; ++e)
            if (edits[e].is_clone) visible_ids[visible_count++] = edits[e].id;
    } else {
        unsigned rank = rank_sel + 1;
        unsigned filter = variant_filter[order_sel];
        for (unsigned si = 0; si < catalog.count && si < 2048 && visible_count < 1024; ++si) {
            const RcMission *m = &catalog.items[catalog_sorted[si]];
            if (m->type != def->type || m->category != rank) continue;
            if (catalog_is_stale_custom_clone(m)) continue;
            if (filter != VARIANT_ALL && mission_variant(m->id) != filter) continue;
            visible_ids[visible_count++] = m->id;
        }
        if (def->type == 2 && rank == 7) {
            for (unsigned e = 0; e < edit_count && visible_count < 1024; ++e)
                if (edits[e].is_clone) visible_ids[visible_count++] = edits[e].id;
        }
    }
    if (selected >= visible_count) selected = visible_count ? visible_count - 1 : 0;
    unsigned page = 10;
    if (selected < browser_scroll) browser_scroll = selected;
    if (selected >= browser_scroll + page) browser_scroll = selected - page + 1;
}
static void cycle_variant(int direction)
{
    if (order_defs[order_sel].custom) return;
    variant_filter[order_sel] = (variant_filter[order_sel] + (direction > 0 ? 1u : 2u)) % 3u;
    selected = 0; browser_scroll = 0;
    rebuild_visible();
}
static RbEdit *find_edit(uint16_t id)
{
    for (unsigned i = 0; i < edit_count; ++i) if (edits[i].id == id) return edits + i;
    return NULL;
}
static bool is_clone_id(uint16_t id)
{
    RbEdit *e = find_edit(id);
    return e && e->is_clone;
}
static bool mission_id_is_free(uint16_t id)
{
    return id >= 20000 && id < 30000;
}
/* A story-mission row (base IDs < 10000, 10000..19999 or 30000+) often shares
 * its exact module slot/title/category/rank/field with a free-mission row in
 * the 20000..29999 range (560/20560, 10815/20815, 31298/21298, ...).  Clones
 * must always use the free row as their reference, while the editor lists show
 * every stock story and free variant (optionally filtered with L/R). */
static const RcMission *catalog_free_twin(const RcCatalog *cat, const RcMission *m)
{
    if (!cat || !m) return NULL;
    if (mission_id_is_free(m->id)) return m;
    for (unsigned i = 0; i < cat->count; ++i) {
        const RcMission *c = &cat->items[i];
        if (!mission_id_is_free(c->id)) continue;
        if (c->module_prefix != m->module_prefix) continue;
        if (c->type == m->type && c->variant == m->variant && c->rank == m->rank &&
            c->field == m->field && c->category == m->category)
            return c;
    }
    return NULL;
}
static const RcMission *catalog_free_source(const RcCatalog *cat, const RcMission *m)
{
    const RcMission *twin = catalog_free_twin(cat, m);
    return twin ? twin : m;
}
static void init_edit_from_mission(RbEdit *e, const RcMission *m, bool clone, uint16_t new_id)
{
    memset(e, 0, sizeof(*e));
    const RcMission *src = clone ? catalog_free_source(&catalog, m) : m;
    e->id = clone ? new_id : m->id;
    e->donor = clone ? src->id : 0;
    e->is_clone = clone ? 1 : 0;
    e->kst_dirty = clone ? 1 : 0;
    e->time = src->time; e->type = src->type; e->variant = src->variant;
    e->rank = src->rank; e->field = src->field;
    e->reserved[0] = src->category;
    for (int l = 0; l < RB_LOCALES; ++l)
        for (int k = 0; k < RB_STR_FIELDS; ++k)
            snprintf(e->str[l][k], rb_string_caps[k], "%s", src->str[l][k]);
}
static const char *edit_title(const RbEdit *e)
{
    return e->str[0][ED_TITLE];
}
static const char *edit_field_name(const RbEdit *e)
{
    return e->str[0][ED_FIELDNAME];
}
static bool choose_clone_id_excluding(uint16_t donor, uint16_t skip_id, uint16_t *out);
typedef struct {
    uint32_t row;
    uint8_t table, column, offset, size;
    uint8_t value[40];
} RbOverrideOld;
typedef struct {
    uint16_t id;
    uint16_t donor;
    uint8_t is_clone;
    uint8_t kst_dirty;
    uint8_t meta_dirty;
    uint8_t enemy_dirty;
    uint16_t time;
    uint8_t type, variant, rank, field;
    uint8_t enemy_count;
    uint8_t override_count;
    uint8_t reserved[2];
    char str[RB_LOCALES][RB_STR_FIELDS][RB_MAX_STR];
    char enemy[RB_MAX_ENEMIES][RB_LOCALES][64];
    RbOverrideOld overrides[64];
} RbEdit02;
typedef struct {
    uint16_t id;
    uint16_t donor;
    uint8_t is_clone;
    uint8_t kst_dirty;
    uint8_t meta_dirty;
    uint8_t enemy_dirty;
    uint16_t time;
    uint8_t type, variant, rank, field;
    uint8_t enemy_count;
    uint8_t override_count;
    uint8_t reserved[2];
    char str[RB_LOCALES][RB_STR_FIELDS][RB_MAX_STR];
    char enemy[RB_MAX_ENEMIES][RB_LOCALES][64];
    RbOverrideOld overrides[64];
    RbClassOp class_ops[9];
    uint8_t class_op_count;
    uint8_t bgm_dirty;
    uint16_t bgm[5];
    uint8_t deleted_quests[256];
} RbEdit03;
typedef struct {
    uint16_t id;
    uint16_t donor;
    uint8_t is_clone;
    uint8_t kst_dirty;
    uint8_t meta_dirty;
    uint8_t enemy_dirty;
    uint16_t time;
    uint8_t type, variant, rank, field;
    uint8_t enemy_count;
    uint8_t override_count;
    uint8_t reserved[2];
    char str[RB_LOCALES][RB_STR_FIELDS][RB_MAX_STR];
    char enemy[RB_MAX_ENEMIES][RB_LOCALES][64];
    RbOverrideOld overrides[64];
    RbClassOp class_ops[12];
    uint8_t class_op_count;
    uint8_t bgm_dirty;
    uint16_t bgm[5];
    uint8_t deleted_quests[256];
    uint8_t lsd_dirty;
    uint8_t lsd_custom[2];
    uint8_t lsd_pad;
    uint16_t lsd_device[2];
    RbLsdDevice lsd[2];
} RbEdit04;
typedef char rb_edit04_size_check[(sizeof(RbEdit04) == 17884) ? 1 : -1];
/* Format 05 stored the reward and legacy icon arrays but had no expected-enemy
 * card list.  Keep the exact old layout for transparent project migration. */
typedef struct {
    uint16_t id;
    uint16_t donor;
    uint8_t is_clone;
    uint8_t kst_dirty;
    uint8_t meta_dirty;
    uint8_t enemy_dirty;
    uint16_t time;
    uint8_t type, variant, rank, field;
    uint8_t enemy_count;
    uint8_t override_count;
    uint8_t reserved[2];
    char str[RB_LOCALES][RB_STR_FIELDS][RB_MAX_STR];
    char enemy[RB_MAX_ENEMIES][RB_LOCALES][64];
    RbOverride overrides[RB_MAX_OVERRIDES];
    RbClassOp class_ops[RB_MAX_CLASS_OPS];
    uint8_t class_op_count;
    uint8_t bgm_dirty;
    uint16_t bgm[5];
    uint8_t deleted_quests[256];
    uint8_t lsd_dirty;
    uint8_t lsd_custom[2];
    uint8_t lsd_pad;
    uint16_t lsd_device[2];
    RbLsdDevice lsd[2];
    uint8_t reward_dirty;
    uint8_t reward_pad[3];
    uint16_t reward_id[32];
    uint8_t reward_weight[32];
    uint8_t reward_qty[32];
    uint8_t reward_extra[32];
    uint8_t icon_dirty;
    uint8_t icon_count;
    uint8_t icon_pad[2];
    uint16_t icons[RB_MAX_ICONS];
} RbEdit05;
typedef char rb_edit05_size_check[(sizeof(RbEdit05) == 42756) ? 1 : -1];
/* Format 06 added the expected-enemy Aragami card list. Keep its exact layout
 * for transparent migration to format 07's survival chain fields. */
typedef struct {
    uint16_t id;
    uint16_t donor;
    uint8_t is_clone;
    uint8_t kst_dirty;
    uint8_t meta_dirty;
    uint8_t enemy_dirty;
    uint16_t time;
    uint8_t type, variant, rank, field;
    uint8_t enemy_count;
    uint8_t override_count;
    uint8_t reserved[2];
    char str[RB_LOCALES][RB_STR_FIELDS][RB_MAX_STR];
    char enemy[RB_MAX_ENEMIES][RB_LOCALES][64];
    RbOverride overrides[RB_MAX_OVERRIDES];
    RbClassOp class_ops[RB_MAX_CLASS_OPS];
    uint8_t class_op_count;
    uint8_t bgm_dirty;
    uint16_t bgm[5];
    uint8_t deleted_quests[256];
    uint8_t lsd_dirty;
    uint8_t lsd_custom[2];
    uint8_t lsd_pad;
    uint16_t lsd_device[2];
    RbLsdDevice lsd[2];
    uint8_t reward_dirty;
    uint8_t reward_pad[3];
    uint16_t reward_id[32];
    uint8_t reward_weight[32];
    uint8_t reward_qty[32];
    uint8_t reward_extra[32];
    uint8_t icon_dirty;
    uint8_t icon_count;
    uint8_t icon_pad[2];
    uint16_t icons[RB_MAX_ICONS];
    uint8_t enemy_icon_dirty;
    uint8_t enemy_icon_count;
    uint8_t enemy_icon_pad[2];
    uint8_t enemy_icons[5];
} RbEdit06;
typedef char rb_edit06_size_check[(sizeof(RbEdit06) == 42768) ? 1 : -1];
/* Format 07 added the survival chain root fields. Keep its exact layout for
 * transparent migration to format 08's player-count and entry-point fields. */
typedef struct {
    uint16_t id;
    uint16_t donor;
    uint8_t is_clone;
    uint8_t kst_dirty;
    uint8_t meta_dirty;
    uint8_t enemy_dirty;
    uint16_t time;
    uint8_t type, variant, rank, field;
    uint8_t enemy_count;
    uint8_t override_count;
    uint8_t reserved[2];
    char str[RB_LOCALES][RB_STR_FIELDS][RB_MAX_STR];
    char enemy[RB_MAX_ENEMIES][RB_LOCALES][64];
    RbOverride overrides[RB_MAX_OVERRIDES];
    RbClassOp class_ops[RB_MAX_CLASS_OPS];
    uint8_t class_op_count;
    uint8_t bgm_dirty;
    uint16_t bgm[5];
    uint8_t deleted_quests[256];
    uint8_t lsd_dirty;
    uint8_t lsd_custom[2];
    uint8_t lsd_pad;
    uint16_t lsd_device[2];
    RbLsdDevice lsd[2];
    uint8_t reward_dirty;
    uint8_t reward_pad[3];
    uint16_t reward_id[32];
    uint8_t reward_weight[32];
    uint8_t reward_qty[32];
    uint8_t reward_extra[32];
    uint8_t icon_dirty;
    uint8_t icon_count;
    uint8_t icon_pad[2];
    uint16_t icons[RB_MAX_ICONS];
    uint8_t enemy_icon_dirty;
    uint8_t enemy_icon_count;
    uint8_t enemy_icon_pad[2];
    uint8_t enemy_icons[5];
    uint8_t survival_dirty;
    uint8_t survival_count;
    uint8_t survival_flag;
    uint8_t survival_pad;
    uint16_t survival_phases[7];
} RbEdit07;
typedef char rb_edit07_size_check[(sizeof(RbEdit07) == 42784) ? 1 : -1];

static void migrate_old_overrides(RbEdit *dst, const RbOverrideOld *src, unsigned count)
{
    dst->override_count = 0;
    for (unsigned i = 0; i < count && i < 64 && dst->override_count < RB_MAX_OVERRIDES; ++i) {
        if (!src[i].size || src[i].size > 40 || src[i].table >= RB_TABLE_COUNT) continue;
        if (!rb_override_set_scoped(dst, src[i].table, src[i].row, src[i].column, src[i].offset,
                                    0, 0, -1, src[i].value, src[i].size)) break;
    }
}
static bool project_primary_valid;
/* False until a complete project was loaded, or no project/backup exists.
 * Failed initialization/recovery must never authorize replacing saved work. */
static bool project_writable;
static bool save_project(void)
{
    if (!project_writable) {
        snprintf(status, sizeof(status), "Project recovery required; saved files kept. See log.");
        return false;
    }
    size_t total = 0;
    uint8_t *buf = rb_project_pack(edits, edit_count, sizeof(RbEdit), &total);
    if (!buf) {
        snprintf(status, sizeof(status), "Cannot compress project; existing saved files kept.");
        return false;
    }
    bool ok = storage_write_project(DATA_DIR "/project.bin", buf, total, project_primary_valid);
    if (ok) project_primary_valid = true;
    else snprintf(status, sizeof(status), "Project save failed; previous file retained. Retry saving.");
    if (ok) log_write("Project compression: drafts=%u raw=%u stored=%u", edit_count,
                      (unsigned)((size_t)edit_count * sizeof(RbEdit)), (unsigned)total);
    free(buf);
    return ok;
}
static bool parse_project_file(const char *path, bool *migrated)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END)) { fclose(f); return false; }
    long sz = ftell(f); rewind(f);
    uint8_t hdr[16];
    if (sz < 16 || fread(hdr, 1, 16, f) != 16) { fclose(f); log_warn("Project %s: truncated header", path); return false; }
    bool format02 = !memcmp(hdr, "GE2RBD02", 8);
    bool format03 = !memcmp(hdr, "GE2RBD03", 8);
    bool format04 = !memcmp(hdr, "GE2RBD04", 8);
    bool format05 = !memcmp(hdr, "GE2RBD05", 8);
    bool format06 = !memcmp(hdr, "GE2RBD06", 8);
    bool format07 = !memcmp(hdr, "GE2RBD07", 8);
    bool format08 = !memcmp(hdr, "GE2RBD08", 8);
    bool format09 = !memcmp(hdr, "GE2RBD09", 8);
    if (!format02 && !format03 && !format04 && !format05 && !format06 && !format07 && !format08 && !format09) {
        log_warn("Project %s: unknown format %.8s", path, (const char *)hdr);
        fclose(f); return false;
    }
    unsigned declared = hdr[12] | (unsigned)hdr[13] << 8 | (unsigned)hdr[14] << 16 | (unsigned)hdr[15] << 24;
    if (declared > RB_MAX_EDITS) { fclose(f); log_warn("Project %s: too many drafts (%u)", path, declared); return false; }
    if (format09) {
        /* Bound both input allocation and decompression by our draft limit,
         * never by an unchecked expanded-size field from the file. */
        size_t limit = RB_PROJECT_HEADER_SIZE + (size_t)RB_MAX_EDITS * sizeof(RbEdit) * 2u;
        if ((size_t)sz > limit || sz < (long)RB_PROJECT_HEADER_SIZE) { fclose(f); return false; }
        uint8_t *file_data = malloc((size_t)sz);
        if (!file_data) { fclose(f); return false; }
        rewind(f);
        bool read_ok = fread(file_data, 1, (size_t)sz, f) == (size_t)sz;
        fclose(f);
        size_t raw_size = 0;
        uint8_t *records = read_ok ? rb_project_unpack(file_data, (size_t)sz, declared,
                                                       sizeof(RbEdit), &raw_size) : NULL;
        free(file_data);
        if (!records) {
            log_warn("Project %s: invalid compressed payload; trying backup", path);
            return false;
        }
        if (raw_size) memcpy(edits, records, raw_size);
        free(records);
        edit_count = declared;
        *migrated = false;
        log_write("Loaded compressed project %s: %u draft(s), stored=%u raw=%u", path,
                  declared, (unsigned)sz, (unsigned)raw_size);
        return true;
    }
    size_t rec = format08 ? sizeof(RbEdit) : format07 ? sizeof(RbEdit07) :
                 format06 ? sizeof(RbEdit06) : format05 ? sizeof(RbEdit05) :
                 format04 ? sizeof(RbEdit04) : format03 ? sizeof(RbEdit03) : sizeof(RbEdit02);
    size_t available = sz > 16 ? (size_t)(sz - 16) / rec : 0;
    unsigned count = declared;
    if (available < count) {
        log_warn("Project %s: expected %u records, only %u complete; trying backup", path, declared, (unsigned)available);
        fclose(f);
        return false;
    }
    if (count > RB_MAX_EDITS) count = RB_MAX_EDITS;
    if (!count && declared) { fclose(f); log_warn("Project %s: no complete drafts", path); return false; }
    if (format08) {
        if (count && fread(edits, sizeof(RbEdit), count, f) != count) { fclose(f); return false; }
    } else if (format07) {
        RbEdit07 *old = calloc(count ? count : 1, sizeof(*old));
        if (!old) { fclose(f); return false; }
        if (count && fread(old, sizeof(RbEdit07), count, f) != count) { free(old); fclose(f); return false; }
        for (unsigned i = 0; i < count; ++i) {
            memset(&edits[i], 0, sizeof(edits[i]));
            edits[i].id = old[i].id; edits[i].donor = old[i].donor;
            edits[i].is_clone = old[i].is_clone; edits[i].kst_dirty = old[i].kst_dirty;
            edits[i].meta_dirty = old[i].meta_dirty; edits[i].enemy_dirty = old[i].enemy_dirty;
            edits[i].time = old[i].time;
            edits[i].type = old[i].type; edits[i].variant = old[i].variant;
            edits[i].rank = old[i].rank; edits[i].field = old[i].field;
            edits[i].enemy_count = old[i].enemy_count; edits[i].override_count = old[i].override_count;
            memcpy(edits[i].reserved, old[i].reserved, sizeof(edits[i].reserved));
            memcpy(edits[i].str, old[i].str, sizeof(edits[i].str));
            memcpy(edits[i].enemy, old[i].enemy, sizeof(edits[i].enemy));
            memcpy(edits[i].overrides, old[i].overrides, sizeof(edits[i].overrides));
            edits[i].class_op_count = old[i].class_op_count <= RB_MAX_CLASS_OPS ? old[i].class_op_count : 0;
            memcpy(edits[i].class_ops, old[i].class_ops, edits[i].class_op_count * sizeof(RbClassOp));
            edits[i].bgm_dirty = old[i].bgm_dirty;
            memcpy(edits[i].bgm, old[i].bgm, sizeof(edits[i].bgm));
            memcpy(edits[i].deleted_quests, old[i].deleted_quests, sizeof(edits[i].deleted_quests));
            edits[i].lsd_dirty = old[i].lsd_dirty;
            memcpy(edits[i].lsd_custom, old[i].lsd_custom, sizeof(edits[i].lsd_custom));
            memcpy(edits[i].lsd_device, old[i].lsd_device, sizeof(edits[i].lsd_device));
            memcpy(edits[i].lsd, old[i].lsd, sizeof(edits[i].lsd));
            edits[i].reward_dirty = old[i].reward_dirty;
            memcpy(edits[i].reward_id, old[i].reward_id, sizeof(edits[i].reward_id));
            memcpy(edits[i].reward_weight, old[i].reward_weight, sizeof(edits[i].reward_weight));
            memcpy(edits[i].reward_qty, old[i].reward_qty, sizeof(edits[i].reward_qty));
            memcpy(edits[i].reward_extra, old[i].reward_extra, sizeof(edits[i].reward_extra));
            edits[i].icon_dirty = old[i].icon_dirty;
            edits[i].icon_count = old[i].icon_count;
            memcpy(edits[i].icons, old[i].icons, sizeof(edits[i].icons));
            edits[i].enemy_icon_dirty = old[i].enemy_icon_dirty;
            edits[i].enemy_icon_count = old[i].enemy_icon_count;
            memcpy(edits[i].enemy_icons, old[i].enemy_icons, sizeof(edits[i].enemy_icons));
            edits[i].survival_dirty = old[i].survival_dirty;
            edits[i].survival_count = old[i].survival_count;
            edits[i].survival_flag = old[i].survival_flag;
            memcpy(edits[i].survival_phases, old[i].survival_phases, sizeof(edits[i].survival_phases));
        }
        free(old);
        log_write("Migrated %u drafts from project format 07 to 08", count);
    } else if (format06) {
        RbEdit06 *old = calloc(count ? count : 1, sizeof(*old));
        if (!old) { fclose(f); return false; }
        if (count && fread(old, sizeof(RbEdit06), count, f) != count) { free(old); fclose(f); return false; }
        for (unsigned i = 0; i < count; ++i) {
            memset(&edits[i], 0, sizeof(edits[i]));
            edits[i].id = old[i].id; edits[i].donor = old[i].donor;
            edits[i].is_clone = old[i].is_clone; edits[i].kst_dirty = old[i].kst_dirty;
            edits[i].meta_dirty = old[i].meta_dirty; edits[i].enemy_dirty = old[i].enemy_dirty;
            edits[i].time = old[i].time;
            edits[i].type = old[i].type; edits[i].variant = old[i].variant;
            edits[i].rank = old[i].rank; edits[i].field = old[i].field;
            edits[i].enemy_count = old[i].enemy_count; edits[i].override_count = old[i].override_count;
            memcpy(edits[i].reserved, old[i].reserved, sizeof(edits[i].reserved));
            memcpy(edits[i].str, old[i].str, sizeof(edits[i].str));
            memcpy(edits[i].enemy, old[i].enemy, sizeof(edits[i].enemy));
            memcpy(edits[i].overrides, old[i].overrides, sizeof(edits[i].overrides));
            edits[i].class_op_count = old[i].class_op_count <= RB_MAX_CLASS_OPS ? old[i].class_op_count : 0;
            memcpy(edits[i].class_ops, old[i].class_ops, edits[i].class_op_count * sizeof(RbClassOp));
            edits[i].bgm_dirty = old[i].bgm_dirty;
            memcpy(edits[i].bgm, old[i].bgm, sizeof(edits[i].bgm));
            memcpy(edits[i].deleted_quests, old[i].deleted_quests, sizeof(edits[i].deleted_quests));
            edits[i].lsd_dirty = old[i].lsd_dirty;
            memcpy(edits[i].lsd_custom, old[i].lsd_custom, sizeof(edits[i].lsd_custom));
            memcpy(edits[i].lsd_device, old[i].lsd_device, sizeof(edits[i].lsd_device));
            memcpy(edits[i].lsd, old[i].lsd, sizeof(edits[i].lsd));
            edits[i].reward_dirty = old[i].reward_dirty;
            memcpy(edits[i].reward_id, old[i].reward_id, sizeof(edits[i].reward_id));
            memcpy(edits[i].reward_weight, old[i].reward_weight, sizeof(edits[i].reward_weight));
            memcpy(edits[i].reward_qty, old[i].reward_qty, sizeof(edits[i].reward_qty));
            memcpy(edits[i].reward_extra, old[i].reward_extra, sizeof(edits[i].reward_extra));
            edits[i].icon_dirty = old[i].icon_dirty;
            edits[i].icon_count = old[i].icon_count;
            memcpy(edits[i].icons, old[i].icons, sizeof(edits[i].icons));
            edits[i].enemy_icon_dirty = old[i].enemy_icon_dirty;
            edits[i].enemy_icon_count = old[i].enemy_icon_count;
            memcpy(edits[i].enemy_icons, old[i].enemy_icons, sizeof(edits[i].enemy_icons));
        }
        free(old);
        log_write("Migrated %u drafts from project format 06 to 08", count);
    } else if (format05) {
        RbEdit05 *old = calloc(count ? count : 1, sizeof(*old));
        if (!old) { fclose(f); return false; }
        if (count && fread(old, sizeof(RbEdit05), count, f) != count) { free(old); fclose(f); return false; }
        for (unsigned i = 0; i < count; ++i) {
            memset(&edits[i], 0, sizeof(edits[i]));
            edits[i].id = old[i].id; edits[i].donor = old[i].donor;
            edits[i].is_clone = old[i].is_clone; edits[i].kst_dirty = old[i].kst_dirty;
            edits[i].meta_dirty = old[i].meta_dirty; edits[i].enemy_dirty = old[i].enemy_dirty;
            edits[i].time = old[i].time;
            edits[i].type = old[i].type; edits[i].variant = old[i].variant;
            edits[i].rank = old[i].rank; edits[i].field = old[i].field;
            edits[i].enemy_count = old[i].enemy_count; edits[i].override_count = old[i].override_count;
            memcpy(edits[i].reserved, old[i].reserved, sizeof(edits[i].reserved));
            memcpy(edits[i].str, old[i].str, sizeof(edits[i].str));
            memcpy(edits[i].enemy, old[i].enemy, sizeof(edits[i].enemy));
            memcpy(edits[i].overrides, old[i].overrides, sizeof(edits[i].overrides));
            edits[i].class_op_count = old[i].class_op_count <= RB_MAX_CLASS_OPS ? old[i].class_op_count : 0;
            memcpy(edits[i].class_ops, old[i].class_ops, edits[i].class_op_count * sizeof(RbClassOp));
            edits[i].bgm_dirty = old[i].bgm_dirty;
            memcpy(edits[i].bgm, old[i].bgm, sizeof(edits[i].bgm));
            memcpy(edits[i].deleted_quests, old[i].deleted_quests, sizeof(edits[i].deleted_quests));
            edits[i].lsd_dirty = old[i].lsd_dirty;
            memcpy(edits[i].lsd_custom, old[i].lsd_custom, sizeof(edits[i].lsd_custom));
            memcpy(edits[i].lsd_device, old[i].lsd_device, sizeof(edits[i].lsd_device));
            memcpy(edits[i].lsd, old[i].lsd, sizeof(edits[i].lsd));
            edits[i].reward_dirty = old[i].reward_dirty;
            memcpy(edits[i].reward_id, old[i].reward_id, sizeof(edits[i].reward_id));
            memcpy(edits[i].reward_weight, old[i].reward_weight, sizeof(edits[i].reward_weight));
            memcpy(edits[i].reward_qty, old[i].reward_qty, sizeof(edits[i].reward_qty));
            memcpy(edits[i].reward_extra, old[i].reward_extra, sizeof(edits[i].reward_extra));
            /* +0x11c is the support-NPC class array, not the expected-enemy
             * card list. Drop the legacy mislabelled edits; the real 0..96
             * Aragami card frames are loaded from +0xf8 when the icon screen
             * is opened. */
        }
        free(old);
        log_write("Migrated %u drafts from project format 05 to 08", count);
    } else if (format04) {
        RbEdit04 *old = calloc(count ? count : 1, sizeof(*old));
        if (!old) { fclose(f); return false; }
        if (count && fread(old, sizeof(RbEdit04), count, f) != count) { free(old); fclose(f); return false; }
        for (unsigned i = 0; i < count; ++i) {
            memset(&edits[i], 0, sizeof(edits[i]));
            edits[i].id = old[i].id; edits[i].donor = old[i].donor;
            edits[i].is_clone = old[i].is_clone; edits[i].kst_dirty = old[i].kst_dirty;
            edits[i].meta_dirty = old[i].meta_dirty; edits[i].enemy_dirty = old[i].enemy_dirty;
            edits[i].time = old[i].time;
            edits[i].type = old[i].type; edits[i].variant = old[i].variant;
            edits[i].rank = old[i].rank; edits[i].field = old[i].field;
            edits[i].enemy_count = old[i].enemy_count;
            memcpy(edits[i].reserved, old[i].reserved, sizeof(edits[i].reserved));
            memcpy(edits[i].str, old[i].str, sizeof(edits[i].str));
            memcpy(edits[i].enemy, old[i].enemy, sizeof(edits[i].enemy));
            migrate_old_overrides(&edits[i], old[i].overrides, old[i].override_count);
            edits[i].class_op_count = old[i].class_op_count <= RB_MAX_CLASS_OPS ? old[i].class_op_count : 0;
            memcpy(edits[i].class_ops, old[i].class_ops,
                   edits[i].class_op_count * sizeof(RbClassOp));
            edits[i].bgm_dirty = old[i].bgm_dirty;
            memcpy(edits[i].bgm, old[i].bgm, sizeof(edits[i].bgm));
            memcpy(edits[i].deleted_quests, old[i].deleted_quests, sizeof(edits[i].deleted_quests));
            edits[i].lsd_dirty = old[i].lsd_dirty;
            memcpy(edits[i].lsd_custom, old[i].lsd_custom, sizeof(edits[i].lsd_custom));
            memcpy(edits[i].lsd_device, old[i].lsd_device, sizeof(edits[i].lsd_device));
            memcpy(edits[i].lsd, old[i].lsd, sizeof(edits[i].lsd));
        }
        free(old);
        log_write("Migrated %u drafts from project format 04 to 08", count);
    } else if (format03) {
        RbEdit03 *old = calloc(count ? count : 1, sizeof(*old));
        if (!old) { fclose(f); return false; }
        if (count && fread(old, sizeof(RbEdit03), count, f) != count) { free(old); fclose(f); return false; }
        for (unsigned i = 0; i < count; ++i) {
            memset(&edits[i], 0, sizeof(edits[i]));
            edits[i].id = old[i].id; edits[i].donor = old[i].donor;
            edits[i].is_clone = old[i].is_clone; edits[i].kst_dirty = old[i].kst_dirty;
            edits[i].meta_dirty = old[i].meta_dirty; edits[i].enemy_dirty = old[i].enemy_dirty;
            edits[i].time = old[i].time;
            edits[i].type = old[i].type; edits[i].variant = old[i].variant;
            edits[i].rank = old[i].rank; edits[i].field = old[i].field;
            edits[i].enemy_count = old[i].enemy_count;
            memcpy(edits[i].reserved, old[i].reserved, sizeof(edits[i].reserved));
            memcpy(edits[i].str, old[i].str, sizeof(edits[i].str));
            memcpy(edits[i].enemy, old[i].enemy, sizeof(edits[i].enemy));
            migrate_old_overrides(&edits[i], old[i].overrides, old[i].override_count);
            edits[i].class_op_count = old[i].class_op_count <= 9 ? old[i].class_op_count : 0;
            memcpy(edits[i].class_ops, old[i].class_ops, edits[i].class_op_count * sizeof(RbClassOp));
            edits[i].bgm_dirty = old[i].bgm_dirty;
            memcpy(edits[i].bgm, old[i].bgm, sizeof(edits[i].bgm));
            memcpy(edits[i].deleted_quests, old[i].deleted_quests, sizeof(edits[i].deleted_quests));
        }
        free(old);
        log_write("Migrated %u drafts from project format 03 to 08", count);
    } else {
        RbEdit02 *old = calloc(count ? count : 1, sizeof(*old));
        if (!old) { fclose(f); return false; }
        if (count && fread(old, sizeof(RbEdit02), count, f) != count) { free(old); fclose(f); return false; }
        for (unsigned i = 0; i < count; ++i) {
            memset(&edits[i], 0, sizeof(edits[i]));
            edits[i].id = old[i].id; edits[i].donor = old[i].donor;
            edits[i].is_clone = old[i].is_clone; edits[i].kst_dirty = old[i].kst_dirty;
            edits[i].meta_dirty = old[i].meta_dirty; edits[i].enemy_dirty = old[i].enemy_dirty;
            edits[i].time = old[i].time;
            edits[i].type = old[i].type; edits[i].variant = old[i].variant;
            edits[i].rank = old[i].rank; edits[i].field = old[i].field;
            edits[i].enemy_count = old[i].enemy_count;
            memcpy(edits[i].reserved, old[i].reserved, sizeof(edits[i].reserved));
            memcpy(edits[i].str, old[i].str, sizeof(edits[i].str));
            memcpy(edits[i].enemy, old[i].enemy, sizeof(edits[i].enemy));
            migrate_old_overrides(&edits[i], old[i].overrides, old[i].override_count);
        }
        free(old);
        log_write("Migrated %u drafts from project format 02 to 08", count);
    }
    fclose(f);
    edit_count = count;
    *migrated = true;
    log_write("Loaded project %s: %u draft(s)", path, count);
    return true;
}
static void load_project(void)
{
    project_writable = false;
    project_primary_valid = false;
    bool migrated = false;
    const char *candidates[] = {
        DATA_DIR "/project.bin", DATA_DIR "/project.bin.prev", DATA_DIR "/project.bin.first"
    };
    bool loaded = false, existing = false;
    for (unsigned i = 0; i < 3 && !loaded; ++i) {
        struct stat st;
        if (!stat(candidates[i], &st) || errno != ENOENT) existing = true;
        bool m = false;
        if (parse_project_file(candidates[i], &m)) {
            loaded = true; migrated = m;
            project_primary_valid = i == 0;
            if (i) log_warn("Recovered drafts from backup %s", candidates[i]);
        }
    }
    if (!loaded) {
        edit_count = 0;
        project_writable = !existing;
        if (existing) snprintf(status, sizeof(status), "Cannot recover project; saved files kept. See log.");
        return;
    }
    project_writable = true;
    for (unsigned i = 0; i < edit_count; ++i) {
        edits[i].str[0][0][RB_MAX_STR - 1] = 0;
        if (edits[i].is_clone) {
            const RcMission *dm = rc_find(&catalog, edits[i].donor);
            const RcMission *ft = catalog_free_twin(&catalog, dm);
            if (ft && dm && ft != dm) {
                unsigned cleaned = 0;
                for (int l = 0; l < RB_LOCALES; ++l)
                    for (int k = 0; k < RB_STR_FIELDS; ++k)
                        if (!strcmp(edits[i].str[l][k], dm->str[l][k]) &&
                            strcmp(edits[i].str[l][k], ft->str[l][k])) {
                            snprintf(edits[i].str[l][k], rb_string_caps[k], "%s", ft->str[l][k]);
                            ++cleaned;
                        }
                if (cleaned)
                    log_write("Sanitized clone %u donor %u (%s) with free twin %u (%s): %u story string(s) replaced",
                              edits[i].id, edits[i].donor, dm->str[0][0], ft->id, ft->str[0][0], cleaned);
            }
        }
        for (int l = 0; l < RB_LOCALES; ++l)
            for (int k = 0; k < RB_STR_FIELDS; ++k)
                edits[i].str[l][k][rb_string_caps[k] - 1] = 0;
        for (int r = 0; r < RB_MAX_ENEMIES; ++r)
            for (int l = 0; l < RB_LOCALES; ++l) edits[i].enemy[r][l][63] = 0;
        if (edits[i].enemy_count > RB_MAX_ENEMIES) edits[i].enemy_count = 0;
        if (edits[i].override_count > RB_MAX_OVERRIDES) edits[i].override_count = 0;
        for (int oi = 0; oi < edits[i].override_count; ++oi) {
            RbOverride *ov = &edits[i].overrides[oi];
            if (ov->table >= RB_TABLE_COUNT || ov->size == 0 || ov->size > RB_OVERRIDE_BYTES)
                ov->size = 0;
        }
        if (edits[i].class_op_count > RB_MAX_CLASS_OPS) edits[i].class_op_count = 0;
        for (int ci = 0; ci < edits[i].class_op_count; ++ci) {
            RbClassOp *op = &edits[i].class_ops[ci];
            if (op->action > 3 || (op->action != 3 && (!op->target || op->target > 9))) op->action = 0;
        }
        edits[i].bgm_dirty = edits[i].bgm_dirty ? 1 : 0;
        edits[i].lsd_dirty = edits[i].lsd_dirty ? 1 : 0;
        edits[i].reward_dirty = edits[i].reward_dirty ? 1 : 0;
        edits[i].icon_dirty = edits[i].icon_dirty ? 1 : 0;
        if (edits[i].icon_count > RB_MAX_ICONS) edits[i].icon_count = 0;
        edits[i].enemy_icon_dirty = edits[i].enemy_icon_dirty ? 1 : 0;
        if (edits[i].enemy_icon_count > 5) edits[i].enemy_icon_count = 0;
        for (int ii = 0; ii < 5; ++ii)
            if (edits[i].enemy_icons[ii] > 96) edits[i].enemy_icons[ii] = 0;
        edits[i].survival_dirty = edits[i].survival_dirty ? 1 : 0;
        if (edits[i].survival_count > 7) edits[i].survival_count = 0;
        if (!edits[i].survival_count) edits[i].survival_flag = 0;
        else if (!edits[i].survival_flag) edits[i].survival_flag = 1;
        for (int ii = 0; ii < 7; ++ii) {
            if (edits[i].survival_phases[ii] == edits[i].id) edits[i].survival_phases[ii] = 0;
            for (int jj = 0; jj < ii; ++jj)
                if (edits[i].survival_phases[ii] && edits[i].survival_phases[ii] == edits[i].survival_phases[jj])
                    edits[i].survival_phases[ii] = 0;
        }
        edits[i].player_count_dirty = edits[i].player_count_dirty ? 1 : 0;
        if (edits[i].player_count_dirty &&
            edits[i].player_count != 1 && edits[i].player_count != 4) {
            log_warn("Draft[%u] invalid player count %u; ignoring saved player-count mode",
                     i, (unsigned)edits[i].player_count);
            edits[i].player_count_dirty = 0;
        }
        if (!edits[i].player_count_dirty) edits[i].player_count = 0;
        edits[i].spawn_dirty = edits[i].spawn_dirty ? 1 : 0;
        for (int si = 0; si < RB_SPAWN_POINTS; ++si)
            edits[i].spawn_points[si][RB_SPAWN_NAME - 1] = 0;
        if (edits[i].spawn_dirty) {
            bool valid = true;
            for (int si = 0; si < RB_SPAWN_POINTS && valid; ++si) {
                const char *sn = edits[i].spawn_points[si];
                size_t nl = strnlen(sn, RB_SPAWN_NAME);
                if (!nl || nl >= RB_SPAWN_NAME) { valid = false; break; }
                for (size_t sj = 0; sj < nl; ++sj)
                    if ((unsigned char)sn[sj] <= 0x20 || (unsigned char)sn[sj] >= 0x7f)
                        { valid = false; break; }
            }
            if (!valid) log_warn("Draft[%u] has invalid saved StartVolumeName_str entry names", i);
        }
        for (int s = 0; s < 2; ++s) {
            edits[i].lsd_custom[s] = edits[i].lsd_custom[s] ? 1 : 0;
            if (edits[i].lsd[s].effect_count > 3) edits[i].lsd[s].effect_count = 0;
            edits[i].lsd[s].reserved = 0;
            for (int e = 0; e < 3; ++e) edits[i].lsd[s].effects[e].reserved = 0;
        }
        if (!edits[i].reserved[0] && !edits[i].is_clone) {
            const RcMission *cm = rc_find(&catalog, edits[i].id);
            if (cm) edits[i].reserved[0] = cm->category;
        }
        /* A field-ID change always invalidates enemy route/stbl assets.  Older
         * projects may have lost the enemy_dirty flag; re-check it on load so
         * the build refreshes every active model for the destination field. */
        if (!edits[i].is_clone) {
            const RcMission *cm = rc_find(&catalog, edits[i].id);
            if (cm && cm->field != edits[i].field) edits[i].enemy_dirty = 1;
        }
    }
    /* Clone IDs must live in the free-mission 20000..29999 range: the game's
     * MissionOrder parser (god_5DDF4922) classifies IDs by that range, so a
     * 30000+ clone is treated as a story mission. Migrate old 30000+ drafts
     * (and collisions) to the first unused free ID after the highest stock
     * free mission, preserving survival-chain references. */
    uint16_t stock_max_free = catalog_max_mission_id();
    uint8_t clone_keep[RB_MAX_EDITS];
    uint16_t old_ids[RB_MAX_EDITS], new_ids[RB_MAX_EDITS];
    memset(clone_keep, 0, sizeof(clone_keep));
    for (unsigned i = 0; i < edit_count; ++i) {
        old_ids[i] = edits[i].id; new_ids[i] = edits[i].id;
        if (!edits[i].is_clone) continue;
        bool valid = edits[i].id >= 20000 && edits[i].id < 30000 &&
                     !rc_find(&catalog, edits[i].id);
        for (unsigned j = 0; j < i && valid; ++j)
            if (edits[j].is_clone && clone_keep[j] && edits[j].id == edits[i].id) valid = false;
        clone_keep[i] = valid ? 1 : 0;
    }
    unsigned migrated_clones = 0;
    for (unsigned i = 0; i < edit_count; ++i) {
        if (!edits[i].is_clone || clone_keep[i]) continue;
        uint32_t start = stock_max_free >= 20000 && stock_max_free < 29999 ?
                         (uint32_t)stock_max_free + 1u : 20000u;
        uint16_t old_id = edits[i].id;
        bool moved = false;
        for (uint32_t pass = 0; pass < 2 && !moved; ++pass) {
            uint32_t from = pass ? 20000u : start;
            uint32_t to = pass ? start : 30000u;
            for (uint32_t cand = from; cand < to; ++cand) {
                if (rc_find(&catalog, (uint16_t)cand)) continue;
                bool taken = false;
                for (unsigned j = 0; j < edit_count; ++j) {
                    if (j == i || !edits[j].is_clone) continue;
                    uint16_t jid = (j < i) ? new_ids[j] : edits[j].id;
                    if (jid == cand) { taken = true; break; }
                }
                if (taken) continue;
                edits[i].id = (uint16_t)cand;
                new_ids[i] = (uint16_t)cand;
                clone_keep[i] = 1;
                moved = true;
                migrated = true;
                ++migrated_clones;
                log_write("Migrated custom clone ID %u to free-mission slot %u (stock free max %u)",
                          old_id, cand, stock_max_free);
                break;
            }
        }
        if (!moved) log_warn("No free 20000..29999 clone slot for draft ID %u", old_id);
        old_ids[i] = old_id;
    }
    if (migrated_clones) {
        /* Update every survival chain / phase reference to the remapped IDs. */
        for (unsigned i = 0; i < edit_count; ++i) {
            if (!edits[i].is_clone && !edits[i].survival_dirty) continue;
            for (int k = 0; k < 7; ++k) {
                uint16_t p = edits[i].survival_phases[k];
                if (!p) continue;
                for (unsigned j = 0; j < edit_count; ++j) {
                    if (old_ids[j] != new_ids[j] && old_ids[j] == p) {
                        edits[i].survival_phases[k] = new_ids[j];
                        break;
                    }
                }
            }
        }
    }
    if (migrated) save_project();
    log_write("Loaded %u saved mission drafts", edit_count);
    for (unsigned i = 0; i < edit_count; ++i) {
        const RbEdit *e = &edits[i];
        log_write("Draft[%u]: id=%u %s donor=%u field=%u rank=%u time=%u title=\"%s\" dirty(kst=%u meta=%u enemy=%u)",
                  i, (unsigned)e->id, e->is_clone ? "clone" : "stock",
                  (unsigned)e->donor, (unsigned)e->field, (unsigned)e->rank,
                  (unsigned)e->time, e->str[0][ED_TITLE],
                  e->kst_dirty, e->meta_dirty, e->enemy_dirty);
    }
}
static bool ensure_game(char *err, size_t errcap)
{
    if (game.opened) return true;
    if (game_open_tried && !game.opened) { snprintf(err, errcap, "Installed game files are not available; see log."); return false; }
    game_open_tried = true;
    if (!rb_game_open(&game, err, errcap)) {
        snprintf(status, sizeof(status), "%s", err);
        return false;
    }
    return true;
}
static uint16_t catalog_max_mission_id(void)
{
    /* Highest stock free-mission ID in the catalog (20000..29999). */
    uint16_t max_id = 0;
    for (unsigned i = 0; i < catalog.count; ++i) {
        const RcMission *m = &catalog.items[i];
        if (catalog_is_stale_custom_clone(m)) continue;
        if (m->id >= 20000 && m->id < 30000 && m->id > max_id) max_id = m->id;
    }
    return max_id;
}
static bool choose_clone_id_excluding(uint16_t donor, uint16_t skip_id, uint16_t *out)
{
    (void)donor;
    uint32_t max_stock = catalog_max_mission_id();
    /* Custom clones must stay in the game's free-mission ID range
     * (20000..29999) so MissionOrder's god_5DDF4922() check classifies them
     * as free/custom rather than story. Prefer IDs above the highest stock
     * free mission, then fall back to unused gaps. */
    uint32_t start = max_stock >= 20000 && max_stock < 29999 ?
                     (uint32_t)max_stock + 1u : 20000u;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        uint32_t from = pass ? 20000u : start;
        uint32_t to = pass ? start : 30000u;
        for (uint32_t cand = from; cand < to; ++cand) {
            if (rc_find(&catalog, (uint16_t)cand)) continue;
            RbEdit *existing = find_edit((uint16_t)cand);
            if (existing && (uint16_t)cand != skip_id) continue;
            *out = (uint16_t)cand;
            return true;
        }
    }
    return false;
}
static bool choose_clone_id(uint16_t donor, uint16_t *out)
{
    return choose_clone_id_excluding(donor, 0, out);
}

static bool confirm_yesno(const char *message)
{
    int choice = 0;
    for (;;) {
        ui_begin();
        ui_text_box(120, 150, 720, 42, 24, GOLD, "Confirm");
        ui_text_box(120, 220, 720, 100, 20, TEXT, message);
        ui_fill(250, 360, 180, 48, choice == 0 ? SELECTED : PANEL);
        ui_text_box(300, 372, 120, 30, 22, TEXT, "NO");
        ui_fill(530, 360, 180, 48, choice == 1 ? SELECTED : PANEL);
        ui_text_box(580, 372, 120, 30, 22, TEXT, "YES");
        ui_text_box(120, 434, 720, 24, 16, GOLD, "Left/Right select   Cross confirm   Circle cancel");
        ui_present();
        uint32_t p = poll_pressed();
        if (p & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT)) choice ^= 1;
        if (p & (SCE_CTRL_CIRCLE | SCE_CTRL_CROSS)) return (p & SCE_CTRL_CROSS) ? choice == 1 : false;
    }
}

static bool edit_three_bars(const char *title, char *values[RB_LOCALES], const size_t caps[RB_LOCALES], bool multiline)
{
    int sel = 0;
    unsigned skip[RB_LOCALES] = {0, 0, 0};
    bool changed = false;
    for (;;) {
        ui_begin();
        ui_text_box(28, 18, 900, 34, 24, GOLD, title);
        ui_text_box(28, 50, 900, 22, 16, MUTED, "3 stored language slots (English, French, Spanish)");
        for (int i = 0; i < RB_LOCALES; ++i) {
            int y = 78 + i * 146;
            ui_fill(24, y, 912, 136, i == sel ? SELECTED : PANEL);
            char label[32];
            snprintf(label, sizeof(label), "Lang %d:", i + 1);
            ui_text_box(36, y + 5, 140, 26, 19, i == sel ? GOLD : ACCENT, label);
            ui_text_box_scroll(176, y + 8, 744, 120, 18, TEXT, values[i], skip[i]);
        }
        ui_text_box(28, 512, 900, 24, 16, GOLD, "Up/Down language   Cross edit   L/R scroll   Circle keep/back");
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { sel = (sel + RB_LOCALES - 1) % RB_LOCALES; }
        if (p & SCE_CTRL_DOWN) { sel = (sel + 1) % RB_LOCALES; }
        if (p & SCE_CTRL_LEFT) { if (skip[sel]) --skip[sel]; }
        if (p & SCE_CTRL_RIGHT) { ++skip[sel]; }
        if (p & SCE_CTRL_CROSS) {
            char caption[96];
            snprintf(caption, sizeof(caption), "%s (Lang %d)", title, sel + 1);
            if (keyboard(caption, values[sel], caps[sel], multiline)) {
                changed = true; skip[sel] = 0;
            }
        }
        if (p & SCE_CTRL_CIRCLE) return changed;
    }
}

static const char *editor_field_label(unsigned row)
{
    switch (row) {
    case ED_TITLE: return "Mission title (3 languages)";
    case ED_DESC: return "Mission briefing (3 languages)";
    case ED_FIELDNAME: return "Field name (3 languages)";
    case ED_OBJECTIVE: return "Objective label (3 languages)";
    case ED_CONTEXT: return "Context label (3 languages)";
    case ED_TIME: return "Mission timer";
    case ED_RANK: return "Rank / difficulty";
    case ED_FIELD: return "Field ID";
    case ED_PLAYERCOUNT: return "Player count (solo / 4-player NPC)";
    case ED_ENEMIES: return "Enemies / stats / localized names";
    case ED_SPAWNS: return "Enemy spawns (quest_flow.tr2)";
    case ED_ENTRYPOINTS: return "Player/NPC entry points (StartVolumeName)";
    case ED_LINKSUPPORT: return "Link Support Device (2 slots)";
    case ED_REWARDS: return "Mission rewards (32 slots)";
    case ED_ICONS: return "Expected enemy icons (Aragami cards)";
    case ED_ENEMYDB: return "Enemy database";
    case ED_AUDIO: return "Mission BGM slots / preview";
    case ED_SURVIVAL: return "Create Survival Mission";
    default: return "";
    }
}

static uint16_t edit_module_mission(const RbEdit *edit);
static bool reload_encounter(RbEncounter *enc, uint16_t mission_id, const RbEdit *edit,
                             char *err, size_t errcap);
static void open_bgm_screen(void)
{
    if (!bgm_load()) { snprintf(status, sizeof(status), "Missing data/resources.vdb."); return; }
    RbEncounter *enc = calloc(1, sizeof(*enc));
    if (!enc) { snprintf(status, sizeof(status), "Out of memory opening BGM."); return; }
    char err[180] = "";
    if (!reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err))) {
        snprintf(status, sizeof(status), "%s", err);
        free(enc); return;
    }
    if (!enc->bgm_present) {
        snprintf(status, sizeof(status), "This module has no FieldBgm_tbl.");
        rb_game_encounter_free(enc); free(enc); return;
    }
    uint16_t slots[5];
    bool dirty = working.bgm_dirty != 0;
    for (int i = 0; i < 5; ++i) slots[i] = dirty ? working.bgm[i] : (uint16_t)enc->bgm[i];
    unsigned sel = 0, pos = 0, tot = 0;
    bool playing = false;
    char audio_msg[160] = "";
    for (;;) {
        if (playing) {
            int rc = audio_pump(&pos, &tot);
            if (rc >= 0) { if (rc == 1) { audio_end(); playing = false; } }
            else { audio_end(); playing = false; snprintf(audio_msg, sizeof(audio_msg), "Playback error"); }
        }
        ui_begin();
        ui_text_box(28, 14, 900, 32, 23, GOLD, "Mission BGM — FieldBgm_tbl (5 track slots)");
        ui_text_box(28, 48, 900, 22, 15, MUTED, "Each slot is a GameBgm_tbl track ID used by the mission module.");
        unsigned count = bgm_count();
        for (int i = 0; i < 5; ++i) {
            int y = 84 + i * 52;
            ui_fill(28, y, 900, 46, (unsigned)i == sel ? SELECTED : PANEL);
            const RbBgm *b = bgm_at(slots[i]);
            char line[260];
            bool looped = b && b->loop_end > b->loop_start && b->loop_end;
            snprintf(line, sizeof(line), "Slot %d   ID %u   %s%s", i + 1, slots[i],
                     b ? (b->name[0] ? b->name : b->label) : "Invalid track ID",
                     looped ? "  [LOOP]" : "");
            ui_text_box(40, y + 4, 870, 22, 18, TEXT, line);
            snprintf(line, sizeof(line), "%s%s%s", b ? b->label : "", b && b->path[0] ? "   " : "",
                     b ? b->path : "");
            ui_text_box(40, y + 25, 870, 18, 14, MUTED, line);
        }
        if (playing) {
            ui_fill(40, 356, 880, 10, PANEL);
            if (tot) ui_fill(40, 356, 880.0f * (pos > tot ? tot : pos) / tot, 10, ACCENT);
            char prog[96]; snprintf(prog, sizeof(prog), "Playing %u / %u frames", pos, tot);
            ui_text_box(40, 372, 880, 22, 16, ACCENT, prog);
        } else if (audio_msg[0]) {
            ui_text_box(40, 372, 880, 22, 16, MUTED, audio_msg);
        }
        char hint[200];
        snprintf(hint, sizeof(hint), "Up/Down slot   Left/Right adjust ID (1..%u)   Cross choose track   Triangle preview", count ? count - 1 : 0);
        ui_text_box(28, 452, 900, 24, 16, GOLD, hint);
        ui_text_box(28, 480, 900, 24, 16, TEXT, "Circle back to mission editor (Start there saves the draft)");
        ui_text_box(28, 512, 900, 22, 15, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) sel = (sel + 4) % 5;
        if (p & SCE_CTRL_DOWN) sel = (sel + 1) % 5;
        if ((p & SCE_CTRL_LEFT) || (p & SCE_CTRL_RIGHT)) {
            int dir = (p & SCE_CTRL_RIGHT) ? 1 : -1;
            int nv = (int)slots[sel] + dir;
            if (nv < 0) nv = (int)count - 1;
            if (nv >= (int)count) nv = 0;
            if (count) {
                slots[sel] = (uint16_t)nv;
                for (int i = 0; i < 5; ++i) working.bgm[i] = slots[i];
                working.bgm_dirty = 1; working.enemy_dirty = 1; working_dirty = true;
                if (playing) { audio_end(); playing = false; }
            }
        }
        if (p & SCE_CTRL_CROSS) {
            unsigned pick = slots[sel] < count ? slots[sel] : 0;
            unsigned scroll = pick > 5 ? pick - 5 : 0;
            for (;;) {
                if (playing) {
                    int rc = audio_pump(&pos, &tot);
                    if (rc >= 0) { if (rc == 1) { audio_end(); playing = false; } }
                    else { audio_end(); playing = false; }
                }
                ui_begin();
                char head[120];
                snprintf(head, sizeof(head), "Select BGM track for slot %u — %u tracks", sel + 1, count);
                ui_text_box(28, 14, 900, 30, 22, GOLD, head);
                if (pick < scroll) scroll = pick;
                if (pick >= scroll + 12) scroll = pick - 11;
                for (unsigned r = 0; r < 12 && scroll + r < count; ++r) {
                    unsigned idx = scroll + r;
                    int y = 56 + (int)r * 34;
                    ui_fill(28, y, 900, 30, idx == pick ? SELECTED : PANEL);
                    const RbBgm *b = bgm_at(idx);
                    char line[240];
                    bool looped = b && b->loop_end > b->loop_start && b->loop_end;
                    snprintf(line, sizeof(line), "%3u  %-30s  %-5s %s", idx,
                             b ? (b->name[0] ? b->name : b->label) : "?",
                             looped ? "[LOOP]" : "", b ? b->path : "");
                    ui_text_box(40, y + 5, 876, 22, 16, TEXT, line);
                }
                ui_text_box(28, 474, 900, 22, 15, GOLD, "Up/Down track   Left/Right jump 10   Triangle preview   Cross apply   Circle cancel");
                ui_text_box(28, 510, 900, 22, 15, TEXT, status);
                ui_present();
                uint32_t q = poll_pressed();
                if (q & SCE_CTRL_UP) { if (pick) --pick; }
                if (q & SCE_CTRL_DOWN) { if (pick + 1 < count) ++pick; }
                if (q & SCE_CTRL_LEFT) pick = pick > 10 ? pick - 10 : 0;
                if (q & SCE_CTRL_RIGHT) pick = pick + 10 < count ? pick + 10 : count - 1;
                if (q & SCE_CTRL_TRIANGLE) {
                    if (playing) { audio_end(); playing = false; }
                    else {
                        const RbBgm *b = bgm_at(pick);
                        if (b) {
                            audio_msg[0] = 0;
                            if (audio_begin(b, audio_msg, sizeof(audio_msg))) playing = true;
                            else snprintf(audio_msg, sizeof(audio_msg), "Cannot play selected track.");
                        }
                    }
                }
                if (q & SCE_CTRL_CROSS) {
                    if (count) {
                        slots[sel] = (uint16_t)pick;
                        for (int i = 0; i < 5; ++i) working.bgm[i] = slots[i];
                        working.bgm_dirty = 1; working.enemy_dirty = 1; working_dirty = true;
                    }
                    if (playing) { audio_end(); playing = false; }
                    break;
                }
                if (q & SCE_CTRL_CIRCLE) break;
            }
        }
        if (p & SCE_CTRL_TRIANGLE) {
            if (playing) { audio_end(); playing = false; }
            else {
                const RbBgm *b = bgm_at(slots[sel]);
                if (b) {
                    audio_msg[0] = 0;
                    if (audio_begin(b, audio_msg, sizeof(audio_msg))) playing = true;
                    else snprintf(audio_msg, sizeof(audio_msg), "Cannot play selected track.");
                }
            }
        }
        if (p & SCE_CTRL_CIRCLE) { if (playing) audio_end(); break; }
    }
    rb_game_encounter_free(enc);
    free(enc);
}
static uint32_t rd32_local(const RbTr2 *t, uint32_t row)
{
    uint32_t pos = 64 + t->fields * 20 + 4;
    const uint8_t *p = t->data + pos + row * 4;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint16_t edit_module_mission(const RbEdit *edit)
{
    return (edit && edit->is_clone && edit->donor) ? edit->donor : (edit ? edit->id : 0);
}
static bool reload_encounter(RbEncounter *enc, uint16_t mission_id, const RbEdit *edit,
                             char *err, size_t errcap)
{
    rb_game_encounter_free(enc);
    /* Opening screens such as BGM can be the first game-data access; open the
     * installed resource chain and mission.kst before looking up a module. */
    if (!ensure_game(err, errcap)) return false;
    if (!rb_game_encounter_load(&game, mission_id, enc, err, errcap)) return false;
    rb_game_encounter_apply_view(enc, edit);
    return true;
}
static bool refresh_scope_table(RbEncounter *enc, int k, const RbEdit *edit,
                                uint16_t donor_mission, uint16_t donor_class,
                                char *err, size_t errcap)
{
    if (!enc->tab[k].present) return true;
    RbOverride *filtered = calloc(RB_MAX_OVERRIDES, sizeof(*filtered));
    if (!filtered) { snprintf(err, errcap, "Out of memory"); return false; }
    unsigned n = 0;
    for (unsigned i = 0; i < edit->override_count && n < RB_MAX_OVERRIDES; ++i) {
        const RbOverride *ov = &edit->overrides[i];
        if (ov->table != k || !ov->size || ov->donor_mission != donor_mission ||
            ov->donor_class != donor_class) continue;
        if (ov->locale != 0xFF && ov->locale != 0) continue;
        if (rb_tr2_row_index(&enc->tab[k].tr2, ov->row) < 0) continue;
        filtered[n++] = *ov;
    }
    uint8_t *data = malloc(enc->tab[k].size ? enc->tab[k].size : 1);
    if (!data) { free(filtered); snprintf(err, errcap, "Out of memory"); return false; }
    memcpy(data, enc->tab[k].data, enc->tab[k].size);
    size_t size = enc->tab[k].size;
    bool ok = !n || rb_tr2_apply_overrides(&data, &size, k, filtered, n, 0,
                                           donor_mission, donor_class, err, errcap);
    free(filtered);
    if (!ok) { free(data); return false; }
    if (!rb_tr2_parse(data, size, &enc->tab[k].tr2)) {
        free(data); snprintf(err, errcap, "Cannot parse refreshed table"); return false;
    }
    free(enc->tab[k].data);
    enc->tab[k].data = data;
    enc->tab[k].size = size;
    return true;
}
static bool refresh_encounter_table(RbEncounter *enc, int k, const RbEdit *edit,
                                    char *err, size_t errcap)
{
    return refresh_scope_table(enc, k, edit, 0, 0, err, errcap);
}
static bool cell_u32(const RbTr2 *t, int col, uint32_t row, unsigned off, uint32_t *out)
{
    uint32_t len = 0;
    const uint8_t *c = rb_tr2_cell(t, col, row, &len);
    if (!c || off + 4 > len) return false;
    *out = (uint32_t)c[off] | (uint32_t)c[off + 1] << 8 | (uint32_t)c[off + 2] << 16 | (uint32_t)c[off + 3] << 24;
    return true;
}
static bool cell_u16(const RbTr2 *t, int col, uint32_t row, unsigned off, uint16_t *out)
{
    uint32_t len = 0;
    const uint8_t *c = rb_tr2_cell(t, col, row, &len);
    if (!c || off + 2 > len) return false;
    *out = (uint16_t)(c[off] | (uint16_t)c[off + 1] << 8);
    return true;
}
static bool cell_u8(const RbTr2 *t, int col, uint32_t row, unsigned off, uint8_t *out)
{
    uint32_t len = 0;
    const uint8_t *c = rb_tr2_cell(t, col, row, &len);
    if (!c || off >= len) return false;
    *out = c[off];
    return true;
}
static bool number_prompt(const char *title, uint32_t current, uint32_t *out)
{
    char text[32];
    snprintf(text, sizeof(text), "%u", current);
    if (!keyboard(title, text, sizeof(text), false)) return false;
    char *end = NULL;
    unsigned long long value = strtoull(text, &end, 10);
    if (end == text || (end && *end) || value > 0x7fffffffULL) {
        snprintf(status, sizeof(status), "Invalid number: %s", text);
        return false;
    }
    *out = (uint32_t)value;
    return true;
}
static bool signed_number_prompt(const char *title, int current, int *out)
{
    char text[32];
    snprintf(text, sizeof(text), "%d", current);
    if (!keyboard(title, text, sizeof(text), false)) return false;
    char *end = NULL;
    long value = strtol(text, &end, 10);
    if (end == text || (end && *end) || value < -32768 || value > 32767) {
        snprintf(status, sizeof(status), "Invalid number: %s", text);
        return false;
    }
    *out = (int)value;
    return true;
}
typedef struct {
    bool donor;
    uint16_t donor_mission;
    uint16_t donor_class;
} EnemyScope;

static bool prompt_float_value(const char *title, float current, float *out)
{
    char text[48];
    snprintf(text, sizeof(text), "%.4g", current);
    if (!keyboard(title, text, sizeof(text), false)) return false;
    char *end = NULL;
    double v = strtod(text, &end);
    if (end == text || (end && *end)) {
        snprintf(status, sizeof(status), "Invalid decimal: %s", text);
        return false;
    }
    *out = (float)v;
    return true;
}
static const char *cell_scalar_typename(const RbTr2 *t, int col)
{
    return t->col[col].type[0] ? t->col[col].type : "TEXT";
}
static bool format_scalar_cell(const RbTr2 *t, int col, const uint8_t *p, uint32_t len,
                               char *out, size_t cap)
{
    unsigned w = t->col[col].width;
    const char *ty = t->col[col].type;
    if (!p || w == 0 || len < w) { snprintf(out, cap, "?"); return false; }
    if (!strcmp(ty, "INT8")) { snprintf(out, cap, "%d", (int)(int8_t)p[0]); return true; }
    if (!strcmp(ty, "UINT8")) { snprintf(out, cap, "%u", (unsigned)p[0]); return true; }
    if (!strcmp(ty, "INT16")) { snprintf(out, cap, "%d", (int)(int16_t)(p[0] | (uint16_t)p[1] << 8)); return true; }
    if (!strcmp(ty, "UINT16")) { snprintf(out, cap, "%u", (unsigned)(p[0] | (uint16_t)p[1] << 8)); return true; }
    if (!strcmp(ty, "INT32")) { int32_t v = (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24); snprintf(out, cap, "%d", (int)v); return true; }
    if (!strcmp(ty, "UINT32")) { uint32_t v = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; snprintf(out, cap, "%u", v); return true; }
    if (!strcmp(ty, "FLOAT32")) {
        uint32_t bits = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        float f; memcpy(&f, &bits, sizeof(f));
        snprintf(out, cap, "%.4g", f);
        return true;
    }
    snprintf(out, cap, "<%u bytes>", len);
    return false;
}
static void format_cell_preview(const RbTr2 *t, int col, uint32_t row, char *out, size_t cap)
{
    if (!out || !cap) return;
    uint32_t len = 0;
    const uint8_t *p = rb_tr2_cell(t, col, row, &len);
    if (!p) { snprintf(out, cap, "<missing>"); return; }
    unsigned w = t->col[col].width;
    if (w == 0) {
        size_t n = strnlen((const char *)p, len < cap - 1 ? len : cap - 1);
        memcpy(out, p, n); out[n] = 0;
        return;
    }
    unsigned count = len / w;
    if (count <= 1) { format_scalar_cell(t, col, p, len, out, cap); return; }
    size_t at = (size_t)snprintf(out, cap, "[%u] ", count);
    for (unsigned i = 0; i < count && i < 4 && at + 24 < cap; ++i) {
        char tmp[32];
        format_scalar_cell(t, col, p + i * w, w, tmp, sizeof(tmp));
        at += (size_t)snprintf(out + at, cap - at, "%s%s", i ? "," : "", tmp);
    }
    if (count > 4 && at + 6 < cap) snprintf(out + at, cap - at, ",...");
}
static bool prompt_cell_scalar(const char *title, const RbTr2 *t, int col,
                               const uint8_t *p, uint32_t len, uint8_t out[4], unsigned *out_size)
{
    unsigned w = t->col[col].width;
    const char *ty = t->col[col].type;
    if (!w || len < w) return false;
    if (!strcmp(ty, "FLOAT32")) {
        uint32_t bits = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        float cur; memcpy(&cur, &bits, sizeof(cur));
        float v = cur;
        if (!prompt_float_value(title, cur, &v)) return false;
        uint32_t b; memcpy(&b, &v, sizeof(b));
        out[0] = (uint8_t)b; out[1] = (uint8_t)(b >> 8); out[2] = (uint8_t)(b >> 16); out[3] = (uint8_t)(b >> 24);
        *out_size = 4;
        return true;
    }
    bool is_signed = !strncmp(ty, "INT", 3);
    char text[48];
    format_scalar_cell(t, col, p, w, text, sizeof(text));
    if (!keyboard(title, text, sizeof(text), false)) return false;
    char *end = NULL;
    if (is_signed) {
        long long v = strtoll(text, &end, 0);
        if (end == text || (end && *end)) { snprintf(status, sizeof(status), "Invalid number: %s", text); return false; }
        long long lo = w == 1 ? -128 : w == 2 ? -32768 : -2147483648LL;
        long long hi = w == 1 ? 127 : w == 2 ? 32767 : 2147483647LL;
        if (v < lo || v > hi) { snprintf(status, sizeof(status), "Value must be %lld..%lld", lo, hi); return false; }
        uint64_t u = (uint64_t)(int64_t)v;
        for (unsigned i = 0; i < w; ++i) out[i] = (uint8_t)(u >> (8 * i));
    } else {
        unsigned long long v = strtoull(text, &end, 0);
        if (end == text || (end && *end)) { snprintf(status, sizeof(status), "Invalid number: %s", text); return false; }
        unsigned long long hi = w == 1 ? 255ull : w == 2 ? 65535ull : 4294967295ull;
        if (v > hi) { snprintf(status, sizeof(status), "Value must be 0..%llu", hi); return false; }
        for (unsigned i = 0; i < w; ++i) out[i] = (uint8_t)(v >> (8 * i));
    }
    *out_size = w;
    return true;
}
static bool prompt_string_cell(const char *title, const uint8_t *p, uint32_t len,
                               char *out, unsigned cap)
{
    char text[RB_OVERRIDE_BYTES];
    memset(text, 0, sizeof(text));
    size_t n = strnlen((const char *)p, len);
    if (n >= sizeof(text)) n = sizeof(text) - 1;
    memcpy(text, p, n); text[n] = 0;
    if (!keyboard(title, text, cap < sizeof(text) ? cap : sizeof(text), false)) return false;
    snprintf(out, cap, "%s", text);
    return true;
}
static bool load_enemy_scope(RbEncounter *enc, const EnemyScope *sc, char *err, size_t cap)
{
    uint16_t mod = sc->donor ? sc->donor_mission : edit_module_mission(&working);
    if (!rb_game_encounter_load(&game, mod, enc, err, cap)) return false;
    rb_game_encounter_apply_scope(enc, &working, sc->donor ? sc->donor_mission : 0,
                                  sc->donor ? sc->donor_class : 0);
    return true;
}
static bool class_row_matches(const RbTr2 *t, int table, uint32_t row_index, uint32_t row_id, uint16_t cls)
{
    if (!cls) return true;
    if (table == RB_TAB_EN_BASE) return row_id == cls;
    if (table >= RB_TAB_EN_ATK && table <= RB_TAB_EN_HIT_DEF) return row_id % 10u == cls;
    uint32_t len = 0;
    const uint8_t *cell = rb_tr2_cell(t, 0, row_index, &len);
    if (!cell || !len) return false;
    if (table == RB_TAB_VIRTUAL_MOTION) {
        if (cell[0] >= '0' && cell[0] <= '9') return (uint32_t)(cell[0] - '0') == cls;
        return true;
    }
    return cell[0] == cls;
}
static unsigned count_class_rows(const RbEncounter *enc, int table, uint16_t cls)
{
    if (!enc->tab[table].present) return 0;
    const RbTr2 *t = &enc->tab[table].tr2;
    unsigned n = 0;
    for (uint32_t r = 0; r < t->count; ++r)
        if (class_row_matches(t, table, r, rd32_local(t, r), cls)) ++n;
    return n;
}
static void mark_override_dirty(void)
{
    working.enemy_dirty = 1;
    working_dirty = true;
}
static void open_scope_table_columns(RbEncounter *enc, const EnemyScope *sc, int table, uint32_t row_index)
{
    if (!enc->tab[table].present) return;
    unsigned sel = 0, scroll = 0;
    char err[160] = "";
    for (;;) {
        RbTr2 *t = &enc->tab[table].tr2;
        if (row_index >= t->count) return;
        uint32_t row_id = rd32_local(t, row_index);
        if (sel >= t->fields) sel = t->fields ? t->fields - 1 : 0;
        unsigned page = 8;
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + page) scroll = sel - page + 1;
        ui_begin();
        char title[220];
        snprintf(title, sizeof(title), "%s%s  row %u  — %u columns (%s)", sc->donor ? "DONOR " : "",
                 rb_table_names[table], row_id, t->fields,
                 sc->donor ? "edits apply when this class is imported" : "target module edits");
        ui_text_box(24, 10, 912, 30, 21, GOLD, title);
        for (unsigned r = 0; r < page && scroll + r < t->fields; ++r) {
            unsigned c = scroll + r;
            int y = 54 + (int)r * 45;
            ui_fill(24, y, 912, 40, c == sel ? SELECTED : PANEL);
            char val[150];
            format_cell_preview(t, (int)c, row_index, val, sizeof(val));
            char label[120];
            snprintf(label, sizeof(label), "%-46s %s", t->col[c].name, cell_scalar_typename(t, (int)c));
            ui_text_box(34, y + 2, 640, 17, 14, ACCENT, label);
            ui_text_box(34, y + 20, 890, 18, 15, TEXT, val);
        }
        ui_text_box(24, 468, 912, 20, 14, GOLD,
                    "Up/Down column   L/R page   Cross edit value/array   Circle back   (edits saved with draft)");
        ui_text_box(24, 496, 912, 20, 14, MUTED, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; else sel = t->fields ? t->fields - 1 : 0; }
        if (p & SCE_CTRL_DOWN) { if (t->fields) sel = (sel + 1) % t->fields; }
        if (p & (SCE_CTRL_LEFT | SCE_CTRL_LTRIGGER)) { if (sel >= page) sel -= page; }
        if (p & (SCE_CTRL_RIGHT | SCE_CTRL_RTRIGGER)) { sel += page; if (sel >= t->fields) sel = t->fields ? t->fields - 1 : 0; }
        if (p & SCE_CTRL_CIRCLE) break;
        if (!(p & SCE_CTRL_CROSS) || !t->fields || sel >= t->fields) continue;
        uint32_t len = 0;
        const uint8_t *cell = rb_tr2_cell(t, (int)sel, row_index, &len);
        if (!cell) continue;
        int col = (int)sel;
        unsigned w = t->col[col].width;
        if (w == 0) {
            if (table == RB_TAB_EN_BASE && !strcmp(t->col[col].name, "en_base_display_name")) {
                char cur[RB_LOCALES][RB_OVERRIDE_BYTES];
                for (int l = 0; l < RB_LOCALES; ++l) {
                    snprintf(cur[l], sizeof(cur[l]), "%.*s", (int)strnlen((const char *)cell, len), (const char *)cell);
                    const RbOverride *ov = NULL;
                    for (unsigned oi = 0; oi < working.override_count; ++oi) {
                        const RbOverride *o = &working.overrides[oi];
                        if (o->table == table && o->row == row_id && o->column == col && o->offset == 0 &&
                            o->donor_mission == (sc->donor ? sc->donor_mission : 0) &&
                            o->donor_class == (sc->donor ? sc->donor_class : 0) &&
                            o->locale == (uint8_t)l) { ov = o; break; }
                    }
                    if (ov) snprintf(cur[l], sizeof(cur[l]), "%s", (const char *)ov->value);
                }
                char *vals[RB_LOCALES] = {cur[0], cur[1], cur[2]};
                size_t caps[RB_LOCALES] = {64, 64, 64};
                if (edit_three_bars(t->col[col].name, vals, caps, false)) {
                    bool ok = true;
                    for (int l = 0; l < RB_LOCALES && ok; ++l) {
                        unsigned n = (unsigned)strlen(vals[l]) + 1;
                        ok = rb_override_set_scoped(&working, table, row_id, col, 0,
                                                    sc->donor ? sc->donor_mission : 0,
                                                    sc->donor ? sc->donor_class : 0, l, vals[l], n);
                    }
                    if (ok) {
                        mark_override_dirty();
                        if (!refresh_scope_table(enc, table, &working,
                                                 sc->donor ? sc->donor_mission : 0,
                                                 sc->donor ? sc->donor_class : 0,
                                                 err, sizeof(err))) snprintf(status, sizeof(status), "%s", err);
                        else snprintf(status, sizeof(status), "Display name updated.");
                    } else snprintf(status, sizeof(status), "Override limit reached.");
                }
            } else {
                char text[RB_OVERRIDE_BYTES];
                if (prompt_string_cell(t->col[col].name, cell, len, text, sizeof(text))) {
                    if (rb_override_set_scoped(&working, table, row_id, col, 0,
                                               sc->donor ? sc->donor_mission : 0,
                                               sc->donor ? sc->donor_class : 0, -1,
                                               text, (unsigned)strlen(text) + 1)) {
                        mark_override_dirty();
                        if (!refresh_scope_table(enc, table, &working,
                                                 sc->donor ? sc->donor_mission : 0,
                                                 sc->donor ? sc->donor_class : 0,
                                                 err, sizeof(err))) snprintf(status, sizeof(status), "%s", err);
                        else snprintf(status, sizeof(status), "Text value updated.");
                    } else snprintf(status, sizeof(status), "Override limit reached.");
                }
            }
        } else if (len > w) {
            unsigned count = len / w;
            unsigned ei = 0;
            for (;;) {
                t = &enc->tab[table].tr2;
                cell = rb_tr2_cell(t, col, row_index, &len);
                if (!cell || len < w) break;
                if (ei >= count) ei = count ? count - 1 : 0;
                ui_begin();
                char title[200];
                snprintf(title, sizeof(title), "%s  row %u  [%u/%u]  (%s)", t->col[col].name, row_id,
                         ei + 1, count, t->col[col].type);
                ui_text_box(30, 16, 900, 30, 21, GOLD, title);
                unsigned start = ei > 9 ? ei - 9 : 0;
                for (unsigned r = 0; r < 10 && start + r < count; ++r) {
                    unsigned idx = start + r;
                    int y = 64 + (int)r * 38;
                    ui_fill(30, y, 900, 34, idx == ei ? SELECTED : PANEL);
                    char val[96];
                    format_scalar_cell(t, col, cell + idx * w, w, val, sizeof(val));
                    char line[180];
                    snprintf(line, sizeof(line), "[%u]  %s", idx, val);
                    ui_text_box(44, y + 7, 870, 22, 17, TEXT, line);
                }
                ui_text_box(30, 462, 900, 22, 15, GOLD,
                            "Up/Down element   Cross edit value   Circle back to columns");
                ui_text_box(30, 494, 900, 20, 14, TEXT, status);
                ui_present();
                uint32_t q = poll_pressed();
                if (q & SCE_CTRL_UP) { if (ei) --ei; else ei = count - 1; }
                if (q & SCE_CTRL_DOWN) ei = (ei + 1) % count;
                if (q & SCE_CTRL_CIRCLE) break;
                if (q & SCE_CTRL_CROSS) {
                    uint8_t bytes[4] = {0}; unsigned bsz = 0;
                    char ttl[120];
                    snprintf(ttl, sizeof(ttl), "%s [%u]", t->col[col].name, ei);
                    if (prompt_cell_scalar(ttl, t, col, cell + ei * w, w, bytes, &bsz)) {
                        if (rb_override_set_scoped(&working, table, row_id, col, ei * w,
                                                   sc->donor ? sc->donor_mission : 0,
                                                   sc->donor ? sc->donor_class : 0, -1, bytes, bsz)) {
                            mark_override_dirty();
                            if (!refresh_scope_table(enc, table, &working,
                                                     sc->donor ? sc->donor_mission : 0,
                                                     sc->donor ? sc->donor_class : 0,
                                                     err, sizeof(err))) snprintf(status, sizeof(status), "%s", err);
                            else snprintf(status, sizeof(status), "Array element updated.");
                        } else snprintf(status, sizeof(status), "Override limit reached.");
                    }
                }
            }
        } else {
            uint8_t bytes[4] = {0}; unsigned bsz = 0;
            if (prompt_cell_scalar(t->col[col].name, t, col, cell, w, bytes, &bsz)) {
                if (rb_override_set_scoped(&working, table, row_id, col, 0,
                                           sc->donor ? sc->donor_mission : 0,
                                           sc->donor ? sc->donor_class : 0, -1, bytes, bsz)) {
                    mark_override_dirty();
                    if (!refresh_scope_table(enc, table, &working,
                                             sc->donor ? sc->donor_mission : 0,
                                             sc->donor ? sc->donor_class : 0,
                                             err, sizeof(err))) snprintf(status, sizeof(status), "%s", err);
                    else snprintf(status, sizeof(status), "Value updated.");
                } else snprintf(status, sizeof(status), "Override limit reached.");
            }
        }
    }
}

static void open_scope_table_rows(RbEncounter *enc, const EnemyScope *sc, int table, uint16_t filter_class)
{
    if (!enc->tab[table].present) return;
    RbTr2 *t0 = &enc->tab[table].tr2;
    uint32_t *rows = calloc(t0->count ? t0->count : 1, sizeof(*rows));
    if (!rows) { snprintf(status, sizeof(status), "Out of memory"); return; }
    unsigned count = 0;
    for (uint32_t r = 0; r < t0->count; ++r)
        if (class_row_matches(t0, table, r, rd32_local(t0, r), filter_class)) rows[count++] = r;
    if (!count) { free(rows); snprintf(status, sizeof(status), "No rows for class %u in %s.", filter_class, rb_table_names[table]); return; }
    unsigned sel = 0, scroll = 0;
    for (;;) {
        RbTr2 *t = &enc->tab[table].tr2;
        ui_begin();
        char title[220];
        snprintf(title, sizeof(title), "%s%s — %u rows%s", sc->donor ? "DONOR " : "",
                 rb_table_names[table], count,
                 filter_class ? " (selected class)" : "");
        ui_text_box(24, 12, 912, 30, 21, GOLD, title);
        unsigned page = 10;
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + page) scroll = sel - page + 1;
        for (unsigned r = 0; r < page && scroll + r < count; ++r) {
            unsigned idx = scroll + r;
            uint32_t row = rows[idx];
            int y = 56 + (int)r * 39;
            ui_fill(24, y, 912, 35, idx == sel ? SELECTED : PANEL);
            uint32_t rid = rd32_local(t, row);
            char preview[180] = "";
            int name_col = -1;
            for (uint32_t c = 0; c < t->fields; ++c) {
                if (strstr(t->col[c].name, "display_name") || strstr(t->col[c].name, "_name") ||
                    strstr(t->col[c].name, "_ascii_name")) { name_col = (int)c; break; }
            }
            if (name_col >= 0) format_cell_preview(t, name_col, row, preview + strlen(preview), sizeof(preview));
            else format_cell_preview(t, 0, row, preview, sizeof(preview));
            char line[300];
            snprintf(line, sizeof(line), "row %-8u  %s", rid, preview);
            /* row IDs are 32-bit; show up to 10 digits safely */
            snprintf(line, sizeof(line), "row %u  %s", rid, preview);
            ui_text_box(36, y + 7, 890, 22, 16, TEXT, line);
        }
        ui_text_box(24, 470, 912, 22, 15, GOLD,
                    "Up/Down row   L/R page   Cross edit columns   Circle back");
        ui_text_box(24, 500, 912, 20, 14, MUTED, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; }
        if (p & SCE_CTRL_DOWN) { if (sel + 1 < count) ++sel; }
        if (p & (SCE_CTRL_LEFT | SCE_CTRL_LTRIGGER)) { if (sel >= page) sel -= page; else sel = 0; }
        if (p & (SCE_CTRL_RIGHT | SCE_CTRL_RTRIGGER)) { sel += page; if (sel >= count) sel = count - 1; }
        if (p & SCE_CTRL_CIRCLE) break;
        if (p & SCE_CTRL_CROSS) open_scope_table_columns(enc, sc, table, rows[sel]);
    }
    free(rows);
}

static void open_scope_table_menu(RbEncounter *enc, const EnemyScope *sc, uint16_t filter_class)
{
    int tables[RB_TABLE_COUNT]; unsigned counts[RB_TABLE_COUNT]; unsigned n = 0;
    for (int k = 0; k < RB_TABLE_COUNT; ++k) {
        if (!enc->tab[k].present) continue;
        unsigned c = filter_class ? count_class_rows(enc, k, filter_class) : enc->tab[k].tr2.count;
        if (!c) continue;
        if (filter_class && (k == RB_TAB_QUEST_FLOW || k == RB_TAB_ENEMY_ENTRY || k == RB_TAB_DIG)) continue;
        tables[n] = k; counts[n] = c; ++n;
    }
    if (!n) { snprintf(status, sizeof(status), "No editable tables present in this module."); return; }
    unsigned sel = 0, scroll = 0;
    for (;;) {
        ui_begin();
        char title[220];
        snprintf(title, sizeof(title), "%s encounter tables%s", sc->donor ? "Donor class" : "Mission",
                 filter_class ? " — selected enemy class" : "");
        ui_text_box(24, 12, 912, 30, 22, GOLD, title);
        unsigned page = 10;
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + page) scroll = sel - page + 1;
        for (unsigned r = 0; r < page && scroll + r < n; ++r) {
            unsigned idx = scroll + r;
            int y = 58 + (int)r * 39;
            ui_fill(24, y, 912, 35, idx == sel ? SELECTED : PANEL);
            char line[220];
            snprintf(line, sizeof(line), "%-24s  %u row(s)", rb_table_names[tables[idx]], counts[idx]);
            ui_text_box(38, y + 7, 880, 22, 17, TEXT, line);
        }
        ui_text_box(24, 462, 912, 22, 15, GOLD,
                    "Up/Down table   Cross browse rows/columns   Circle back");
        ui_text_box(24, 492, 912, 20, 14, MUTED, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; else sel = n - 1; }
        if (p & SCE_CTRL_DOWN) sel = (sel + 1) % n;
        if (p & SCE_CTRL_CIRCLE) break;
        if (p & SCE_CTRL_CROSS) {
            int k = tables[sel];
            if (filter_class && k == RB_TAB_EN_BASE) {
                RbTr2 *t = &enc->tab[k].tr2;
                for (uint32_t r = 0; r < t->count; ++r)
                    if (rd32_local(t, r) == filter_class) { open_scope_table_columns(enc, sc, k, r); break; }
            } else open_scope_table_rows(enc, sc, k, filter_class);
        }
    }
}

static void open_enemy_class_editor(const EnemyScope *sc, uint16_t class_id, const char *label)
{
    char err[200] = "";
    if (!ensure_game(err, sizeof(err))) { snprintf(status, sizeof(status), "%s", err); return; }
    RbEncounter *enc = calloc(1, sizeof(*enc));
    if (!enc) { snprintf(status, sizeof(status), "Out of memory"); return; }
    if (!load_enemy_scope(enc, sc, err, sizeof(err))) {
        snprintf(status, sizeof(status), "%s", err);
        free(enc); return;
    }
    char remember[200];
    snprintf(remember, sizeof(remember), "Enemy class %u — %s", class_id, label ? label : "");
    snprintf(status, sizeof(status), "%s", remember);
    open_scope_table_menu(enc, sc, class_id);
    rb_game_encounter_free(enc);
    free(enc);
}

static void open_enemy_module_tables(void)
{
    char err[200] = "";
    if (!ensure_game(err, sizeof(err))) { snprintf(status, sizeof(status), "%s", err); return; }
    EnemyScope sc = {false, 0, 0};
    RbEncounter *enc = calloc(1, sizeof(*enc));
    if (!enc) { snprintf(status, sizeof(status), "Out of memory"); return; }
    if (!load_enemy_scope(enc, &sc, err, sizeof(err))) {
        snprintf(status, sizeof(status), "%s", err);
        free(enc); return;
    }
    open_scope_table_menu(enc, &sc, 0);
    rb_game_encounter_free(enc);
    free(enc);
}

static void open_enemy_db_screen(void)
{
    if (!enemy_db_load()) { snprintf(status, sizeof(status), "Missing data/enemies.vdb"); return; }
    unsigned total = enemy_db_count(), sel = 0, scroll = 0;
    for (;;) {
        ui_begin();
        ui_text_box(28, 14, 900, 30, 23, GOLD, "Enemy database — sorted by MS_ model");
        char head[180];
        snprintf(head, sizeof(head), "%u unique enemy classes across all PCSE00789 mission modules", total);
        ui_text_box(28, 44, 900, 22, 15, MUTED, head);
        unsigned page = 10;
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + page) scroll = sel - page + 1;
        for (unsigned r = 0; r < page && scroll + r < total; ++r) {
            const RbEnemyRecord *e = enemy_db_at(scroll + r);
            if (!e) continue;
            int y = 72 + (int)r * 38;
            ui_fill(24, y, 912, 34, scroll + r == sel ? SELECTED : PANEL);
            char line[260];
            snprintf(line, sizeof(line), "%-22s %-20s D%-5u C%-2u HP %-7u fam %-3u",
                     e->model, e->display, e->donor, e->class_id, e->hp[0], e->family);
            ui_text_box(34, y + 7, 894, 24, 16, TEXT, line);
        }
        if (total) {
            const RbEnemyRecord *e = enemy_db_at(sel);
            char detail[260];
            snprintf(detail, sizeof(detail), "Internal %s | HP %u/%u/%u/%u | limit %u | genus %u | field %u",
                     e->behavior, e->hp[0], e->hp[1], e->hp[2], e->hp[3], e->limit, e->genus, e->field);
            ui_text_box(28, 462, 900, 22, 15, ACCENT, detail);
        }
        ui_text_box(28, 494, 900, 24, 16, GOLD, "Up/Down browse   L/R jump 50   Circle back");
        ui_text_box(28, 518, 900, 20, 14, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; }
        if (p & SCE_CTRL_DOWN) { if (sel + 1 < total) ++sel; }
        if (p & (SCE_CTRL_LEFT | SCE_CTRL_LTRIGGER)) sel = sel > 50 ? sel - 50 : 0;
        if (p & (SCE_CTRL_RIGHT | SCE_CTRL_RTRIGGER)) { sel += 50; if (sel >= total) sel = total ? total - 1 : 0; }
        if (p & SCE_CTRL_CIRCLE) return;
    }
}

/* Returns -2 to restore the current class, -1 to cancel, or a donor record index. */
static int open_enemy_db_pick(const char *title, bool allow_restore)
{
    if (!enemy_db_load()) { snprintf(status, sizeof(status), "Missing data/enemies.vdb"); return -1; }
    unsigned total = enemy_db_count(), sel = 0, scroll = 0;
    if (!total) { snprintf(status, sizeof(status), "Enemy database is empty."); return -1; }
    unsigned rows = total + (allow_restore ? 1 : 0);
    for (;;) {
        ui_begin();
        ui_text_box(28, 12, 900, 30, 22, GOLD, title ? title : "Enemy database — choose donor class");
        ui_text_box(28, 42, 900, 22, 15, MUTED, "Sorted by MS_ model. Cross applies the highlighted choice; Circle cancels.");
        unsigned page = 10;
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + page) scroll = sel - page + 1;
        for (unsigned r = 0; r < page && scroll + r < rows; ++r) {
            unsigned idx = scroll + r;
            int y = 72 + (int)r * 35;
            ui_fill(24, y, 912, 31, idx == sel ? SELECTED : PANEL);
            char line[280];
            if (allow_restore && idx == 0) {
                snprintf(line, sizeof(line), "[Restore original class and discard its replacement/deletion]");
            } else {
                const RbEnemyRecord *e = enemy_db_at(idx - (allow_restore ? 1 : 0));
                if (!e) continue;
                snprintf(line, sizeof(line), "%-22s %-20s D%-5u C%-2u HP %-7u fam %-3u fld %u",
                         e->model, e->display, e->donor, e->class_id, e->hp[0], e->family, e->field);
            }
            ui_text_box(34, y + 5, 894, 22, 16, TEXT, line);
        }
        unsigned di = allow_restore ? (sel > 0 ? sel - 1 : 0) : sel;
        const RbEnemyRecord *e = enemy_db_at(di);
        if (e && !(allow_restore && sel == 0)) {
            char detail[260];
            snprintf(detail, sizeof(detail), "Internal %s | HP %u/%u/%u/%u | limit %u | genus %u",
                     e->behavior, e->hp[0], e->hp[1], e->hp[2], e->hp[3], e->limit, e->genus);
            ui_text_box(28, 450, 900, 22, 15, ACCENT, detail);
        }
        ui_text_box(28, 480, 900, 24, 16, GOLD, "Up/Down choose   L/R jump 50   Cross apply   Circle cancel");
        ui_text_box(28, 512, 900, 22, 15, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; }
        if (p & SCE_CTRL_DOWN) { if (sel + 1 < rows) ++sel; }
        if (p & (SCE_CTRL_LEFT | SCE_CTRL_LTRIGGER)) sel = sel > 50 ? sel - 50 : 0;
        if (p & (SCE_CTRL_RIGHT | SCE_CTRL_RTRIGGER)) { sel += 50; if (sel >= rows) sel = rows - 1; }
        if (p & SCE_CTRL_CROSS) {
            if (allow_restore && sel == 0) return -2;
            return (int)(sel - (allow_restore ? 1 : 0));
        }
        if (p & SCE_CTRL_CIRCLE) return -1;
    }
}

static const RbClassOp *class_op_find(const RbEdit *e, unsigned target)
{
    if (!target) return NULL;
    for (unsigned i = 0; i < e->class_op_count; ++i)
        if (e->class_ops[i].action && e->class_ops[i].target == target) return &e->class_ops[i];
    return NULL;
}
static void class_op_clear(RbEdit *e, unsigned target)
{
    if (!target) return;
    for (unsigned i = 0; i < e->class_op_count; ) {
        if (e->class_ops[i].target == target) {
            for (unsigned j = i; j + 1 < e->class_op_count; ++j) e->class_ops[j] = e->class_ops[j + 1];
            --e->class_op_count;
        } else ++i;
    }
}
static bool class_op_set(RbEdit *e, uint8_t action, uint8_t target, uint16_t donor_mission, uint16_t donor_class)
{
    if (action != 3) class_op_clear(e, target);
    if (e->class_op_count >= RB_MAX_CLASS_OPS) return false;
    RbClassOp *op = &e->class_ops[e->class_op_count++];
    memset(op, 0, sizeof(*op));
    op->action = action; op->target = action == 3 ? 0 : target;
    op->donor_mission = donor_mission; op->donor_class = donor_class;
    return true;
}
static void class_op_remove_add(RbEdit *e, unsigned ordinal)
{
    unsigned seen = 0;
    for (unsigned i = 0; i < e->class_op_count; ++i) {
        if (e->class_ops[i].action != 3) continue;
        if (seen++ != ordinal) continue;
        for (unsigned j = i; j + 1 < e->class_op_count; ++j) e->class_ops[j] = e->class_ops[j + 1];
        --e->class_op_count;
        return;
    }
}
static unsigned spawn_rows_for_class(const RbEncounter *enc, unsigned class_id)
{
    if (!enc || !enc->tab[RB_TAB_QUEST_FLOW].present) return 0;
    const RbTr2 *t = &enc->tab[RB_TAB_QUEST_FLOW].tr2;
    int col = rb_tr2_column(t, "quest_flow_enemy_entry_class_id");
    if (col < 0) return 0;
    unsigned n = 0;
    for (uint32_t r = 0; r < t->count; ++r) {
        uint8_t v = 0;
        if (cell_u8(t, col, r, 0, &v) && v == class_id) ++n;
    }
    return n;
}

static void open_enemy_class_detail(RbEnemies *en, unsigned row);
typedef struct {
    uint8_t kind;          /* 0 base/kept class, 1 donor replacement/add, 2 deleted target */
    uint8_t old_class;     /* original target class ID (for base/replaced/deleted) */
    uint8_t dest_id;       /* effective 1-based class ID for base/replaced/added */
    uint8_t add_ordinal;
    uint16_t donor_mission, donor_class;
    int en_row;            /* original RbEnemies row for base/deleted target */
    char internal[64];
    char display[64];
    char model[64];
} EnemyListEntry;

static int enemy_entry_cmp(const void *a, const void *b)
{
    const EnemyListEntry *x = a, *y = b;
    /* Show the effective class assignment order C1..Cn: deletion compacts
     * IDs downward and additions append at the end. */
    if (x->dest_id != y->dest_id) return x->dest_id < y->dest_id ? -1 : 1;
    if (x->old_class != y->old_class) return x->old_class < y->old_class ? -1 : 1;
    int c = strcasecmp(x->model, y->model);
    if (c) return c;
    return strcasecmp(x->display, y->display);
}

static int find_en_row(const RbEnemies *en, unsigned class_id)
{
    for (unsigned r = 0; r < en->rows; ++r) if (en->ids[r] == class_id) return (int)r;
    return -1;
}

static unsigned build_enemy_entries(const RbEnemies *en, const RbEdit *edit,
                                    EnemyListEntry *entries, unsigned cap,
                                    char *err, size_t errcap)
{
    RbClassOption opts[RB_MAX_ENEMIES + 6];
    unsigned nopt = 0;
    unsigned count = 0;
    uint16_t mission = edit->is_clone && edit->donor ? edit->donor : edit->id;
    bool opts_ok = rb_game_class_options(&game, mission, edit, opts, RB_MAX_ENEMIES, &nopt, err, errcap);
    if (opts_ok) {
        unsigned add_seen = 0;
        for (unsigned i = 0; i < nopt && count < cap; ++i) {
            EnemyListEntry *e = &entries[count++];
            memset(e, 0, sizeof(*e));
            e->kind = opts[i].kind ? 1 : 0;
            e->old_class = opts[i].old_class;
            e->dest_id = (uint8_t)(i + 1);
            e->donor_mission = opts[i].donor_mission;
            e->donor_class = opts[i].donor_class;
            snprintf(e->internal, sizeof(e->internal), "%s", opts[i].internal);
            snprintf(e->display, sizeof(e->display), "%s", opts[i].display);
            snprintf(e->model, sizeof(e->model), "%s", opts[i].model);
            int r = e->old_class ? find_en_row(en, e->old_class) : -1;
            e->en_row = r;
            if (opts[i].kind == 1 && !opts[i].old_class) e->add_ordinal = add_seen++;
            if (r >= 0 && opts[i].kind == 0) {
                for (int l = 0; l < RB_LOCALES; ++l)
                    if (edit->enemy_count > (unsigned)r) {
                        snprintf(e->display, sizeof(e->display), "%s", edit->enemy[r][0]);
                        break;
                    }
            }
        }
    } else {
        for (unsigned r = 0; r < en->rows && count < cap; ++r) {
            EnemyListEntry *e = &entries[count++];
            memset(e, 0, sizeof(*e));
            e->kind = 0; e->old_class = (uint8_t)en->ids[r]; e->dest_id = (uint8_t)(r + 1);
            e->en_row = (int)r;
            snprintf(e->internal, sizeof(e->internal), "%s", en->internal[r]);
            snprintf(e->display, sizeof(e->display), "%s",
                     r < edit->enemy_count ? edit->enemy[r][0] : en->display[r][0]);
            snprintf(e->model, sizeof(e->model), "%s", en->model[r]);
        }
    }
    qsort(entries, count, sizeof(*entries), enemy_entry_cmp);
    return count;
}

static unsigned count_deleted_classes(const RbEdit *edit)
{
    unsigned n = 0;
    for (unsigned i = 0; i < edit->class_op_count && i < RB_MAX_CLASS_OPS; ++i)
        if (edit->class_ops[i].action == 2) ++n;
    return n;
}

static void restore_deleted_classes(RbEdit *edit)
{
    for (unsigned i = 0; i < edit->class_op_count && i < RB_MAX_CLASS_OPS; ) {
        if (edit->class_ops[i].action != 2) { ++i; continue; }
        for (unsigned j = i; j + 1 < edit->class_op_count; ++j)
            edit->class_ops[j] = edit->class_ops[j + 1];
        --edit->class_op_count;
    }
}

static void open_enemy_screen(void)
{
    char err[180] = "";
    if (!ensure_game(err, sizeof(err))) { snprintf(status, sizeof(status), "%s", err); return; }
    RbEnemies *en = calloc(1, sizeof(*en));
    RbEncounter *enc = calloc(1, sizeof(*enc));
    if (!en || !enc) {
        free(en); free(enc);
        snprintf(status, sizeof(status), "Out of memory opening enemies.");
        return;
    }
    if (!rb_game_enemies_load(&game, edit_module_mission(&working), en, err, sizeof(err))) {
        snprintf(status, sizeof(status), "%s", err);
        free(en); free(enc);
        return;
    }
    if (!working.enemy_dirty || working.enemy_count != en->rows) {
        working.enemy_count = (uint8_t)en->rows;
        for (unsigned r = 0; r < en->rows; ++r)
            for (int l = 0; l < RB_LOCALES; ++l)
                snprintf(working.enemy[r][l], 64, "%s", en->display[r][l]);
    }
    bool have_enc = reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err));
    EnemyListEntry entries[40];
    unsigned entry_count = build_enemy_entries(en, &working, entries, 40, err, sizeof(err));
    bool need_rebuild = false;
    unsigned sel = 0, scroll = 0;
    for (;;) {
        if (need_rebuild) {
            if (have_enc && !reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err)))
                have_enc = false;
            entry_count = build_enemy_entries(en, &working, entries, 40, err, sizeof(err));
            need_rebuild = false;
            if (sel >= entry_count) sel = entry_count ? entry_count - 1 : 0;
        }
        unsigned hidden_deleted = count_deleted_classes(&working);
        ui_begin();
        ui_text_box(28, 10, 900, 30, 22, GOLD, "Mission enemy classes — assigned IDs C1..Cn");
        char subh[220];
        snprintf(subh, sizeof(subh),
                 "Effective class IDs are compact and assigned in order. Deleted classes are hidden (%u).",
                 hidden_deleted);
        ui_text_box(28, 40, 900, 20, 14, MUTED, subh);
        unsigned page = 8;
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + page) scroll = sel - page + 1;
        for (unsigned r = 0; r < page && scroll + r < entry_count; ++r) {
            unsigned idx = scroll + r;
            EnemyListEntry *e = &entries[idx];
            int y = 66 + (int)r * 34;
            ui_fill(24, y, 912, 31, idx == sel ? SELECTED : PANEL);
            char tag[120] = "";
            if (e->kind == 1 && e->old_class)
                snprintf(tag, sizeof(tag), "C%u REPLACED (was C%u)  donor D%u:C%u",
                         e->dest_id, e->old_class, e->donor_mission, e->donor_class);
            else if (e->kind == 1)
                snprintf(tag, sizeof(tag), "C%u ADDED  donor D%u:C%u",
                         e->dest_id, e->donor_mission, e->donor_class);
            else
                snprintf(tag, sizeof(tag), "C%u ORIGINAL", e->dest_id);
            char line[360];
            snprintf(line, sizeof(line), "%-22s %-18s %-22s %s",
                     e->model, e->internal, e->display, tag);
            ui_text_box(34, y + 6, 894, 23, 15, TEXT, line);
        }
        if (entry_count) {
            EnemyListEntry *e = &entries[sel];
            int y = 66 + (int)page * 34 + 4;
            char line[280];
            snprintf(line, sizeof(line), "Selected: %s | %s | %s",
                     e->model, e->internal, e->display);
            ui_text_box(30, y, 900, 22, 16, ACCENT, line);
            if (e->kind == 1) {
                if (e->old_class)
                    snprintf(line, sizeof(line),
                             "Class C%u replaces original C%u with %s (donor D%u C%u; routes/stbl adapted).",
                             e->dest_id, e->old_class, e->display, e->donor_mission, e->donor_class);
                else
                    snprintf(line, sizeof(line),
                             "Class C%u is a new addition: %s (donor D%u C%u; routes/stbl adapted).",
                             e->dest_id, e->display, e->donor_mission, e->donor_class);
                ui_text_box(30, y + 22, 900, 20, 14, GOLD, line);
            } else {
                unsigned hp = 0; uint8_t lim = 0;
                if (e->en_row >= 0) {
                    RbTr2 *ot = &en->tr2[0];
                    int oh = rb_tr2_column(ot, "en_base_hp");
                    int ol = rb_tr2_column(ot, "en_base_entry_limit");
                    if (oh >= 0) cell_u32(ot, oh, (uint32_t)e->en_row, 0, &hp);
                    if (ol >= 0) cell_u8(ot, ol, (uint32_t)e->en_row, 0, &lim);
                }
                snprintf(line, sizeof(line), "HP %u  entry limit %u  |  Cross edits stats and 3-language display name", hp, lim);
                ui_text_box(30, y + 22, 900, 20, 14, MUTED, line);
            }
        }
        ui_text_box(24, 478, 912, 18, 13, GOLD,
                    "Up/Down   Left/Right page   Cross stats/tables   Square replace   Triangle delete   Select add");
        char f2[160];
        snprintf(f2, sizeof(f2),
                 "Start all class tables   R restore hidden deleted classes (%u)   Circle back",
                 hidden_deleted);
        ui_text_box(24, 496, 912, 18, 13, GOLD, f2);
        ui_text_box(24, 516, 912, 20, 13, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; }
        if (p & SCE_CTRL_DOWN) { if (sel + 1 < entry_count) ++sel; }
        if (p & SCE_CTRL_LEFT) {
            if (sel >= page) sel -= page; else sel = 0;
        }
        if (p & SCE_CTRL_RIGHT) {
            sel += page;
            if (sel >= entry_count) sel = entry_count ? entry_count - 1 : 0;
        }
        if ((p & SCE_CTRL_CROSS) && entry_count) {
            EnemyListEntry *e = &entries[sel];
            if (e->kind == 0 && e->old_class) {
                EnemyScope sc = {false, 0, 0};
                open_enemy_class_editor(&sc, e->old_class, e->internal);
            } else if (e->kind == 1) {
                EnemyScope sc = {true, e->donor_mission, e->donor_class};
                char lbl[96];
                snprintf(lbl, sizeof(lbl), "%s (donor D%u C%u)", e->internal, e->donor_mission, e->donor_class);
                open_enemy_class_editor(&sc, e->donor_class, lbl);
            } else snprintf(status, sizeof(status), "Select a class to edit its stats/tables.");
        }
        if (p & SCE_CTRL_START) open_enemy_module_tables();
        if (p & SCE_CTRL_RTRIGGER) {
            unsigned ndel = count_deleted_classes(&working);
            if (!ndel) snprintf(status, sizeof(status), "No deleted enemy classes are hidden.");
            else if (confirm_yesno("Restore all deleted enemy classes and their original spawn rows?")) {
                restore_deleted_classes(&working);
                working.enemy_dirty = 1; working_dirty = true; need_rebuild = true;
                snprintf(status, sizeof(status), "Restored %u deleted class(es).", ndel);
            }
        }
        if ((p & SCE_CTRL_SQUARE) && entry_count) {
            EnemyListEntry *e = &entries[sel];
            if (e->kind == 1 && !e->old_class) {
                snprintf(status, sizeof(status), "Added classes cannot be replaced. Triangle removes or Select adds another.");
            } else if (e->old_class) {
                bool has_op = class_op_find(&working, e->old_class) != NULL;
                int pick = open_enemy_db_pick("Enemy database — replace target class", has_op);
                if (pick == -2) {
                    class_op_clear(&working, e->old_class);
                    working.enemy_dirty = 1; working_dirty = true; need_rebuild = true;
                    snprintf(status, sizeof(status), "Class C%u restored to its original enemy.", e->dest_id);
                } else if (pick >= 0) {
                    const RbEnemyRecord *rec = enemy_db_at((unsigned)pick);
                    if (rec && class_op_set(&working, 1, e->old_class, rec->donor, rec->class_id)) {
                        working.enemy_dirty = 1; working_dirty = true; need_rebuild = true;
                        snprintf(status, sizeof(status), "Class C%u replaced with %s (%s).",
                                 e->dest_id, rec->display, rec->model);
                    } else snprintf(status, sizeof(status), "Could not store class replacement.");
                }
            }
        }
        if ((p & SCE_CTRL_TRIANGLE) && entry_count) {
            EnemyListEntry *e = &entries[sel];
            if (e->kind == 1 && !e->old_class) {
                if (confirm_yesno("Remove this added enemy class?")) {
                    class_op_remove_add(&working, e->add_ordinal);
                    working.enemy_dirty = 1; working_dirty = true; need_rebuild = true;
                    snprintf(status, sizeof(status), "Added class C%u removed; later IDs shift down.", e->dest_id);
                }
            } else if (e->old_class) {
                if (entry_count <= 1) snprintf(status, sizeof(status), "Cannot delete the last remaining enemy class.");
                else {
                    unsigned nspawn = have_enc ? spawn_rows_for_class(enc, e->dest_id) : 0;
                    char msg[230];
                    snprintf(msg, sizeof(msg),
                             "Delete class C%u (%s)? Its %u spawn row(s) will be removed and later IDs will shift down.",
                             e->dest_id, e->internal, nspawn);
                    if (confirm_yesno(msg)) {
                        if (class_op_set(&working, 2, e->old_class, 0, 0)) {
                            working.enemy_dirty = 1; working_dirty = true; need_rebuild = true;
                            snprintf(status, sizeof(status), "Class C%u deleted; later classes/quest rows remap.", e->dest_id);
                        }
                    }
                }
            }
        }
        if ((p & SCE_CTRL_SELECT) && entry_count) {
            int pick = open_enemy_db_pick("Enemy database — add enemy class", false);
            if (pick >= 0) {
                const RbEnemyRecord *rec = enemy_db_at((unsigned)pick);
                if (rec && class_op_set(&working, 3, 0, rec->donor, rec->class_id)) {
                    unsigned new_id = entry_count + 1;
                    working.enemy_dirty = 1; working_dirty = true; need_rebuild = true;
                    snprintf(status, sizeof(status), "Added %s (%s) as class C%u.",
                             rec->display, rec->model, new_id);
                } else snprintf(status, sizeof(status), "Class operation limit reached or add failed.");
            }
        }
        if (p & SCE_CTRL_CIRCLE) break;
    }
    if (have_enc) rb_game_encounter_free(enc);
    rb_game_enemies_free(en);
    free(en);
    free(enc);
}

static void open_enemy_class_detail(RbEnemies *en, unsigned row)
{
    char err[180] = "";
    RbEncounter *enc = calloc(1, sizeof(*enc));
    if (!enc) { snprintf(status, sizeof(status), "Out of memory opening enemy."); return; }
    if (!reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err))) {
        snprintf(status, sizeof(status), "%s", err); free(enc); return;
    }
    int cur = 0;
    for (;;) {
        if (!enc->tab[RB_TAB_EN_BASE].present) { rb_game_encounter_free(enc); free(enc); return; }
        RbTr2 *t = &enc->tab[RB_TAB_EN_BASE].tr2;
        int row_index = rb_tr2_row_index(t, en->ids[row]);
        if (row_index < 0) { rb_game_encounter_free(enc); free(enc); return; }
        uint32_t r = (uint32_t)row_index;
        int c_hp = rb_tr2_column(t, "en_base_hp");
        int c_lim = rb_tr2_column(t, "en_base_entry_limit");
        int c_fam = rb_tr2_column(t, "en_base_family_id");
        int c_gen = rb_tr2_column(t, "en_base_genus_id");
        uint32_t hp[4] = {0}; uint8_t limit = 0, family = 0, genus = 0;
        if (c_hp >= 0) for (int k = 0; k < 4; ++k) cell_u32(t, c_hp, r, (unsigned)k * 4, &hp[k]);
        if (c_lim >= 0) cell_u8(t, c_lim, r, 0, &limit);
        if (c_fam >= 0) cell_u8(t, c_fam, r, 0, &family);
        if (c_gen >= 0) cell_u8(t, c_gen, r, 0, &genus);
        enum { D_NAME, D_HP1, D_HP2, D_HP3, D_HP4, D_LIMIT, D_FAMILY, D_GENUS, D_COUNT };
        ui_begin();
        char title[180];
        snprintf(title, sizeof(title), "Enemy %u  id %u  %s", row, en->ids[row], en->internal[row]);
        ui_text_box(28, 14, 900, 30, 23, GOLD, title);
        const char *labels[D_COUNT] = {"Display name (3 languages)", "HP 1 player", "HP 2 players",
                                       "HP 3 players", "HP 4 players", "Entry limit", "Family ID", "Genus ID"};
        char values[D_COUNT][96];
        snprintf(values[D_NAME], sizeof(values[D_NAME]), "%s", row < working.enemy_count ? working.enemy[row][0] : en->display[row][0]);
        for (int k = 0; k < 4; ++k) snprintf(values[D_HP1 + k], sizeof(values[D_HP1 + k]), "%u", hp[k]);
        snprintf(values[D_LIMIT], sizeof(values[D_LIMIT]), "%u", limit);
        snprintf(values[D_FAMILY], sizeof(values[D_FAMILY]), "%u", family);
        snprintf(values[D_GENUS], sizeof(values[D_GENUS]), "%u", genus);
        for (int i = 0; i < D_COUNT; ++i) {
            int y = 64 + i * 44;
            ui_fill(24, y, 900, 38, i == cur ? SELECTED : PANEL);
            ui_text_box(36, y + 8, 390, 24, 18, TEXT, labels[i]);
            ui_text_box(440, y + 8, 460, 24, 17, ACCENT, values[i]);
        }
        char footer[220];
        snprintf(footer, sizeof(footer), "Model: %s  behavior: %s", en->internal[row],
                 enc->tab[RB_TAB_EN_BASE].present ? en->internal[row] : "?");
        ui_text_box(28, 430, 900, 22, 15, MUTED, footer);
        ui_text_box(28, 464, 900, 24, 16, GOLD, "Up/Down field   Cross edit   Circle back");
        ui_text_box(28, 492, 900, 22, 15, TEXT, status);
        ui_text_box(28, 518, 900, 20, 14, MUTED, "Edits are stored as TR2 overrides and compiled into all 3 localized en_base copies.");
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) cur = (cur + D_COUNT - 1) % D_COUNT;
        if (p & SCE_CTRL_DOWN) cur = (cur + 1) % D_COUNT;
        if (p & SCE_CTRL_CIRCLE) break;
        if (p & SCE_CTRL_CROSS) {
            bool need_reload = false;
            if (cur == D_NAME) {
                if (working.enemy_count < en->rows) working.enemy_count = (uint8_t)en->rows;
                char *vals[RB_LOCALES]; size_t caps[RB_LOCALES];
                for (int l = 0; l < RB_LOCALES; ++l) { vals[l] = working.enemy[row][l]; caps[l] = 64; }
                char ttl[128]; snprintf(ttl, sizeof(ttl), "Enemy %u display name", row);
                if (edit_three_bars(ttl, vals, caps, false)) {
                    working.enemy_dirty = 1; working.enemy_count = (uint8_t)en->rows; working_dirty = true;
                }
            } else if (cur >= D_HP1 && cur <= D_HP4) {
                int k = cur - D_HP1;
                uint32_t v = hp[k];
                if (number_prompt("Enemy HP", v, &v) && v != hp[k]) {
                    uint8_t bytes[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
                    if (c_hp >= 0 && rb_override_set(&working, RB_TAB_EN_BASE, en->ids[row], c_hp, (unsigned)k * 4, bytes, 4)) {
                        working.enemy_dirty = 1; working.enemy_count = (uint8_t)en->rows; working_dirty = true; need_reload = true;
                    }
                }
            } else {
                int col = cur == D_LIMIT ? c_lim : cur == D_FAMILY ? c_fam : c_gen;
                uint32_t v = cur == D_LIMIT ? limit : cur == D_FAMILY ? family : genus;
                if (col >= 0 && number_prompt(labels[cur], v, &v) && v <= 255) {
                    uint8_t b = (uint8_t)v;
                    if (rb_override_set(&working, RB_TAB_EN_BASE, en->ids[row], col, 0, &b, 1)) {
                        working.enemy_dirty = 1; working.enemy_count = (uint8_t)en->rows; working_dirty = true; need_reload = true;
                    }
                }
            }
            if (need_reload) {
                if (!refresh_encounter_table(enc, RB_TAB_EN_BASE, &working, err, sizeof(err)))
                    snprintf(status, sizeof(status), "%s", err);
            }
        }
    }
    rb_game_encounter_free(enc);
    free(enc);
}

static void describe_quest_cell(const RbTr2 *t, int col, uint32_t row, char *out, size_t cap)
{
    uint32_t len = 0;
    const uint8_t *c = rb_tr2_cell(t, col, row, &len);
    if (!c) { snprintf(out, cap, "-"); return; }
    uint32_t width = t->col[col].width;
    if (!width) {
        size_t n = strnlen((const char *)c, len < 48 ? len : 48);
        snprintf(out, cap, "%.*s", (int)n, (const char *)c);
        return;
    }
    unsigned count = len / width;
    size_t at = 0;
    for (unsigned i = 0; i < count && i < 4 && at + 16 < cap; ++i) {
        const uint8_t *p = c + i * width;
        unsigned long long v = 0;
        if (!strcmp(t->col[col].type, "INT8")) v = (unsigned long long)(int8_t)p[0];
        else if (!strcmp(t->col[col].type, "UINT8")) v = p[0];
        else if (!strcmp(t->col[col].type, "INT16")) v = (unsigned long long)(int16_t)(p[0] | p[1] << 8);
        else if (!strcmp(t->col[col].type, "UINT16")) v = p[0] | p[1] << 8;
        else if (!strcmp(t->col[col].type, "INT32") || !strcmp(t->col[col].type, "FLOAT32")) v = p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24;
        else v = p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24;
        at += (size_t)snprintf(out + at, cap - at, "%s%llu", i ? "," : "", v);
    }
    if (count > 4 && at + 5 < cap) snprintf(out + at, cap - at, ",...");
}

static const char *const quest_col_keys[20] = {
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

static const char *quest_col_key(int col)
{
    return col >= 0 && col < 20 ? quest_col_keys[col] : "quest_flow";
}

static const char *quest_col_label(int col)
{
    static const char *labels[20] = {
        "Start timer", "Start mode", "Prereq rows", "Prereq states",
        "Climax timer", "Climax mode", "Climax HP %",
        "End timer", "End mode", "Quota count",
        "Quota family", "Entry delay", "Enemy class",
        "Spawn count", "Entry volume", "Mission goal",
        "Reserve entry", "No entry notice", "Release reserve", "Entry state"};
    return col >= 0 && col < 20 ? labels[col] : "column";
}

static const char *quest_col_help(int col)
{
    switch (col) {
    case 0: return "Wait this long after row activation before spawning. Active only when Start mode is Timer or Timer + prerequisites. Stored in 30 ticks/second; display shows ticks and seconds (30 ticks = 1s).";
    case 1: return "How this row starts. Immediate/default rows start right away. Timer waits for Start timer. Prerequisites wait for the listed quest rows/states. Timer + prerequisites requires both.";
    case 2: case 3: return "Prerequisite pairs: another quest row and the state it must reach. A row can wait for up to six prerequisite rows. State 4 Complete means that row finished (for example its spawned enemies were defeated).";
    case 4: return "Time from row activation until this row reaches Climax (state 3). Active only when Climax mode is Timer or Timer + Remaining HP.";
    case 5: return "How this row reaches Climax (state 3). Default/immediate reaches it right away; Timer waits Climax timer; Remaining HP waits until the spawned enemy's HP reaches the threshold; Timer + Remaining HP requires both.";
    case 6: return "Remaining enemy HP percentage (0..100) that triggers Climax. Example: 5 means Climax when the spawned enemy is at 5% HP or below. Active only with Remaining HP climax modes.";
    case 7: return "Time from activation until this row ends (state 4 Complete). Active only when End mode is Timer.";
    case 8: return "How this row completes. 1 Immediate ends at once; 2 Timer ends after End timer; 4 Defeat spawned enemies ends when this row's enemies die; 8 Family quota ends after the family defeat count is met.";
    case 9: case 10: return "Family quota settings. Count is how many enemies of the selected enemy family must be defeated. Active only when End mode is 8 Family quota.";
    case 11: return "Delay between row activation and enemy entry. Choice 1=0s, 2=30s, 3=60s, 4=120s, 5=180s, 6=300s. This does not gate prerequisites; it delays the spawn after the row starts.";
    case 12: return "Effective enemy class slot C1..Cn from the mission enemy roster. The spawn uses that class's model and stats. Linked companion classes 113/118 cannot be spawned alone.";
    case 13: return "Enemies spawned by this row. Limited by the selected class entry limit (maximum 16). A value of 0 or class 0 means no enemy for this row.";
    case 14: return "Field entry volume name from this mission field's geometry_volume.gmvl. It decides where the enemy appears in the field.";
    case 15: return "1 marks this row as a mission goal. All mission goal rows must complete for mission clear; 0 makes it a support wave that does not block completion by itself.";
    case 16: return "1 uses one slot from the mission reserved entry pool. Requires this mission/field to provide a reserve pool plus a nonzero class and count.";
    case 17: return "1 suppresses the enemy arrival notice; 0 shows it normally. Requires a nonzero class and count.";
    case 18: return "Releases 0..16 reserved entry slots when this row completes. Requires a mission reserve pool.";
    case 19: return "Spawn manager entry state: 0 Normal, 1 State 1, 2 State 2. Leave 0 unless the mission's stock rows require another state. Requires class/count.";
    default: return "Quest flow controls spawn gates, Climax and row completion.";
    }
}

static const char *quest_col_allowed(int col)
{
    switch (col) {
    case 0: return "Ticks 0..mission time x30 (30 ticks = 1 second).";
    case 1: return "0 default/immediate, 1 immediate, 2 timer, 4 prerequisites, 6 timer + prerequisites.";
    case 2: return "Quest row Q1..Qn (not this row); up to 6 pairs.";
    case 3: return "0 Waiting, 1 Active, 2 Entered/spawned, 3 Climax, 4 Complete (finished/defeated).";
    case 4: return "Ticks 0..mission time x30.";
    case 5: return "0 default, 1 immediate, 2 timer, 4 Remaining HP, 6 Timer + HP.";
    case 6: return "0..100% remaining HP; Climax triggers at HP <= value.";
    case 7: return "Ticks 0..mission time x30.";
    case 8: return "1 immediate, 2 timer, 4 Defeat spawned enemies, 8 Family quota.";
    case 9: return "0..127 defeated enemies.";
    case 10: return "One enemy family ID from the mission roster.";
    case 11: return "1=0s, 2=30s, 3=60s, 4=120s, 5=180s, 6=300s.";
    case 12: return "Effective class C1..Cn from the mission roster.";
    case 13: return "0..class entry limit (capped at 16).";
    case 14: return "A valid volume name from this field's geometry_volume.gmvl.";
    case 15: return "0 = support spawn, 1 = mission goal.";
    case 16: return "0 = normal entry, 1 = reserve entry.";
    case 17: return "0 = show arrival notice, 1 = suppress it.";
    case 18: return "0..16 reserved slots released on completion.";
    case 19: return "0 Normal, 1 State 1, 2 State 2.";
    default: return "";
    }
}

static const char *quest_col_deps(int col)
{
    switch (col) {
    case 0: return "Active only for Start mode 2 Timer or 6 Timer + prerequisites.";
    case 1: return "Modes 4/6 enable prerequisite cols 2/3. Modes 2/6 enable col 0.";
    case 2: case 3: return "Active only for Start mode 4/6. Cross edits pairs, Triangle removes; needs at least one pair.";
    case 4: return "Active only for Climax mode 2 or 6.";
    case 5: return "Climax sets state 3. State 4 Complete means the row ended/was defeated.";
    case 6: return "Active only for Climax mode 4 or 6.";
    case 7: return "Active only for End mode 2 Timer.";
    case 8: return "End 4 completes the row when enemies die -> state4. End 8 uses cols 9/10.";
    case 9: case 10: return "Active only for End mode 8 Family quota.";
    case 11: return "Applied after row start; it does not trigger prerequisites.";
    case 12: case 13: return "Roster class/limit apply. Class deletion shifts IDs and removes rows.";
    case 14: return "Must exist in this field's geometry_volume.gmvl.";
    case 15: return "Goal rows block mission clear until completed; support rows do not.";
    case 16: return "Needs a mission reserve pool and nonzero class/count.";
    case 17: case 19: return "Needs nonzero class and count.";
    case 18: return "Needs a mission reserve pool.";
    default: return "";
    }
}

static void format_ticks_seconds(uint32_t ticks, char *out, size_t cap)
{
    /* quest_flow elapse timers run at 30 ticks per second. Show hundredths
     * using integer math so the display is stable on both Vita and host. */
    uint32_t hundredths = (ticks % 30u) * 100u / 30u;
    snprintf(out, cap, "%u ticks (%.2u.%02u s)", ticks, ticks / 30u, hundredths);
}

static bool choose_value_picker(const char *title, const char *const *labels,
                                const uint32_t *values, unsigned count,
                                uint32_t current, uint32_t *out)
{
    if (!count) return false;
    unsigned sel = 0;
    for (unsigned i = 0; i < count; ++i) if (values[i] == current) sel = i;
    for (;;) {
        ui_begin();
        ui_text_box(40, 18, 880, 30, 22, GOLD, title);
        unsigned page = 10;
        unsigned start = sel > page - 1 ? sel - (page - 1) : 0;
        for (unsigned i = 0; i < page && start + i < count; ++i) {
            unsigned pos = start + i;
            int y = 68 + (int)i * 32;
            ui_fill(40, y, 880, 28, pos == sel ? SELECTED : PANEL);
            ui_text_box(54, y + 5, 850, 22, 18, TEXT, labels[pos]);
        }
        char foot[160];
        snprintf(foot, sizeof(foot), "Selected value: %u     Up/Down choose   Cross apply   Circle cancel",
                 values[sel]);
        ui_text_box(40, 500, 880, 22, 15, GOLD, foot);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; else sel = count - 1; }
        if (p & SCE_CTRL_DOWN) sel = (sel + 1) % count;
        if (p & SCE_CTRL_CROSS) { *out = values[sel]; return true; }
        if (p & SCE_CTRL_CIRCLE) return false;
    }
}

static bool choose_spawn_class(const RbClassOption *opts, unsigned opt_count,
                               uint32_t current, uint32_t *out)
{
    unsigned order[RB_MAX_ENEMIES + 6], n = 0;
    for (unsigned i = 0; i < opt_count; ++i)
        if (opts[i].family != 113 && opts[i].family != 118) order[n++] = i;
    if (!n) return false;
    /* Show the effective roster in MS_ model order while returning the
     * actual 1-based class ID stored in quest_flow.tr2. */
    for (unsigned i = 1; i < n; ++i) {
        unsigned v = order[i], j = i;
        while (j) {
            const RbClassOption *a = &opts[order[j - 1]], *b = &opts[v];
            int c = strcasecmp(a->model, b->model);
            if (!c) c = strcasecmp(a->display, b->display);
            if (c <= 0) break;
            order[j] = order[j - 1];
            --j;
        }
        order[j] = v;
    }
    unsigned sel = 0;
    for (unsigned i = 0; i < n; ++i)
        if (current >= 1 && order[i] == current - 1) sel = i;
    for (;;) {
        ui_begin();
        ui_text_box(40, 14, 880, 30, 22, GOLD, "Spawn enemy class — MS_ model order roster");
        unsigned page = 10;
        unsigned start = sel > page - 1 ? sel - (page - 1) : 0;
        for (unsigned r = 0; r < page && start + r < n; ++r) {
            unsigned pos = start + r, idx = order[pos];
            int y = 60 + (int)r * 36;
            ui_fill(40, y, 880, 32, pos == sel ? SELECTED : PANEL);
            char line[280];
            snprintf(line, sizeof(line), "Class %u  %-22s  %-18s  %-22s  limit %u%s",
                     idx + 1, opts[idx].model, opts[idx].internal, opts[idx].display,
                     (unsigned)(opts[idx].limit ? opts[idx].limit : 16),
                     opts[idx].kind == 1 ? "  [donor]" : "");
            ui_text_box(54, y + 6, 852, 24, 17, TEXT, line);
        }
        char sfoot[160];
        snprintf(sfoot, sizeof(sfoot), "Effective class C%u     Up/Down choose   L/R page   Cross apply   Circle cancel",
                 order[sel] + 1);
        ui_text_box(40, 452, 880, 22, 15, GOLD, sfoot);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; else sel = n - 1; }
        if (p & SCE_CTRL_DOWN) { sel = (sel + 1) % n; }
        if (p & (SCE_CTRL_LTRIGGER | SCE_CTRL_LEFT)) { if (sel >= page) sel -= page; }
        if (p & (SCE_CTRL_RTRIGGER | SCE_CTRL_RIGHT)) { sel += page; if (sel >= n) sel = n - 1; }
        if (p & SCE_CTRL_CROSS) { *out = order[sel] + 1; return true; }
        if (p & SCE_CTRL_CIRCLE) return false;
    }
}

static bool quest_col_disabled(const RbTr2 *t, uint32_t row, int col, unsigned reserve_points)
{
    int c_start = rb_tr2_column(t, "quest_flow_start_condition");
    int c_climax = rb_tr2_column(t, "quest_flow_climax_condition");
    int c_end = rb_tr2_column(t, "quest_flow_end_condition");
    int c_cls = rb_tr2_column(t, "quest_flow_enemy_entry_class_id");
    int c_num = rb_tr2_column(t, "quest_flow_enemy_entry_number");
    uint16_t start = 0, climax = 0, end = 0;
    uint8_t cls = 0, num = 0;
    if (c_start >= 0) cell_u16(t, c_start, row, 0, &start);
    if (c_climax >= 0) cell_u16(t, c_climax, row, 0, &climax);
    if (c_end >= 0) cell_u16(t, c_end, row, 0, &end);
    if (c_cls >= 0) cell_u8(t, c_cls, row, 0, &cls);
    if (c_num >= 0) cell_u8(t, c_num, row, 0, &num);
    switch (col) {
    case 0: return !((start & 2) && !(start & 1));
    case 2: case 3: return !((start & 4) && !(start & 1));
    case 4: return !((climax & 2) && !(climax & 1));
    case 6: return !((climax & 4) && !(climax & 1));
    case 7: return end != 2;
    case 9: case 10: return end != 8;
    case 16: return !reserve_points || !cls || !num;
    case 18: return !reserve_points;
    case 17: case 19: return !cls || !num;
    default: return false;
    }
}

static void quest_def_normalize(RbQuestRowDef *q, unsigned reserve_points)
{
    bool start_timer = (q->start_cond == 2 || q->start_cond == 6);
    bool start_prereq = (q->start_cond == 4 || q->start_cond == 6);
    if (!start_timer) q->start_time = 0;
    if (!start_prereq) { q->prereq_count = 0; memset(q->prereq_ids, 0, 6); memset(q->prereq_states, 0, 6); }
    if (!(q->climax_cond == 2 || q->climax_cond == 6)) q->climax_time = 0;
    if (!(q->climax_cond == 4 || q->climax_cond == 6)) q->climax_vitality = 0;
    if (q->end_cond != 2) q->end_time = 0;
    if (q->end_cond != 8) { q->defeat_number = 0; q->defeat_family = 0; }
    if (!reserve_points) { q->reserve = 0; q->release = 0; }
    if (!reserve_points || !q->class_id || !q->number) q->reserve = 0;
    if (!q->class_id || !q->number) { q->no_notice = 0; q->state = 0; }
}

static void quest_def_set_num(RbQuestRowDef *q, int col, uint32_t v)
{
    switch (col) {
    case 0: q->start_time = v; break; case 1: q->start_cond = (uint16_t)v; break;
    case 4: q->climax_time = v; break; case 5: q->climax_cond = (uint16_t)v; break;
    case 6: q->climax_vitality = (uint8_t)v; break; case 7: q->end_time = v; break;
    case 8: q->end_cond = (uint16_t)v; break; case 9: q->defeat_number = (uint8_t)v; break;
    case 10: q->defeat_family = (uint8_t)v; break; case 11: q->delay = (uint8_t)v; break;
    case 12: q->class_id = (uint8_t)v; break; case 13: q->number = (uint8_t)v; break;
    case 15: q->goal = (uint8_t)v; break; case 16: q->reserve = (uint8_t)v; break;
    case 17: q->no_notice = (uint8_t)v; break; case 18: q->release = (uint8_t)v; break;
    case 19: q->state = (uint8_t)v; break; default: break;
    }
}

static unsigned quest_read_prereqs(const RbTr2 *t, uint32_t row,
                                   uint8_t ids[6], uint8_t states[6])
{
    memset(ids, 0, 6); memset(states, 0, 6);
    int ci = rb_tr2_column(t, "quest_flow_start_reaching_quest_ids");
    int cs = rb_tr2_column(t, "quest_flow_start_reaching_quest_states");
    if (ci < 0 || cs < 0) return 0;
    uint32_t li = 0, ls = 0;
    const uint8_t *p = rb_tr2_cell(t, ci, row, &li);
    const uint8_t *s = rb_tr2_cell(t, cs, row, &ls);
    if (!p || !s) return 0;
    uint32_t n = li < ls ? li : ls;
    if (n > 6) n = 6;
    unsigned out = 0;
    for (uint32_t i = 0; i < n && out < 6; ++i) {
        if (!p[i]) continue;
        ids[out] = p[i]; states[out] = s[i]; ++out;
    }
    return out;
}

static bool quest_save_prereqs(RbEdit *ed, bool is_added, uint32_t row_id,
                               RbQuestRowDef *qdef, const uint8_t ids[6],
                               const uint8_t states[6], unsigned n)
{
    if (n > 6) return false;
    if (is_added) {
        memset(qdef->prereq_ids, 0, 6); memset(qdef->prereq_states, 0, 6);
        qdef->prereq_count = (uint8_t)n;
        if (n) { memcpy(qdef->prereq_ids, ids, n); memcpy(qdef->prereq_states, states, n); }
        return rb_quest_add_save(ed, row_id, qdef);
    }
    if (!n) {
        uint8_t zero = 0;
        return rb_override_set(ed, RB_TAB_QUEST_FLOW, row_id, 2, 0, &zero, 1) &&
               rb_override_set(ed, RB_TAB_QUEST_FLOW, row_id, 3, 0, &zero, 1);
    }
    return rb_override_set(ed, RB_TAB_QUEST_FLOW, row_id, 2, 0, ids, n) &&
           rb_override_set(ed, RB_TAB_QUEST_FLOW, row_id, 3, 0, states, n);
}

static bool choose_prereq_target(const RbTr2 *t, uint32_t row_id, uint32_t current,
                                 uint8_t *out)
{
    uint32_t ids[256]; unsigned n = 0;
    for (uint32_t r = 0; r < t->count && n < 256; ++r) {
        uint32_t rid = rd32_local(t, r);
        if (rid && rid <= 255 && rid != row_id) ids[n++] = rid;
    }
    if (!n) {
        snprintf(status, sizeof(status), "No other quest row is available as a prerequisite.");
        return false;
    }
    unsigned sel = 0;
    for (unsigned i = 0; i < n; ++i) if (ids[i] == current) sel = i;
    for (;;) {
        ui_begin();
        ui_text_box(40, 16, 880, 30, 22, GOLD, "Prerequisite quest row");
        ui_text_box(40, 48, 880, 20, 14, MUTED,
                    "Choose an existing quest row other than this row.");
        unsigned page = 10;
        unsigned start = sel > page - 1 ? sel - (page - 1) : 0;
        for (unsigned r = 0; r < page && start + r < n; ++r) {
            unsigned pos = start + r;
            int y = 76 + (int)r * 37;
            ui_fill(40, y, 880, 32, pos == sel ? SELECTED : PANEL);
            char line[96];
            snprintf(line, sizeof(line), "Quest row Q%u", ids[pos]);
            ui_text_box(54, y + 6, 850, 24, 17, TEXT, line);
        }
        ui_text_box(40, 472, 880, 22, 15, GOLD,
                    "Up/Down choose   L/R page   Cross apply   Circle cancel");
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; else sel = n - 1; }
        if (p & SCE_CTRL_DOWN) sel = (sel + 1) % n;
        if (p & (SCE_CTRL_LTRIGGER | SCE_CTRL_LEFT)) { if (sel >= page) sel -= page; }
        if (p & (SCE_CTRL_RTRIGGER | SCE_CTRL_RIGHT)) { sel += page; if (sel >= n) sel = n - 1; }
        if (p & SCE_CTRL_CROSS) { *out = (uint8_t)ids[sel]; return true; }
        if (p & SCE_CTRL_CIRCLE) return false;
    }
}

static bool quest_edit_prereqs(const RbTr2 *t, uint32_t row_id,
                               uint8_t ids[6], uint8_t states[6], unsigned *count,
                               bool required)
{
    static const char *state_labels[5] = {"0 - Waiting", "1 - Active", "2 - Entered",
                                          "3 - Climax", "4 - Complete"};
    static const char *state_names[5] = {"Waiting", "Active", "Entered", "Climax", "Complete"};
    static const uint32_t state_values[5] = {0, 1, 2, 3, 4};
    unsigned sel = 0;
    bool changed = false;
    for (;;) {
        ui_begin();
        ui_text_box(40, 16, 880, 30, 22, GOLD, "Prerequisite quest rows");
        ui_text_box(40, 48, 880, 20, 14, MUTED,
                    required ? "This start mode requires at least one prerequisite."
                             : "Choose a row and required state; Triangle removes the selected entry.");
        unsigned rows = *count + 1;
        for (unsigned i = 0; i < rows && i < 7; ++i) {
            int y = 78 + (int)i * 42;
            ui_fill(40, y, 880, 38, i == sel ? SELECTED : PANEL);
            char line[160];
            if (i < *count) {
                unsigned st = states[i] <= 4 ? states[i] : 0;
                snprintf(line, sizeof(line), "Q%u  must be %s (%u)", ids[i], state_names[st], states[i]);
            } else {
                snprintf(line, sizeof(line), "+ Add prerequisite (%u/6 used)", *count);
            }
            ui_text_box(54, y + 7, 850, 24, 17, TEXT, line);
        }
        ui_fill(40, 372, 880, 104, PANEL);
        ui_text_box(52, 376, 856, 18, 14, GOLD, "STATE GUIDE");
        ui_text_box(52, 394, 856, 80, 15, TEXT,
                    "0 Waiting: not started. 1 Active: running. 2 Entered: enemies spawned. 3 Climax: climax gate reached. 4 Complete: row finished (with End mode 4, its spawned enemies were defeated).\n"
                    "For 'Q1 dies then Q2 spawns': set Q2 Start mode = 4 Prerequisites, add prerequisite Q1 with state 4 Complete, then set Q2 Entry delay.");
        ui_text_box(40, 480, 880, 18, 14, GOLD,
                    "Up/Down select   Cross add/edit   Triangle remove   Circle back");
        ui_text_box(40, 502, 880, 18, 14, MUTED, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_CIRCLE) return changed;
        if (p & SCE_CTRL_UP) sel = (sel + rows - 1) % rows;
        if (p & SCE_CTRL_DOWN) sel = (sel + 1) % rows;
        if (p & SCE_CTRL_TRIANGLE) {
            if (sel < *count) {
                if (required && *count <= 1) {
                    snprintf(status, sizeof(status),
                             "Start mode requires a prerequisite; change start condition first.");
                    continue;
                }
                for (unsigned k = sel; k + 1 < *count; ++k) {
                    ids[k] = ids[k + 1]; states[k] = states[k + 1];
                }
                --*count;
                ids[*count] = 0; states[*count] = 0;
                if (sel && sel >= *count) --sel;
                changed = true;
            } else {
                snprintf(status, sizeof(status), "Select an existing prerequisite to remove.");
            }
            continue;
        }
        if (p & SCE_CTRL_CROSS) {
            if (sel == *count) {
                if (*count >= 6) {
                    snprintf(status, sizeof(status), "Six prerequisite slots are already used.");
                    continue;
                }
                uint8_t target = 0;
                if (!choose_prereq_target(t, row_id, 0, &target)) continue;
                bool dup = false;
                for (unsigned k = 0; k < *count; ++k) if (ids[k] == target) dup = true;
                if (dup) {
                    snprintf(status, sizeof(status), "That quest row is already a prerequisite.");
                    continue;
                }
                uint32_t state = 4;
                if (!choose_value_picker("Prerequisite required state", state_labels,
                                         state_values, 5, state, &state)) continue;
                ids[*count] = target; states[*count] = (uint8_t)state;
                ++*count; changed = true;
            } else {
                uint8_t target = ids[sel];
                if (!choose_prereq_target(t, row_id, target, &target)) continue;
                bool dup = false;
                for (unsigned k = 0; k < *count; ++k)
                    if (k != sel && ids[k] == target) dup = true;
                if (dup) {
                    snprintf(status, sizeof(status), "That quest row is already a prerequisite.");
                    continue;
                }
                uint32_t state = states[sel];
                if (!choose_value_picker("Prerequisite required state", state_labels,
                                         state_values, 5, state, &state)) continue;
                ids[sel] = (uint8_t)target; states[sel] = (uint8_t)state;
                changed = true;
            }
        }
    }
}

static bool roster_family_valid(const RbClassOption *opts, unsigned opt_count, uint32_t fam)
{
    if (!fam) return false;
    for (unsigned i = 0; i < opt_count; ++i) if (opts[i].family == fam) return true;
    return false;
}

static uint32_t roster_first_family(const RbClassOption *opts, unsigned opt_count)
{
    for (unsigned i = 0; i < opt_count; ++i) if (opts[i].family) return opts[i].family;
    return 0;
}

static bool quest_neutralize_inactive_overrides(RbEdit *ed, uint32_t source_id,
                                                uint32_t row_index, const RbTr2 *t,
                                                unsigned reserve_points)
{
    bool changed = false;
    for (unsigned i = 0; i < ed->override_count; ++i) {
        RbOverride *ov = &ed->overrides[i];
        if (ov->table != RB_TAB_QUEST_FLOW || ov->row != source_id ||
            ov->donor_mission || ov->donor_class || ov->column >= 20) continue;
        if (!quest_col_disabled(t, row_index, ov->column, reserve_points)) continue;
        memset(ov->value, 0, sizeof(ov->value));
        if (ov->column == 2 || ov->column == 3 || ov->column == 14) ov->size = 1;
        changed = true;
    }
    return changed;
}

static bool quest_add_spawn(RbEncounter *enc, const RbClassOption *opts, unsigned opt_count,
                            uint32_t *new_id_out)
{
    if (!enc || !enc->tab[RB_TAB_QUEST_FLOW].present) return false;
    if (!enc->volume_count) {
        snprintf(status, sizeof(status), "No spawn entry volumes found in geometry_volume.gmvl.");
        return false;
    }
    if (working.override_count >= RB_MAX_OVERRIDES) {
        snprintf(status, sizeof(status), "Override limit reached; remove an added spawn or edit slot.");
        return false;
    }
    uint32_t next_id = rb_game_quest_next_source_id(enc);
    if (!next_id || next_id > 255) {
        snprintf(status, sizeof(status), "Quest row IDs are full (max 255).");
        return false;
    }
    uint32_t chosen = 0;
    if (!choose_spawn_class(opts, opt_count, 0, &chosen)) return false;
    RbQuestRowDef q;
    memset(&q, 0, sizeof(q));
    q.id = next_id;
    q.start_cond = 1;
    q.climax_cond = 1;
    q.end_cond = 4;
    q.delay = 1;
    q.class_id = (uint8_t)chosen;
    q.number = 1;
    q.goal = 1;
    snprintf(q.volume, sizeof(q.volume), "%s", enc->volumes[0]);
    quest_def_normalize(&q, enc->reserve_points);
    if (!rb_quest_add_save(&working, q.id, &q)) {
        snprintf(status, sizeof(status), "Cannot store new spawn row Q%u.", q.id);
        return false;
    }
    working.deleted_quests[q.id] = 0;
    *new_id_out = q.id;
    return true;
}

static bool quest_delete_row(RbEncounter *enc, uint32_t source_id, uint32_t view_id);

static void edit_quest_row(RbEncounter *enc, uint32_t source_id,
                           const RbClassOption *opts, unsigned opt_count)
{
    int cur = 0;
    char err[160];
    for (;;) {
        if (!enc->tab[RB_TAB_QUEST_FLOW].present) return;
        RbTr2 *t = &enc->tab[RB_TAB_QUEST_FLOW].tr2;
        uint32_t view_id = rb_game_quest_view_id(enc, source_id);
        int row = view_id ? rb_tr2_row_index(t, view_id) : -1;
        if (row < 0) return;
        RbQuestRowDef qdef;
        bool is_added = rb_quest_add_find(&working, source_id, &qdef);
        ui_begin();
        char title[180];
        snprintf(title, sizeof(title), "Quest %u — rule editor%s", view_id,
                 is_added ? " (added spawn)" : "");
        ui_text_box(28, 12, 900, 30, 22, GOLD, title);
        ui_text_box(28, 40, 900, 18, 13, MUTED,
                    "Grayed columns are inactive under the current condition/entry pool and cannot be edited.");
        for (int c = 0; c < 20 && c < (int)t->fields; ++c) {
            int y = 58 + c * 20;
            bool disabled = quest_col_disabled(t, (uint32_t)row, c, enc->reserve_points);
            ui_fill(24, y, 556, 19, c == cur ? SELECTED : PANEL);
            ui_text_box(32, y + 2, 166, 17, 14, disabled ? DIM : TEXT, quest_col_label(c));
            char value[160];
            if (c == 12) {
                uint8_t v = 0;
                cell_u8(t, c, (uint32_t)row, 0, &v);
                if (v >= 1 && v <= opt_count) {
                    unsigned cls_limit = opts[v - 1].limit ? opts[v - 1].limit : 16;
                    snprintf(value, sizeof(value), "C%u %s (%s) lim %u", v, opts[v - 1].display,
                             opts[v - 1].model, cls_limit);
                } else snprintf(value, sizeof(value), "C%u (no enemy)", v);
            } else if (c == 14) {
                uint32_t len = 0; const uint8_t *cc = rb_tr2_cell(t, c, (uint32_t)row, &len);
                if (cc) { size_t n = strnlen((const char *)cc, len < 150 ? len : 150); memcpy(value, cc, n); value[n] = 0; }
                else snprintf(value, sizeof(value), "(not used)");
            } else if (c == 0 || c == 4 || c == 7) {
                uint32_t ticks = 0;
                if (cell_u32(t, c, (uint32_t)row, 0, &ticks))
                    format_ticks_seconds(ticks, value, sizeof(value));
                else describe_quest_cell(t, c, (uint32_t)row, value, sizeof(value));
            } else describe_quest_cell(t, c, (uint32_t)row, value, sizeof(value));
            ui_text_box(202, y + 2, 372, 17, 14, disabled ? DIM : ACCENT, value);
        }
        /* Large guide panel occupies the vacant right side of the screen. */
        ui_fill(592, 56, 344, 410, PANEL);
        ui_text_box(602, 62, 324, 20, 18, GOLD, quest_col_label(cur));
        ui_text_box(602, 82, 324, 14, 11, DIM, quest_col_key(cur));
        ui_text_box(602, 98, 324, 16, 14, GOLD, "WHAT IT DOES");
        ui_text_box(602, 116, 324, 112, 15, TEXT, quest_col_help(cur));
        ui_text_box(602, 232, 324, 16, 14, GOLD, "ALLOWED VALUES / MEANING");
        ui_text_box(602, 250, 324, 84, 15, ACCENT, quest_col_allowed(cur));
        ui_text_box(602, 338, 324, 16, 14, GOLD, "DEPENDENCIES / EFFECT");
        ui_text_box(602, 356, 324, 104, 15, MUTED, quest_col_deps(cur));
        ui_text_box(24, 474, 912, 20, 15, GOLD,
                    "Up/Down column   Cross edit   Triangle delete row   Circle back");
        ui_text_box(24, 498, 912, 20, 14, TEXT, status);
        ui_text_box(24, 520, 912, 18, 13, MUTED,
                    "Flow: Start -> spawn after delay -> Climax (state3) -> End -> Complete (state4). Right panel explains the selected column.");
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) cur = (cur + 19) % 20;
        if (p & SCE_CTRL_DOWN) cur = (cur + 1) % 20;
        if (p & SCE_CTRL_CIRCLE) return;
        if (p & SCE_CTRL_TRIANGLE) {
            if (quest_delete_row(enc, source_id, view_id)) {
                if (!reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err)))
                    snprintf(status, sizeof(status), "%s", err);
                else snprintf(status, sizeof(status), "Deleted Q%u. Rows renumbered; save with Start.", view_id);
                return;
            }
            continue;
        }
        if (!(p & SCE_CTRL_CROSS)) continue;
        if (quest_col_disabled(t, (uint32_t)row, cur, enc->reserve_points)) {
            snprintf(status, sizeof(status), "%s is inactive here. %s", quest_col_label(cur), quest_col_deps(cur));
            continue;
        }
        bool changed = false;
        if (cur == 2 || cur == 3) {
            uint8_t pids[6], pstates[6];
            unsigned pcount = quest_read_prereqs(t, (uint32_t)row, pids, pstates);
            uint16_t start_cond = 0;
            int c_start = rb_tr2_column(t, "quest_flow_start_condition");
            if (c_start >= 0) cell_u16(t, c_start, (uint32_t)row, 0, &start_cond);
            bool prereq_required = (start_cond == 4 || start_cond == 6);
            if (quest_edit_prereqs(t, view_id, pids, pstates, &pcount, prereq_required)) {
                uint8_t src_ids[6], src_states[6];
                unsigned src_n = 0;
                bool map_ok = true;
                for (unsigned k = 0; k < pcount && k < 6; ++k) {
                    uint32_t sid = rb_game_quest_source_id(enc, pids[k]);
                    if (!sid) { map_ok = false; break; }
                    src_ids[src_n] = (uint8_t)sid;
                    src_states[src_n] = pstates[k];
                    ++src_n;
                }
                if (map_ok &&
                    quest_save_prereqs(&working, is_added, source_id, &qdef,
                                       src_ids, src_states, src_n)) {
                    if (is_added) quest_def_normalize(&qdef, enc->reserve_points);
                    changed = true;
                } else {
                    snprintf(status, sizeof(status), "Cannot store prerequisite list (override limit?).");
                }
            }
        } else if (cur == 14) {
            unsigned vsel = 0;
            char current[64] = "";
            uint32_t len = 0; const uint8_t *cc = rb_tr2_cell(t, cur, (uint32_t)row, &len);
            if (cc) { size_t n = strnlen((const char *)cc, len < 63 ? len : 63); memcpy(current, cc, n); current[n] = 0; }
            for (unsigned i = 0; i < enc->volume_count; ++i) if (!strcmp(current, enc->volumes[i])) vsel = i;
            for (;;) {
                ui_begin();
                ui_text_box(40, 16, 880, 30, 22, GOLD, "Spawn volume — valid geometry_volume.gmvl entries");
                if (!enc->volume_count) ui_text_box(60, 100, 840, 30, 18, MUTED, "No entry volumes found in this module.");
                unsigned start = vsel > 9 ? vsel - 9 : 0;
                for (unsigned i = 0; i < 12 && start + i < enc->volume_count; ++i) {
                    int y = 60 + (int)i * 31;
                    ui_fill(40, y, 880, 28, start + i == vsel ? SELECTED : PANEL);
                    ui_text_box(54, y + 5, 840, 22, 17, TEXT, enc->volumes[start + i]);
                }
                ui_text_box(40, 480, 880, 22, 15, GOLD, "Up/Down choose   Cross apply   Circle cancel");
                ui_present();
                uint32_t q = poll_pressed();
                if (q & SCE_CTRL_UP) { if (vsel) --vsel; }
                if (q & SCE_CTRL_DOWN) { if (vsel + 1 < enc->volume_count) ++vsel; }
                if ((q & SCE_CTRL_CROSS) && enc->volume_count) {
                    if (is_added) {
                        snprintf(qdef.volume, sizeof(qdef.volume), "%s", enc->volumes[vsel]);
                        if (rb_quest_add_save(&working, source_id, &qdef)) changed = true;
                    } else {
                        size_t n = strlen(enc->volumes[vsel]) + 1;
                        if (n <= RB_OVERRIDE_BYTES &&
                            rb_override_set(&working, RB_TAB_QUEST_FLOW, source_id, 14, 0,
                                            enc->volumes[vsel], (unsigned)n)) changed = true;
                    }
                    break;
                }
                if (q & SCE_CTRL_CIRCLE) break;
            }
        } else if (cur == 12) {
            uint8_t v = 0; cell_u8(t, cur, (uint32_t)row, 0, &v);
            uint32_t nv = v;
            if (opt_count && choose_spawn_class(opts, opt_count, v, &nv)) {
                unsigned lim = 16;
                if (nv >= 1 && nv <= opt_count)
                    lim = opts[nv - 1].limit ? opts[nv - 1].limit : 16;
                if (lim > 16) lim = 16;
                if (is_added) {
                    qdef.class_id = (uint8_t)nv;
                    if (qdef.number > lim) qdef.number = (uint8_t)lim;
                    quest_def_normalize(&qdef, enc->reserve_points);
                    if (rb_quest_add_save(&working, source_id, &qdef)) changed = true;
                } else {
                    uint8_t b = (uint8_t)nv;
                    bool okc = rb_override_set(&working, RB_TAB_QUEST_FLOW, source_id, 12, 0, &b, 1);
                    uint8_t oldnum = 0;
                    cell_u8(t, 13, (uint32_t)row, 0, &oldnum);
                    if (okc && oldnum > lim) {
                        uint8_t nl = (uint8_t)lim;
                        okc = rb_override_set(&working, RB_TAB_QUEST_FLOW, source_id, 13, 0, &nl, 1);
                    }
                    if (okc) changed = true;
                }
            }
        } else if (cur == 10) {
            uint32_t vals[16]; char labels[16][48]; const char *lptr[16];
            unsigned nf = 0;
            uint8_t cv = 0; cell_u8(t, cur, (uint32_t)row, 0, &cv);
            for (unsigned i = 0; i < opt_count && nf < 15; ++i) {
                uint8_t fam = opts[i].family;
                if (!fam) continue;
                bool dup = false;
                for (unsigned k = 0; k < nf; ++k) if (vals[k] == fam) dup = true;
                if (dup) continue;
                vals[nf] = fam;
                snprintf(labels[nf], sizeof(labels[nf]), "%u  %s", fam, opts[i].display);
                lptr[nf] = labels[nf];
                ++nf;
            }
            if (cv && nf < 16) {
                bool found = false;
                for (unsigned k = 0; k < nf; ++k) if (vals[k] == cv) found = true;
                if (!found) {
                    vals[nf] = cv; snprintf(labels[nf], sizeof(labels[nf]), "%u  (current)", cv);
                    lptr[nf] = labels[nf]; ++nf;
                }
            }
            uint32_t nv = cv;
            if (nf && choose_value_picker("Family quota family (roster families)", lptr, vals, nf, cv, &nv)) {
                if (is_added) {
                    qdef.defeat_family = (uint8_t)nv;
                    if (rb_quest_add_save(&working, source_id, &qdef)) changed = true;
                } else {
                    uint8_t b = (uint8_t)nv;
                    if (rb_override_set(&working, RB_TAB_QUEST_FLOW, source_id, 10, 0, &b, 1)) changed = true;
                }
            }
        } else if (cur < (int)t->fields) {
            uint32_t width = t->col[cur].width;
            uint32_t len = 0;
            const uint8_t *cell = rb_tr2_cell(t, cur, (uint32_t)row, &len);
            if (!width || !cell || len < width) {
                snprintf(status, sizeof(status), "Column %s is an array/read-only column", quest_col_label(cur));
            } else {
                uint32_t v = 0;
                for (uint32_t bi = 0; bi < width && bi < 4; ++bi) v |= (uint32_t)cell[bi] << (8 * bi);
                uint32_t nv = v;
                bool picked = false;
                bool auto_prereq = false;
                uint8_t auto_pre_id = 0, auto_pre_state = 4;
                bool auto_family = false, auto_defeat_num = false;
                uint8_t auto_fam = 0, auto_def_num = 1;
                if (cur == 1) {
                    static const char *labels[] = {
                        "0 - Default / immediate", "1 - Immediate", "2 - Timer",
                        "4 - Prerequisites", "6 - Timer + prerequisites"};
                    uint32_t vals[] = {0,1,2,4,6};
                    picked = choose_value_picker("Start condition", labels, vals, 5, v, &nv);
                    if (picked && (nv == 4 || nv == 6)) {
                        uint8_t tids[6], tst[6];
                        unsigned pre_n = quest_read_prereqs(t, (uint32_t)row, tids, tst);
                        if (!pre_n) {
                            for (uint32_t rr = 0; rr < t->count; ++rr) {
                                uint32_t rid = rd32_local(t, rr);
                                if (!rid || rid > 255 || rid == view_id) continue;
                                uint32_t sid = rb_game_quest_source_id(enc, rid);
                                if (sid) { auto_pre_id = (uint8_t)sid; break; }
                            }
                            if (auto_pre_id) auto_prereq = true;
                            else {
                                snprintf(status, sizeof(status),
                                         "Need another quest row for prerequisite start mode.");
                                picked = false;
                            }
                        }
                    }
                } else if (cur == 5) {
                    static const char *labels[] = {
                        "0 - Default", "1 - Immediate", "2 - Timer",
                        "4 - Remaining HP", "6 - Timer + Remaining HP"};
                    uint32_t vals[] = {0,1,2,4,6};
                    picked = choose_value_picker("Climax condition", labels, vals, 5, v, &nv);
                } else if (cur == 8) {
                    static const char *labels[] = {"1 - Immediate", "2 - Timer", "4 - Defeat spawned enemies", "8 - Family quota"};
                    uint32_t vals[] = {1,2,4,8};
                    picked = choose_value_picker("End condition", labels, vals, 4, v, &nv);
                    if (picked && nv == 8) {
                        uint8_t cur_fam = 0, cur_def = 0;
                        cell_u8(t, 10, (uint32_t)row, 0, &cur_fam);
                        cell_u8(t, 9, (uint32_t)row, 0, &cur_def);
                        if (!roster_family_valid(opts, opt_count, cur_fam)) {
                            uint32_t first = roster_first_family(opts, opt_count);
                            if (!first) {
                                snprintf(status, sizeof(status),
                                         "No enemy family is available for quota end mode.");
                                picked = false;
                            } else {
                                auto_family = true; auto_fam = (uint8_t)first;
                            }
                        }
                        if (!cur_def) { auto_defeat_num = true; auto_def_num = 1; }
                    }
                } else if (cur == 11) {
                    static const char *labels[] = {"1 - 0 seconds", "2 - 30 seconds", "3 - 60 seconds",
                                                   "4 - 120 seconds", "5 - 180 seconds", "6 - 300 seconds"};
                    uint32_t vals[] = {1,2,3,4,5,6};
                    picked = choose_value_picker("Entry delay", labels, vals, 6, v, &nv);
                } else if (cur == 15 || cur == 16 || cur == 17) {
                    static const char *labels[] = {"0 - No", "1 - Yes"};
                    uint32_t vals[] = {0,1};
                    picked = choose_value_picker(quest_col_label(cur), labels, vals, 2, v, &nv);
                } else if (cur == 19) {
                    static const char *labels[] = {"0 - Normal", "1 - State 1", "2 - State 2"};
                    uint32_t vals[] = {0,1,2};
                    picked = choose_value_picker("Spawn state", labels, vals, 3, v, &nv);
                } else {
                    char ttl[120];
                    if (cur == 0 || cur == 4 || cur == 7) {
                        char current_time[64];
                        format_ticks_seconds(v, current_time, sizeof(current_time));
                        snprintf(ttl, sizeof(ttl), "%s row %u — %s; enter ticks",
                                 quest_col_label(cur), view_id, current_time);
                    } else snprintf(ttl, sizeof(ttl), "%s (row %u)", quest_col_label(cur), view_id);
                    picked = number_prompt(ttl, v, &nv);
                    if (picked) {
                        uint32_t max_ticks = (working.time ? working.time : 5999u) * 30u;
                        if ((cur == 0 || cur == 4 || cur == 7) && nv > max_ticks) {
                            char max_desc[64];
                            format_ticks_seconds(max_ticks, max_desc, sizeof(max_desc));
                            snprintf(status, sizeof(status), "Timer must be 0..%s.", max_desc);
                            picked = false;
                        } else if (cur == 13) {
                            uint8_t cls = 0;
                            int ccls = rb_tr2_column(t, "quest_flow_enemy_entry_class_id");
                            if (ccls >= 0) cell_u8(t, ccls, (uint32_t)row, 0, &cls);
                            unsigned lim = 16;
                            if (cls >= 1 && cls <= opt_count) lim = opts[cls - 1].limit ? opts[cls - 1].limit : 16;
                            if (lim > 16) lim = 16;
                            if (nv > lim) {
                                snprintf(status, sizeof(status), "Spawn count must be 0..%u for this class.", lim);
                                picked = false;
                            }
                        } else if (cur == 18 && nv > 16) {
                            snprintf(status, sizeof(status), "Reserve release must be 0..16"); picked = false;
                        } else if (cur == 9 && nv > 127) {
                            snprintf(status, sizeof(status), "Defeat count must be 0..127"); picked = false;
                        } else if (cur == 6 && nv > 100) {
                            snprintf(status, sizeof(status), "Vitality threshold must be 0..100"); picked = false;
                        }
                    }
                }
                if (picked) {
                    if (is_added) {
                        quest_def_set_num(&qdef, cur, nv);
                        if (auto_prereq) {
                            qdef.prereq_count = 1;
                            memset(qdef.prereq_ids, 0, 6); memset(qdef.prereq_states, 0, 6);
                            qdef.prereq_ids[0] = auto_pre_id;
                            qdef.prereq_states[0] = auto_pre_state;
                        }
                        if (auto_defeat_num) qdef.defeat_number = auto_def_num;
                        if (auto_family) qdef.defeat_family = auto_fam;
                        quest_def_normalize(&qdef, enc->reserve_points);
                        if (rb_quest_add_save(&working, source_id, &qdef)) changed = true;
                    } else {
                        uint8_t bytes[4] = {(uint8_t)nv, (uint8_t)(nv >> 8), (uint8_t)(nv >> 16), (uint8_t)(nv >> 24)};
                        bool okc = rb_override_set(&working, RB_TAB_QUEST_FLOW, source_id, cur, 0, bytes, width);
                        if (okc && auto_prereq) {
                            uint8_t id = auto_pre_id, st = auto_pre_state;
                            okc = rb_override_set(&working, RB_TAB_QUEST_FLOW, source_id, 2, 0, &id, 1) &&
                                  rb_override_set(&working, RB_TAB_QUEST_FLOW, source_id, 3, 0, &st, 1);
                        }
                        if (okc && auto_defeat_num) {
                            uint8_t dn = auto_def_num;
                            okc = rb_override_set(&working, RB_TAB_QUEST_FLOW, source_id, 9, 0, &dn, 1);
                        }
                        if (okc && auto_family) {
                            uint8_t fm = auto_fam;
                            okc = rb_override_set(&working, RB_TAB_QUEST_FLOW, source_id, 10, 0, &fm, 1);
                        }
                        if (okc) changed = true;
                    }
                }
            }
        }
        if (changed) {
            working.enemy_dirty = 1; working_dirty = true;
            if (!reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err))) {
                snprintf(status, sizeof(status), "%s", err);
                continue;
            }
            if (is_added) {
                snprintf(status, sizeof(status), "Added spawn rule updated.");
            } else {
                uint32_t nview = rb_game_quest_view_id(enc, source_id);
                int rr = nview ? rb_tr2_row_index(&enc->tab[RB_TAB_QUEST_FLOW].tr2, nview) : -1;
                if (rr >= 0 &&
                    quest_neutralize_inactive_overrides(&working, source_id, (uint32_t)rr,
                                                        &enc->tab[RB_TAB_QUEST_FLOW].tr2,
                                                        enc->reserve_points)) {
                    if (!reload_encounter(enc, edit_module_mission(&working), &working,
                                          err, sizeof(err))) {
                        snprintf(status, sizeof(status), "%s", err);
                        continue;
                    }
                }
                snprintf(status, sizeof(status), "Quest rule updated.");
            }
        }
    }
}

static void open_quest_guide(void)
{
    static const char guide[] =
        "QUEST FLOW GUIDE\n\n"
        "Every row follows: Start mode -> enemy entry (after Entry delay) -> Climax (state 3) -> End mode -> state 4 Complete.\n\n"
        "START MODE (Start mode):\n"
        "0 Default / 1 Immediate: row starts right away.\n"
        "2 Timer: waits Start timer (col 0, 30 ticks = 1 second).\n"
        "4 Prerequisites: waits for Prerequisite rows (col 2/3).\n"
        "6 Timer + prerequisites: waits for both.\n\n"
        "PREREQUISITES (Prereq rows / Prereq states):\n"
        "Pick another quest row and the state it must reach.\n"
        "0 Waiting, 1 Active, 2 Entered/spawned, 3 Climax, 4 Complete.\n"
        "State 4 Complete means that row finished (for End mode 4, its spawned enemies were defeated).\n"
        "State 3 Climax is NOT death; do not use state 3 when you want to wait for a kill.\n\n"
        "CLIMAX MODE (Climax mode / Climax HP %):\n"
        "0 Default / 1 Immediate: Climax right away.\n"
        "2 Timer: Climax after Climax timer (col 4).\n"
        "4 Remaining HP: Climax when enemy HP <= Climax HP % (0..100).\n"
        "6 Timer + Remaining HP: both required.\n\n"
        "END MODE (End mode):\n"
        "1 Immediate: row completes at once.\n"
        "2 Timer: completes after End timer (col 7).\n"
        "4 Defeat spawned enemies: completes when this row's spawned enemy/enemies die -> state 4 Complete.\n"
        "8 Family quota: completes after defeating Quota count enemies of Quota family.\n\n"
        "SPAWN SETTINGS:\n"
        "Entry delay: 1=0s, 2=30s, 3=60s, 4=120s, 5=180s, 6=300s after row starts.\n"
        "Enemy class: effective class C1..Cn from the mission Enemy list.\n"
        "Spawn count: 1..class entry limit (max 16).\n"
        "Entry volume: where the enemy appears in this field.\n"
        "Mission goal: 1 means this row is required for mission clear; 0 is support only.\n\n"
        "YOUR Q1 -> Q2 -> Q3 EXAMPLE (Q1 dies, then Q2/Q3 appear):\n"
        "Q1: Mission goal = 1; End mode = 4 (Defeat spawned enemies). When Q1's enemy dies, Q1 ends in state 4 Complete.\n"
        "Q2: Start mode = 4 Prerequisites; add prerequisite Q1 with state 4 Complete; End mode = 4; set Entry delay as desired.\n"
        "Q3 (also after Q1 dies): Start mode = 4; prerequisite Q1 state 4 Complete; End mode = 4; give Q3 its own Entry delay.\n"
        "Q3 (after Q2 dies): Start mode = 4; prerequisite Q2 state 4 Complete; End mode = 4; set Entry delay.\n"
        "If Q3 waits for Q1 but has prerequisite Q2 state 2 Entered, it will not wait for Q1 death the way you expect.\n\n"
        "Deleting a row: Triangle in the spawn list or rule editor. Remaining Q numbers compact downward; save the draft with Start in the mission editor before building.";
    unsigned skip = 0;
    for (;;) {
        ui_begin();
        ui_text_box(28, 12, 904, 30, 23, GOLD, "Quest flow guide — keys, states and chain recipe");
        ui_fill(24, 50, 912, 408, PANEL);
        ui_text_box_scroll(34, 60, 892, 388, 17, TEXT, guide, skip);
        ui_text_box(24, 472, 912, 22, 16, GOLD, "Up/Down scroll   Circle back");
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (skip) --skip; }
        if (p & SCE_CTRL_DOWN) ++skip;
        if (p & SCE_CTRL_CIRCLE) return;
    }
}

static bool quest_delete_row(RbEncounter *enc, uint32_t source_id, uint32_t view_id)
{
    if (!enc || !enc->tab[RB_TAB_QUEST_FLOW].present) return false;
    RbQuestRowDef qdef;
    bool is_added = rb_quest_add_find(&working, source_id, &qdef);
    char msg[220];
    if (is_added)
        snprintf(msg, sizeof(msg), "Remove added spawn row Q%u?\nRemaining rows will be renumbered.", view_id);
    else
        snprintf(msg, sizeof(msg), "Delete spawn row Q%u?\nLater rows and prerequisite references will be renumbered.", view_id);
    if (!confirm_yesno(msg)) return false;
    if (is_added) rb_quest_add_remove(&working, source_id);
    else working.deleted_quests[source_id] = 1;
    working.enemy_dirty = 1; working_dirty = true;
    return true;
}

static void open_spawns_screen(void)
{
    char err[180] = "";
    if (!ensure_game(err, sizeof(err))) { snprintf(status, sizeof(status), "%s", err); return; }
    RbEncounter *enc = calloc(1, sizeof(*enc));
    if (!enc) { snprintf(status, sizeof(status), "Out of memory opening spawns."); return; }
    if (!reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err))) {
        snprintf(status, sizeof(status), "%s", err); free(enc); return;
    }
    if (!enc->tab[RB_TAB_QUEST_FLOW].present) {
        snprintf(status, sizeof(status), "This mission module has no quest_flow.tr2.");
        rb_game_encounter_free(enc); free(enc); return;
    }
    RbClassOption opts[RB_MAX_ENEMIES + 6];
    unsigned opt_count = 0;
    char opt_err[128] = "";
    if (!rb_game_class_options(&game, edit_module_mission(&working), &working,
                               opts, RB_MAX_ENEMIES, &opt_count, opt_err, sizeof(opt_err)))
        opt_count = 0;
    unsigned sel = 0;
    for (;;) {
        RbTr2 *t = &enc->tab[RB_TAB_QUEST_FLOW].tr2;
        ui_begin();
        unsigned deleted_count = 0;
        for (unsigned q = 0; q < 256; ++q) if (working.deleted_quests[q]) ++deleted_count;
        ui_text_box(24, 10, 912, 28, 22, GOLD, "Mission spawns / quest_flow.tr2 — effective order Q1..Qn");
        char sub[240];
        snprintf(sub, sizeof(sub), "%u quest rows  %u enemy classes  %u spawn volumes  %u stock row(s) marked deleted",
                 t->count, opt_count ? opt_count : enc->class_count, enc->volume_count, deleted_count);
        ui_text_box(24, 38, 912, 20, 14, MUTED, sub);
        ui_text_box(24, 58, 912, 18, 13, DIM,
                    "List order matches build. Row IDs are compacted after deletion; deleted enemy classes remove their rows.");
        unsigned start = sel > 9 ? sel - 9 : 0;
        for (unsigned r = 0; r < 10 && start + r < t->count; ++r) {
            uint32_t row = start + r;
            int y = 84 + (int)r * 36;
            ui_fill(24, y, 558, 32, row == sel ? SELECTED : PANEL);
            char vol[64] = "", line[220];
            int c_start = rb_tr2_column(t, "quest_flow_start_condition");
            int c_end = rb_tr2_column(t, "quest_flow_end_condition");
            int c_cls = rb_tr2_column(t, "quest_flow_enemy_entry_class_id");
            int c_num = rb_tr2_column(t, "quest_flow_enemy_entry_number");
            int c_del = rb_tr2_column(t, "quest_flow_enemy_entry_delay");
            int c_vol = rb_tr2_column(t, "quest_flow_enemy_entry_volume");
            int c_goal = rb_tr2_column(t, "quest_flow_is_mission_goal");
            uint32_t cls = 0, num = 0, del = 0, goal = 0;
            uint16_t sc = 0, ec = 0;
            if (c_start >= 0) cell_u16(t, c_start, row, 0, &sc);
            if (c_end >= 0) cell_u16(t, c_end, row, 0, &ec);
            if (c_cls >= 0) cell_u8(t, c_cls, row, 0, (uint8_t *)&cls);
            if (c_num >= 0) cell_u8(t, c_num, row, 0, (uint8_t *)&num);
            if (c_del >= 0) cell_u8(t, c_del, row, 0, (uint8_t *)&del);
            if (c_goal >= 0) cell_u8(t, c_goal, row, 0, (uint8_t *)&goal);
            if (c_vol >= 0) { uint32_t vl = 0; const uint8_t *vc = rb_tr2_cell(t, c_vol, row, &vl); if (vc) { size_t n = strnlen((const char *)vc, vl < 63 ? vl : 63); memcpy(vol, vc, n); vol[n] = 0; } }
            const char *cname = "none";
            if (cls >= 1 && cls <= opt_count) cname = opts[cls - 1].display;
            else if (cls >= 1 && cls <= enc->class_count) cname = enc->class_display[cls - 1];
            snprintf(line, sizeof(line), "Q%-2u %s C%-2u %-10.10s x%-2u %-10.10s S%u E%u D%u",
                     rd32_local(t, row), goal ? "GOAL" : "    ", cls, cname, num, vol, sc, ec, del);
            ui_text_box(32, y + 6, 542, 24, 15, TEXT, line);
        }
        if (!t->count) {
            ui_fill(24, 84, 558, 64, PANEL);
            ui_text_box(38, 94, 530, 24, 17, GOLD, "No spawn rows remain in this mission.");
            ui_text_box(38, 120, 530, 22, 14, TEXT,
                        "Press Select to add a new spawn row, or Square to restore stock rows.");
        }
        /* Right-side guide panel uses the otherwise vacant half of the screen. */
        ui_fill(596, 70, 340, 396, PANEL);
        ui_text_box(606, 78, 320, 20, 17, GOLD, "QUEST FLOW SHORTCUTS");
        ui_text_box(606, 104, 320, 352, 14, TEXT,
                    "Lifecycle: Start -> spawn -> Climax -> End -> state4 Complete\n"
                    "\n"
                    "Q1 dies -> Q2/Q3\n"
                    "Q1: Goal 1, End mode 4\n"
                    "Q2: Start 4, prereq Q1 state4, End4\n"
                    "Q3: Start 4, prereq Q1 state4, End4, Delay\n"
                    "Use Q2 state4 if Q3 waits for Q2.\n"
                    "State3 Climax is NOT death; state4 Complete is done.\n"
                    "\n"
                    "Start: 0/1 immediate, 2 timer, 4 prereq, 6 both\n"
                    "States: 0 Wait,1 Active,2 Entered,3 Climax,4 Complete\n"
                    "End: 1 immediate,2 timer,4 defeat,8 quota\n"
                    "Delay 1..6 = 0/30/60/120/180/300s after start\n"
                    "\n"
                    "Press R for full guide with all columns.");
        ui_text_box(24, 474, 912, 20, 14, GOLD,
                    "Up/Down spawn   Cross edit   Select add   Triangle delete   R full guide");
        ui_text_box(24, 496, 912, 18, 14, GOLD,
                    "Square restore stock deleted rows   Circle back");
        ui_text_box(24, 518, 912, 20, 14, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; }
        if (p & SCE_CTRL_DOWN) { if (sel + 1 < t->count) ++sel; }
        if ((p & SCE_CTRL_CROSS) && t->count) {
            uint32_t view_id = rd32_local(t, sel);
            uint32_t source_id = rb_game_quest_source_id(enc, view_id);
            if (source_id) {
                edit_quest_row(enc, source_id, opts, opt_count);
                unsigned qn = enc->tab[RB_TAB_QUEST_FLOW].tr2.count;
                if (sel >= qn) sel = qn ? qn - 1 : 0;
            } else snprintf(status, sizeof(status), "Cannot resolve quest row Q%u in this view.", view_id);
        }
        if (p & SCE_CTRL_SELECT) {
            uint32_t new_source = 0;
            if (quest_add_spawn(enc, opts, opt_count, &new_source)) {
                working.enemy_dirty = 1; working_dirty = true;
                if (!reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err))) {
                    snprintf(status, sizeof(status), "%s", err);
                } else {
                    uint32_t new_view = rb_game_quest_view_id(enc, new_source);
                    RbTr2 *nt = &enc->tab[RB_TAB_QUEST_FLOW].tr2;
                    if (new_view)
                        for (uint32_t r = 0; r < nt->count; ++r)
                            if (rd32_local(nt, r) == new_view) { sel = r; break; }
                    snprintf(status, sizeof(status),
                             "Added spawn row Q%u; edit its class, count, volume and rules.",
                             new_view ? new_view : new_source);
                    edit_quest_row(enc, new_source, opts, opt_count);
                }
            }
        }
        if ((p & SCE_CTRL_TRIANGLE) && t->count) {
            uint32_t view_id = rd32_local(t, sel);
            uint32_t source_id = rb_game_quest_source_id(enc, view_id);
            if (!source_id) snprintf(status, sizeof(status), "Cannot resolve spawn row Q%u.", view_id);
            else if (quest_delete_row(enc, source_id, view_id)) {
                if (!reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err)))
                    snprintf(status, sizeof(status), "%s", err);
                else {
                    snprintf(status, sizeof(status), "Deleted Q%u. Rows renumbered; save with Start.", view_id);
                    if (sel && sel >= enc->tab[RB_TAB_QUEST_FLOW].tr2.count) --sel;
                }
            }
        }
        if (p & SCE_CTRL_RTRIGGER) open_quest_guide();
        if (p & SCE_CTRL_SQUARE) {
            if (!deleted_count) snprintf(status, sizeof(status), "No explicitly deleted spawn rows to restore.");
            else if (confirm_yesno("Restore all spawn rows deleted with Triangle?")) {
                memset(working.deleted_quests, 0, sizeof(working.deleted_quests));
                working.enemy_dirty = 1; working_dirty = true;
                if (!reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err)))
                    snprintf(status, sizeof(status), "%s", err);
                else snprintf(status, sizeof(status), "Deleted spawn rows restored.");
            }
        }
        if (p & SCE_CTRL_CIRCLE) break;
    }
    rb_game_encounter_free(enc);
    free(enc);
}

static const RbLsdChoice *lsd_choice_by_id(const RbLsdChoice *list, unsigned count, uint16_t id)
{
    for (unsigned i = 0; i < count; ++i) if (list[i].id == id) return &list[i];
    return NULL;
}
static void lsd_default_device(RbLsdDevice *d)
{
    memset(d, 0, sizeof(*d));
    d->effect_count = 1;
    d->effects[0] = (RbLsdEffect){0, 120, 13, 100, 2, -1, 0, 0, 100, 0};
}
static void lsd_init_effect(RbLsdEffect *e)
{
    *e = (RbLsdEffect){0, 120, 13, 100, 2, -1, 0, 0, 100, 0};
}
static bool lsd_is_zero_effect(const RbLsdEffect *e)
{
    static const RbLsdEffect z;
    return !memcmp(e, &z, sizeof(*e));
}
static void lsd_mark_dirty(void)
{
    working.lsd_dirty = 1;
    working.kst_dirty = 1;
    working_dirty = true;
}
static void lsd_custom_editor(int slot)
{
    RbLsdDevice *d = &working.lsd[slot];
    if (!working.lsd_custom[slot]) {
        lsd_default_device(d);
        working.lsd_custom[slot] = 1;
        lsd_mark_dirty();
    }
    if (d->effect_count < 1 || d->effect_count > 3) d->effect_count = 1;
    unsigned sel = 0, scroll = 0;
    bool changed = false;
    char note[220] = "Choose a row and press Cross to enter a valid value.";
    for (;;) {
        unsigned rows = 8 + (unsigned)d->effect_count * 9;
        if (sel >= rows) sel = rows - 1;
        unsigned page = 8;
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + page) scroll = sel - page + 1;
        ui_begin();
        ui_text_box(24, 10, 912, 30, 22, GOLD, "Custom Link Support Device editor");
        char sub[220];
        snprintf(sub, sizeof(sub), "Slot %d  |  KST device ID is assigned automatically on build  |  %u effect(s)", slot + 1, d->effect_count);
        ui_text_box(24, 40, 912, 20, 14, MUTED, sub);
        for (unsigned r = 0; r < page && scroll + r < rows; ++r) {
            unsigned idx = scroll + r;
            int y = 66 + (int)r * 41;
            ui_fill(24, y, 912, 37, idx == sel ? SELECTED : PANEL);
            char label[110], value[160];
            if (idx < 7) {
                snprintf(label, sizeof(label), "Attack percentage %u (-1000..1000)", idx + 1);
                snprintf(value, sizeof(value), "%d", (int)d->attack[idx]);
            } else if (idx == 7) {
                snprintf(label, sizeof(label), "Effect count (1..3)");
                snprintf(value, sizeof(value), "%u", d->effect_count);
            } else {
                unsigned ei = (idx - 8) / 9;
                unsigned fi = (idx - 8) % 9;
                const RbLsdEffect *e = &d->effects[ei];
                static const char *const names[9] = {
                    "Start time (seconds, before mission timer)",
                    "Duration (seconds, -1 unlimited)",
                    "Efficacy ID (1..26)", "Efficacy parameter (-1000..30000)",
                    "Target ID (1..5)", "Target parameter (-1..5)",
                    "Condition ID (0..11)", "Condition parameter (-1..100)",
                    "Probability (1..100)"
                };
                int vals[9] = {e->start_time, e->duration_time, e->efficacy_id, e->efficacy_param,
                               e->target_id, e->target_param, e->condition_id, e->condition_param,
                               e->probability};
                snprintf(label, sizeof(label), "Effect %u: %s", ei + 1, names[fi]);
                snprintf(value, sizeof(value), "%d", vals[fi]);
            }
            ui_text_box(36, y + 8, 610, 24, 16, TEXT, label);
            ui_text_box(660, y + 8, 260, 24, 17, ACCENT, value);
        }
        ui_text_box(24, 470, 910, 20, 14, GOLD,
                    "Up/Down row   L/R page   Cross edit value   Circle back to Link Support Devices");
        ui_text_box(24, 496, 910, 20, 14, MUTED, note);
        ui_text_box(24, 518, 910, 20, 14, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; else sel = rows - 1; }
        if (p & SCE_CTRL_DOWN) sel = (sel + 1) % rows;
        if (p & (SCE_CTRL_LEFT | SCE_CTRL_LTRIGGER)) { if (sel >= page) sel -= page; }
        if (p & (SCE_CTRL_RIGHT | SCE_CTRL_RTRIGGER)) { sel += page; if (sel >= rows) sel = rows - 1; }
        if (p & SCE_CTRL_CIRCLE) break;
        if (!(p & SCE_CTRL_CROSS)) continue;
        int old_count = d->effect_count;
        bool edited = false;
        if (sel < 7) {
            int v = d->attack[sel];
            if (signed_number_prompt("Attack percentage", v, &v)) {
                if (v < -1000 || v > 1000) snprintf(note, sizeof(note), "Attack percentage must be -1000..1000.");
                else { d->attack[sel] = (int16_t)v; edited = true; }
            } else snprintf(note, sizeof(note), "Edit cancelled.");
        } else if (sel == 7) {
            uint32_t nv = d->effect_count;
            if (number_prompt("Effect count (1..3)", nv, &nv)) {
                if (nv < 1 || nv > 3) snprintf(note, sizeof(note), "Effect count must be 1..3.");
                else {
                    d->effect_count = (uint8_t)nv;
                    for (int j = old_count; j < (int)d->effect_count; ++j)
                        if (lsd_is_zero_effect(&d->effects[j])) lsd_init_effect(&d->effects[j]);
                    edited = true;
                }
            } else snprintf(note, sizeof(note), "Edit cancelled.");
        } else {
            unsigned ei = (sel - 8) / 9;
            unsigned fi = (sel - 8) % 9;
            RbLsdEffect *e = &d->effects[ei];
            int v = 0;
            if (fi == 0) v = e->start_time;
            else if (fi == 1) v = e->duration_time;
            else if (fi == 2) v = e->efficacy_id;
            else if (fi == 3) v = e->efficacy_param;
            else if (fi == 4) v = e->target_id;
            else if (fi == 5) v = e->target_param;
            else if (fi == 6) v = e->condition_id;
            else if (fi == 7) v = e->condition_param;
            else v = e->probability;
            if (signed_number_prompt("Link Support value", v, &v)) {
                int lo = -32768, hi = 32767;
                int mission_time = working.time ? (int)working.time : 5999;
                if (fi == 0) { lo = 0; hi = mission_time - 1; }
                else if (fi == 1) { lo = -1; hi = 5999; if (v == 0) hi = -2; }
                else if (fi == 2) { lo = 1; hi = 26; }
                else if (fi == 3) { lo = -1000; hi = 30000; }
                else if (fi == 4) { lo = 1; hi = 5; }
                else if (fi == 5) { lo = -1; hi = 5; }
                else if (fi == 6) { lo = 0; hi = 11; }
                else if (fi == 7) { lo = -1; hi = 100; }
                else { lo = 1; hi = 100; }
                if (v < lo || v > hi) {
                    if (fi == 1 && v == 0) snprintf(note, sizeof(note), "Duration must be 1..5999, or -1 for unlimited.");
                    else if (fi == 0) snprintf(note, sizeof(note), "Start time must be 0..%d seconds.", mission_time - 1);
                    else snprintf(note, sizeof(note), "Value must be %d..%d.", lo, hi);
                } else {
                    if (fi == 0) e->start_time = (int16_t)v;
                    else if (fi == 1) e->duration_time = (int16_t)v;
                    else if (fi == 2) e->efficacy_id = (int16_t)v;
                    else if (fi == 3) e->efficacy_param = (int16_t)v;
                    else if (fi == 4) e->target_id = (int16_t)v;
                    else if (fi == 5) e->target_param = (int16_t)v;
                    else if (fi == 6) e->condition_id = (int16_t)v;
                    else if (fi == 7) e->condition_param = (int16_t)v;
                    else e->probability = (uint8_t)v;
                    edited = true;
                }
            } else snprintf(note, sizeof(note), "Edit cancelled.");
        }
        if (edited) {
            snprintf(note, sizeof(note), "Value updated. Press Circle to return.");
            if (!changed) { changed = true; lsd_mark_dirty(); }
        }
    }
    if (changed) lsd_mark_dirty();
}

static int lsd_choose_slot(const RbLsdChoice *choices, unsigned count, bool *as_custom)
{
    unsigned rows = count + 2;
    unsigned sel = 0;
    *as_custom = false;
    for (;;) {
        ui_begin();
        ui_text_box(24, 10, 912, 30, 22, GOLD, "Link Support Device — choose article for slot");
        ui_text_box(24, 42, 912, 20, 14, MUTED,
                    "Cross selects stock/none   Square copies a stock device into the custom editor   Circle cancels");
        unsigned page = 10;
        unsigned scroll = sel >= page ? sel - page + 1 : 0;
        for (unsigned r = 0; r < page && scroll + r < rows; ++r) {
            unsigned idx = scroll + r;
            int y = 68 + (int)r * 43;
            ui_fill(24, y, 912, 39, idx == sel ? SELECTED : PANEL);
            char line[320];
            if (idx == 0) snprintf(line, sizeof(line), "None — clear mission device slot");
            else if (idx == count + 1) snprintf(line, sizeof(line), "[Custom Device] — edit effects and attack values");
            else {
                const RbLsdChoice *c = &choices[idx - 1];
                snprintf(line, sizeof(line), "%-4u %-34s  %u effect(s)  ATK %d/%d/%d",
                         c->id, c->name, c->effect_count, c->device.attack[0],
                         c->device.attack[1], c->device.attack[2]);
            }
            ui_text_box(36, y + 9, 894, 22, 16, TEXT, line);
        }
        if (sel >= 1 && sel <= count) {
            const RbLsdChoice *c = &choices[sel - 1];
            char detail[300];
            snprintf(detail, sizeof(detail), "ID %u  %s  |  %.180s", c->id, c->name,
                     c->description[0] ? c->description : "No description in lsd_str.tr2.");
            ui_text_box(26, 484, 908, 22, 14, ACCENT, detail);
        }
        ui_text_box(24, 508, 912, 20, 14, GOLD, "Up/Down choose   Cross apply   Square edit as custom   Circle cancel");
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; else sel = rows - 1; }
        if (p & SCE_CTRL_DOWN) sel = (sel + 1) % rows;
        if (p & (SCE_CTRL_LEFT | SCE_CTRL_LTRIGGER)) { if (sel >= 10) sel -= 10; else sel = 0; }
        if (p & (SCE_CTRL_RIGHT | SCE_CTRL_RTRIGGER)) { sel += 10; if (sel >= rows) sel = rows - 1; }
        if (p & SCE_CTRL_CIRCLE) return -1;
        if (p & SCE_CTRL_SQUARE) {
            if (sel >= 1 && sel <= count) { *as_custom = true; return (int)(sel - 1); }
            if (sel == 0) return -1;
            return -3;
        }
        if (p & SCE_CTRL_CROSS) {
            if (sel == 0) return -2;
            if (sel == count + 1) return -3;
            return (int)(sel - 1);
        }
    }
}

static void open_lsd_screen(void)
{
    char err[180] = "";
    if (!ensure_game(err, sizeof(err))) { snprintf(status, sizeof(status), "%s", err); return; }
    RbLsdChoice *choices = NULL;
    unsigned choice_count = 0;
    if (!rb_game_lsd_devices(&game, &choices, &choice_count, err, sizeof(err))) {
        snprintf(status, sizeof(status), "%s", err);
        return;
    }
    if (!working.lsd_dirty) {
        uint16_t devs[2] = {0, 0};
        uint16_t source = edit_module_mission(&working);
        if (rb_game_mission_lsd(&game, source, devs, err, sizeof(err))) {
            working.lsd_device[0] = devs[0];
            working.lsd_device[1] = devs[1];
        }
        working.lsd_custom[0] = working.lsd_custom[1] = 0;
    }
    unsigned sel = 0;
    char note[220] = "Cross chooses a stock device or custom device; Square edits a custom copy.";
    for (;;) {
        ui_begin();
        ui_text_box(24, 10, 912, 30, 22, GOLD, "Mission Link Support Devices — lsd.tr2 / article.kst");
        ui_text_box(24, 42, 912, 20, 14, MUTED,
                    "Two mission slots are stored in mission.kst +0xec and +0xee. Custom devices create private article/lsd rows.");
        for (int slot = 0; slot < 2; ++slot) {
            int y = 74 + slot * 172;
            ui_fill(24, y, 912, 160, slot == (int)sel ? SELECTED : PANEL);
            const RbLsdDevice *d = &working.lsd[slot];
            char head[360];
            if (working.lsd_custom[slot]) {
                snprintf(head, sizeof(head), "Slot %d: CUSTOM DEVICE  |  %u effect(s)  |  attack %d/%d/%d/%d/%d/%d/%d",
                         slot + 1, d->effect_count, d->attack[0], d->attack[1], d->attack[2],
                         d->attack[3], d->attack[4], d->attack[5], d->attack[6]);
            } else if (working.lsd_device[slot]) {
                const RbLsdChoice *c = lsd_choice_by_id(choices, choice_count, working.lsd_device[slot]);
                snprintf(head, sizeof(head), "Slot %d: article %u  %s", slot + 1,
                         working.lsd_device[slot], c ? c->name : "(unknown device ID)");
            } else {
                snprintf(head, sizeof(head), "Slot %d: NONE (0)", slot + 1);
            }
            ui_text_box(36, y + 6, 890, 24, 18, TEXT, head);
            const RbLsdDevice *shown = d;
            RbLsdDevice tmp;
            if (!working.lsd_custom[slot] && working.lsd_device[slot]) {
                const RbLsdChoice *c = lsd_choice_by_id(choices, choice_count, working.lsd_device[slot]);
                if (c) { tmp = c->device; shown = &tmp; }
            }
            int count = working.lsd_custom[slot] ? d->effect_count : (shown ? shown->effect_count : 0);
            for (int j = 0; j < count && j < 3; ++j) {
                const RbLsdEffect *ef = &shown->effects[j];
                char line[260];
                snprintf(line, sizeof(line),
                         "  E%d: start %ds  duration %ds  efficacy %d/%d  target %d/%d  condition %d/%d  %u%%",
                         j + 1, ef->start_time, ef->duration_time, ef->efficacy_id,
                         ef->efficacy_param, ef->target_id, ef->target_param,
                         ef->condition_id, ef->condition_param, ef->probability);
                ui_text_box(50, y + 38 + j * 24, 870, 22, 15, ACCENT, line);
            }
            if (!count) ui_text_box(50, y + 38, 870, 22, 15, MUTED, "  No active effects.");
            if (working.lsd_custom[slot])
                ui_text_box(36, y + 126, 890, 20, 14, GOLD,
                            "Custom row/attack data is written to article_nodbg.kst, lsd.tr2 and lsd_str.tr2 on Build.");
        }
        ui_text_box(24, 446, 912, 22, 16, GOLD,
                    "Up/Down slot   Cross choose article   Square custom editor   Triangle clear slot   Circle back");
        ui_text_box(24, 474, 912, 20, 14, MUTED, note);
        ui_text_box(24, 502, 912, 22, 14, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) sel = (sel + 1) & 1;
        if (p & SCE_CTRL_DOWN) sel = (sel + 1) & 1;
        if (p & SCE_CTRL_CIRCLE) break;
        if (p & SCE_CTRL_TRIANGLE) {
            working.lsd_device[sel] = 0; working.lsd_custom[sel] = 0;
            lsd_mark_dirty();
            snprintf(note, sizeof(note), "Slot %u cleared.", sel + 1);
            continue;
        }
        if (p & SCE_CTRL_CROSS) {
            bool as_custom = false;
            int pick = lsd_choose_slot(choices, choice_count, &as_custom);
            if (pick == -1) { snprintf(status, sizeof(status), "Link Support Device selection cancelled."); continue; }
            if (pick == -2) {
                working.lsd_device[sel] = 0; working.lsd_custom[sel] = 0;
                lsd_mark_dirty();
                snprintf(note, sizeof(note), "Slot %u set to none.", sel + 1);
            } else if (pick == -3 || (pick >= 0 && as_custom)) {
                if (pick >= 0) {
                    working.lsd[sel] = choices[pick].device;
                    if (!working.lsd[sel].effect_count) lsd_default_device(&working.lsd[sel]);
                    working.lsd_custom[sel] = 1;
                    lsd_mark_dirty();
                } else if (!working.lsd_custom[sel]) {
                    lsd_default_device(&working.lsd[sel]);
                    working.lsd_custom[sel] = 1;
                    lsd_mark_dirty();
                }
                lsd_custom_editor((int)sel);
                snprintf(note, sizeof(note), "Slot %u custom device ready.", sel + 1);
            } else if (pick >= 0 && (unsigned)pick < choice_count) {
                working.lsd_device[sel] = choices[pick].id;
                working.lsd_custom[sel] = 0;
                lsd_mark_dirty();
                snprintf(note, sizeof(note), "Slot %u set to article %u (%s).", sel + 1,
                         choices[pick].id, choices[pick].name);
            }
        }
        if (p & SCE_CTRL_SQUARE) {
            if (!working.lsd_custom[sel] && working.lsd_device[sel]) {
                const RbLsdChoice *c = lsd_choice_by_id(choices, choice_count, working.lsd_device[sel]);
                if (c) working.lsd[sel] = c->device;
            }
            if (!working.lsd_custom[sel] && !working.lsd[sel].effect_count)
                lsd_default_device(&working.lsd[sel]);
            working.lsd_custom[sel] = 1;
            lsd_mark_dirty();
            lsd_custom_editor((int)sel);
            snprintf(note, sizeof(note), "Slot %u custom device ready.", sel + 1);
        }
    }
    rb_game_lsd_devices_free(choices);
}

static const RbArticle *find_article(const RbArticle *arts, unsigned count, uint16_t id)
{
    unsigned lo = 0, hi = count;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (arts[mid].id < id) lo = mid + 1;
        else hi = mid;
    }
    return lo < count && arts[lo].id == id ? &arts[lo] : NULL;
}
static bool pick_article_id(const RbArticle *arts, unsigned count, const char *title,
                            uint16_t current, uint16_t *out)
{
    unsigned rows = count + 2;
    unsigned sel = 0;
    for (unsigned i = 0; i < count; ++i) if (arts[i].id == current) { sel = i + 2; break; }
    if (current == 0) sel = 0;
    else if (!sel) sel = 1;
    for (;;) {
        ui_begin();
        ui_text_box(24, 10, 912, 28, 21, GOLD, title);
        ui_text_box(24, 40, 912, 18, 13, MUTED,
                    "Up/Down choose   L/R jump 100   Cross apply   Circle cancel");
        unsigned page = 12;
        unsigned start = sel >= page ? sel - page + 1 : 0;
        for (unsigned r = 0; r < page && start + r < rows; ++r) {
            unsigned idx = start + r;
            int y = 64 + (int)r * 34;
            ui_fill(24, y, 912, 30, idx == sel ? SELECTED : PANEL);
            char line[300];
            if (idx == 0) snprintf(line, sizeof(line), "0  (empty reward slot)");
            else if (idx == 1) snprintf(line, sizeof(line), "Enter special/article ID manually...");
            else {
                const RbArticle *a = &arts[idx - 2];
                snprintf(line, sizeof(line), "%5u  type %-3u  %s", a->id, a->type, a->name);
            }
            ui_text_box(36, y + 5, 890, 22, 16, TEXT, line);
        }
        ui_text_box(24, 490, 912, 20, 14, GOLD, "Cross select   Circle cancel");
        ui_text_box(24, 512, 912, 20, 14, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; else sel = rows - 1; }
        if (p & SCE_CTRL_DOWN) sel = (sel + 1) % rows;
        if (p & (SCE_CTRL_LEFT | SCE_CTRL_LTRIGGER)) { if (sel >= 100) sel -= 100; else sel = 0; }
        if (p & (SCE_CTRL_RIGHT | SCE_CTRL_RTRIGGER)) { sel += 100; if (sel >= rows) sel = rows - 1; }
        if (p & SCE_CTRL_CIRCLE) return false;
        if (p & SCE_CTRL_CROSS) {
            if (sel == 0) { *out = 0; return true; }
            if (sel == 1) {
                uint32_t v = current;
                if (number_prompt("Article/reward ID (0..65535)", v, &v) && v <= 65535) {
                    *out = (uint16_t)v; return true;
                }
                continue;
            }
            *out = arts[sel - 2].id;
            return true;
        }
    }
}
static void edit_reward_slot(unsigned slot, const RbArticle *arts, unsigned count)
{
    unsigned sel = 0;
    for (;;) {
        ui_begin();
        char title[160], line[300];
        snprintf(title, sizeof(title), "Reward slot %u / 32", slot + 1);
        ui_text_box(28, 14, 900, 30, 22, GOLD, title);
        const RbArticle *a = find_article(arts, count, working.reward_id[slot]);
        if (working.reward_id[slot] == 0) snprintf(line, sizeof(line), "Article ID: 0 (empty)");
        else if (a) snprintf(line, sizeof(line), "Article ID: %u — %s (type %u)", a->id, a->name, a->type);
        else snprintf(line, sizeof(line), "Article ID: %u — special/unknown code", working.reward_id[slot]);
        const char *labels[4] = {"Article ID", "Weight / drop rate (0..100)", "Quantity / count (0..255)", "Extra / flags (0..255)"};
        char values[4][160];
        snprintf(values[0], sizeof(values[0]), "%.*s", (int)sizeof(values[0]) - 1, line);
        snprintf(values[1], sizeof(values[1]), "%u", working.reward_weight[slot]);
        snprintf(values[2], sizeof(values[2]), "%u", working.reward_qty[slot]);
        snprintf(values[3], sizeof(values[3]), "%u", working.reward_extra[slot]);
        for (int i = 0; i < 4; ++i) {
            int y = 86 + i * 62;
            ui_fill(28, y, 900, 54, i == (int)sel ? SELECTED : PANEL);
            ui_text_box(40, y + 6, 400, 22, 17, ACCENT, labels[i]);
            ui_text_box(40, y + 28, 870, 22, 16, TEXT, values[i]);
        }
        ui_text_box(28, 400, 900, 24, 16, GOLD,
                    "Up/Down field   Cross edit   Square zero this slot   Circle back");
        ui_text_box(28, 440, 900, 22, 14, MUTED,
                    "Reward count at mission.kst +0xe8 is recalculated as the number of non-zero IDs on Build.");
        ui_text_box(28, 492, 900, 22, 14, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) sel = (sel + 3) % 4;
        if (p & SCE_CTRL_DOWN) sel = (sel + 1) % 4;
        if (p & SCE_CTRL_CIRCLE) return;
        if (p & SCE_CTRL_SQUARE) {
            working.reward_id[slot] = 0;
            working.reward_weight[slot] = 0;
            working.reward_qty[slot] = 0;
            working.reward_extra[slot] = 0;
            working.reward_dirty = 1; working.kst_dirty = 1; working_dirty = true;
            snprintf(status, sizeof(status), "Reward slot %u cleared.", slot + 1);
            continue;
        }
        if (!(p & SCE_CTRL_CROSS)) continue;
        if (sel == 0) {
            uint16_t id = working.reward_id[slot];
            if (pick_article_id(arts, count, "Choose reward article", id, &id) && id != working.reward_id[slot]) {
                working.reward_id[slot] = id;
                if (!working.reward_weight[slot]) working.reward_weight[slot] = 100;
                working.reward_dirty = 1; working.kst_dirty = 1; working_dirty = true;
                snprintf(status, sizeof(status), "Reward slot %u article set to %u.", slot + 1, id);
            }
        } else if (sel == 1) {
            uint32_t v = working.reward_weight[slot];
            if (number_prompt("Reward weight (0..100)", v, &v)) {
                if (v > 100) snprintf(status, sizeof(status), "Weight must be 0..100.");
                else { working.reward_weight[slot] = (uint8_t)v; working.reward_dirty = 1; working.kst_dirty = 1; working_dirty = true; }
            }
        } else if (sel == 2) {
            uint32_t v = working.reward_qty[slot];
            if (number_prompt("Reward quantity (0..255)", v, &v)) {
                if (v > 255) snprintf(status, sizeof(status), "Quantity must be 0..255.");
                else { working.reward_qty[slot] = (uint8_t)v; working.reward_dirty = 1; working.kst_dirty = 1; working_dirty = true; }
            }
        } else {
            uint32_t v = working.reward_extra[slot];
            if (number_prompt("Reward extra/flags (0..255)", v, &v)) {
                if (v > 255) snprintf(status, sizeof(status), "Extra must be 0..255.");
                else { working.reward_extra[slot] = (uint8_t)v; working.reward_dirty = 1; working.kst_dirty = 1; working_dirty = true; }
            }
        }
    }
}
static void open_rewards_screen(void)
{
    char err[200] = "";
    if (!ensure_game(err, sizeof(err))) { snprintf(status, sizeof(status), "%s", err); return; }
    if (!working.reward_dirty) {
        uint16_t source = edit_module_mission(&working);
        if (!rb_game_mission_rewards(&game, source, working.reward_id, working.reward_weight,
                                     working.reward_qty, working.reward_extra, err, sizeof(err))) {
            snprintf(status, sizeof(status), "%s", err); return;
        }
    }
    RbArticle *articles = NULL; unsigned acount = 0;
    if (!rb_game_articles(&game, &articles, &acount, err, sizeof(err))) {
        snprintf(status, sizeof(status), "%s", err); return;
    }
    unsigned sel = 0, scroll = 0;
    for (;;) {
        ui_begin();
        ui_text_box(26, 12, 910, 30, 22, GOLD, "Mission rewards — mission.kst +0x1c/+0x5c/+0x7c/+0x9c");
        ui_text_box(26, 42, 910, 20, 14, MUTED,
                    "32 reward slots: article ID, weight, quantity and extra bytes. Empty slots have ID 0.");
        unsigned page = 8;
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + page) scroll = sel - page + 1;
        for (unsigned r = 0; r < page && scroll + r < 32; ++r) {
            unsigned idx = scroll + r;
            int y = 70 + (int)r * 47;
            ui_fill(26, y, 908, 42, idx == sel ? SELECTED : PANEL);
            const RbArticle *a = find_article(articles, acount, working.reward_id[idx]);
            char namebuf[120];
            if (!working.reward_id[idx]) snprintf(namebuf, sizeof(namebuf), "(empty)");
            else if (a) snprintf(namebuf, sizeof(namebuf), "%s", a->name);
            else snprintf(namebuf, sizeof(namebuf), "(special/unknown article)");
            char line[320];
            snprintf(line, sizeof(line), "Slot %2u   ID %-5u  %-38s  w %-3u q %-3u x %-3u",
                     idx + 1, working.reward_id[idx], namebuf, working.reward_weight[idx],
                     working.reward_qty[idx], working.reward_extra[idx]);
            ui_text_box(38, y + 10, 884, 24, 16, TEXT, line);
        }
        ui_text_box(26, 458, 910, 22, 15, GOLD,
                    "Up/Down slot   L/R page   Cross edit slot   Circle back");
        ui_text_box(26, 486, 910, 20, 14, MUTED,
                    "Weights are 0..100 drop weights; quantity/extra are the dense reward arrays stored in the row.");
        ui_text_box(26, 512, 910, 20, 14, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; }
        if (p & SCE_CTRL_DOWN) { if (sel + 1 < 32) ++sel; }
        if (p & (SCE_CTRL_LEFT | SCE_CTRL_LTRIGGER)) { if (sel >= page) sel -= page; else sel = 0; }
        if (p & (SCE_CTRL_RIGHT | SCE_CTRL_RTRIGGER)) { sel += page; if (sel >= 32) sel = 31; }
        if (p & SCE_CTRL_CROSS) edit_reward_slot(sel, articles, acount);
        if (p & SCE_CTRL_CIRCLE) break;
    }
    rb_game_articles_free(articles);
}

static bool choose_enemy_icon(unsigned current, uint8_t *out)
{
    unsigned sel = current <= 96 ? current : 0;
    for (;;) {
        unsigned page = sel / 12, start = page * 12;
        ui_begin();
        ui_text_box(24, 10, 912, 30, 22, GOLD, "Enemy icon picker — AvatarCard_Aragami.gxt");
        ui_text_box(24, 40, 912, 18, 13, MUTED,
                    "97 real game Aragami cards. Frame 96 is the stock UNKNOWN placeholder.");
        for (unsigned r = 0; r < 4; ++r) {
            for (unsigned c = 0; c < 3; ++c) {
                unsigned idx = start + r * 3 + c;
                if (idx >= 97) continue;
                int x = 28 + (int)c * 188;
                int y = 68 + (int)r * 102;
                ui_fill(x - 3, y - 3, 182, 98, idx == sel ? SELECTED : PANEL);
                ui_icon(idx, x + 2, y, 172, 78);
                char lab[40];
                snprintf(lab, sizeof(lab), "Frame %u%s", idx, idx == 96 ? "  UNKNOWN" : "");
                ui_text_box(x + 4, y + 79, 170, 16, 12, idx == sel ? GOLD : TEXT, lab);
            }
        }
        ui_fill(604, 68, 332, 150, PANEL);
        ui_icon(sel, 612, 72, 316, 141);
        char info[128];
        snprintf(info, sizeof(info), "Selected: frame %u%s", sel,
                 sel == 96 ? " (UNKNOWN placeholder)" : "");
        ui_text_box(604, 224, 332, 22, 16, GOLD, info);
        ui_text_box(604, 250, 332, 70, 14, MUTED,
                    sel == 96 ? "Replace the UNKNOWN placeholder with a real Aragami card for the mission info panel."
                              : "This frame is written directly to the mission.kst expected-enemy icon slot.");
        ui_text_box(24, 486, 912, 22, 15, GOLD,
                    "Arrows choose card   L/R page   Cross apply   Circle cancel");
        char pg[64];
        snprintf(pg, sizeof(pg), "Page %u / 9   Frame %u", page + 1, sel);
        ui_text_box(24, 514, 912, 20, 14, TEXT, pg);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel >= 3) sel -= 3; }
        if (p & SCE_CTRL_DOWN) { if (sel + 3 < 97) sel += 3; }
        if (p & SCE_CTRL_LEFT) { if (sel) --sel; }
        if (p & SCE_CTRL_RIGHT) { if (sel + 1 < 97) ++sel; }
        if (p & SCE_CTRL_LTRIGGER) { if (sel >= 12) sel -= 12; else sel = 0; }
        if (p & SCE_CTRL_RTRIGGER) { sel += 12; if (sel >= 97) sel = 96; }
        if (p & SCE_CTRL_CROSS) { *out = (uint8_t)sel; return true; }
        if (p & SCE_CTRL_CIRCLE) return false;
    }
}

static void survival_read(uint16_t id, const RbEdit *override, uint8_t *count,
                          uint16_t ids[7], uint8_t *flag)
{
    memset(ids, 0, sizeof(uint16_t) * 7);
    *count = 0; *flag = 0;
    const RbEdit *e = override ? override : find_edit(id);
    if (e && e->survival_dirty) {
        unsigned n = e->survival_count > 7 ? 7 : e->survival_count;
        *count = (uint8_t)n;
        for (unsigned i = 0; i < n; ++i) ids[i] = e->survival_phases[i];
        *flag = (uint8_t)e->survival_flag;
        return;
    }
    if (e && e->is_clone) return; /* fresh clones never inherit donor chains */
    const RcMission *m = rc_find(&catalog, id);
    if (m) {
        unsigned n = m->chain_count > 7 ? 7 : m->chain_count;
        *count = (uint8_t)n;
        for (unsigned i = 0; i < n; ++i) ids[i] = m->chain[i];
        *flag = m->survival_flag;
    }
}
static const char *mission_title_by_id(uint16_t id, char *buf, size_t cap)
{
    const RbEdit *e = id == working.id ? &working : find_edit(id);
    if (e) snprintf(buf, cap, "%s", e->str[0][ED_TITLE]);
    else {
        const RcMission *m = rc_find(&catalog, id);
        snprintf(buf, cap, "%s", m ? m->str[0][0] : "?");
    }
    return buf;
}
static bool survival_in_list(const uint16_t *ids, unsigned n, uint16_t id)
{
    for (unsigned i = 0; i < n; ++i) if (ids[i] == id) return true;
    return false;
}
static bool survival_phase_owner(uint16_t id, uint16_t *root_out, unsigned *phase_out)
{
    for (unsigned i = 0; i < catalog.count; ++i) {
        const RcMission *m = &catalog.items[i];
        if (catalog_is_stale_custom_clone(m)) continue;
        uint8_t cnt, fl; uint16_t ch[7];
        survival_read(m->id, NULL, &cnt, ch, &fl);
        for (unsigned k = 0; k < cnt; ++k)
            if (ch[k] == id) {
                if (root_out) *root_out = m->id;
                if (phase_out) *phase_out = k + 2;
                return true;
            }
    }
    for (unsigned i = 0; i < edit_count; ++i) {
        const RbEdit *e = &edits[i];
        if (!e->is_clone || !e->survival_dirty) continue;
        unsigned n = e->survival_count > 7 ? 7 : e->survival_count;
        for (unsigned k = 0; k < n; ++k)
            if (e->survival_phases[k] == id) {
                if (root_out) *root_out = e->id;
                if (phase_out) *phase_out = k + 2;
                return true;
            }
    }
    return false;
}
static const char *editor_survival_label(const RbEdit *e)
{
    uint8_t cnt, fl; uint16_t ch[7];
    survival_read(e->id, e, &cnt, ch, &fl);
    if (cnt) return "Survival Mission Chain";
    if (e->survival_dirty) return "Create Survival Mission";
    if (!e->is_clone) {
        const RcMission *m = rc_find(&catalog, e->id);
        if (m && m->survival_flag) return "Survival Phase (linked)";
    }
    return "Create Survival Mission";
}
static int survival_pick_free(uint16_t current_id, const uint16_t *temp_ids,
                              unsigned temp_count, uint16_t *out)
{
    uint8_t *locked = calloc(65536, 1);
    uint16_t *cand = calloc(2048, sizeof(*cand));
    if (!locked || !cand) { free(locked); free(cand); return 0; }
    for (unsigned i = 0; i < catalog.count; ++i) {
        const RcMission *m = &catalog.items[i];
        if (catalog_is_stale_custom_clone(m)) continue;
        if ((m->id >= 10000 && m->id < 20000) || m->category < 1 || m->category > 15)
            locked[m->id] = 1;
        const RbEdit *e = find_edit(m->id);
        if (e && e->survival_dirty) {
            if (e->survival_count) {
                locked[m->id] = 1;
                for (unsigned k = 0; k < e->survival_count && k < 7; ++k)
                    locked[e->survival_phases[k]] = 1;
            }
        } else if (m->chain_count) {
            locked[m->id] = 1;
            for (unsigned k = 0; k < m->chain_count && k < 7; ++k) locked[m->chain[k]] = 1;
        } else if (m->survival_flag) {
            locked[m->id] = 1;
        }
    }
    for (unsigned i = 0; i < edit_count; ++i) {
        const RbEdit *e = &edits[i];
        if (e->is_clone && e->survival_dirty && e->survival_count) {
            locked[e->id] = 1;
            for (unsigned k = 0; k < e->survival_count && k < 7; ++k)
                locked[e->survival_phases[k]] = 1;
        }
    }
    unsigned n = 0;
    for (unsigned i = 0; i < catalog.count && n < 2048; ++i) {
        const RcMission *m = &catalog.items[i];
        if (catalog_is_stale_custom_clone(m)) continue;
        if (m->id == current_id || locked[m->id] || survival_in_list(temp_ids, temp_count, m->id))
            continue;
        cand[n++] = m->id;
    }
    for (unsigned i = 0; i < edit_count && n < 2048; ++i) {
        const RbEdit *e = &edits[i];
        if (!e->is_clone) continue;
        if (e->id == current_id || locked[e->id] || survival_in_list(temp_ids, temp_count, e->id))
            continue;
        if (rc_find(&catalog, e->id)) continue;
        cand[n++] = e->id;
    }
    free(locked);
    if (!n) {
        free(cand);
        snprintf(status, sizeof(status), "No free unlinked missions remain for a survival phase.");
        return 0;
    }
    unsigned sel = 0;
    const unsigned page = 10;
    bool picked = false;
    for (;;) {
        unsigned start = sel >= page ? sel - page + 1 : 0;
        ui_begin();
        ui_text_box(24, 10, 912, 30, 22, GOLD, "Survival phase picker — free unlinked missions");
        ui_text_box(24, 40, 912, 18, 13, MUTED,
                    "Only missions not already root/phase of a survival chain are listed. Cross selects.");
        for (unsigned r = 0; r < page && start + r < n; ++r) {
            unsigned idx = start + r;
            int y = 68 + (int)r * 41;
            ui_fill(24, y, 912, 37, idx == sel ? SELECTED : PANEL);
            char title[64], line[240];
            mission_title_by_id(cand[idx], title, sizeof(title));
            const RbEdit *e = find_edit(cand[idx]);
            const RcMission *m = rc_find(&catalog, cand[idx]);
            unsigned rank = e ? e->rank : m ? m->rank : 0;
            unsigned field = e ? e->field : m ? m->field : 0;
            snprintf(line, sizeof(line), "ID %-5u  R%-2u F%-2u  %s",
                     cand[idx], rank, field, title);
            ui_text_box(36, y + 8, 890, 22, 17, TEXT, line);
        }
        ui_text_box(24, 478, 912, 22, 15, GOLD,
                    "Up/Down mission   L/R page   Cross add/replace this phase   Circle cancel");
        char info[120];
        snprintf(info, sizeof(info), "%u free mission(s) available   (%u / %u)", n, sel + 1, n);
        ui_text_box(24, 510, 912, 20, 14, TEXT, info);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; else sel = n - 1; }
        if (p & SCE_CTRL_DOWN) sel = (sel + 1) % n;
        if (p & (SCE_CTRL_LEFT | SCE_CTRL_LTRIGGER)) { if (sel >= page) sel -= page; else sel = 0; }
        if (p & (SCE_CTRL_RIGHT | SCE_CTRL_RTRIGGER)) { sel += page; if (sel >= n) sel = n - 1; }
        if (p & SCE_CTRL_CROSS) { *out = cand[sel]; picked = true; break; }
        if (p & SCE_CTRL_CIRCLE) break;
    }
    free(cand);
    return picked ? 1 : 0;
}
static void edit_survival_phase(uint16_t id, char *note, size_t note_cap)
{
    if (id == working.id) {
        snprintf(note, note_cap, "Phase 1 is the current mission; press Circle to return and edit it.");
        return;
    }
    RbEdit *saved = malloc(sizeof(*saved));
    if (!saved) { snprintf(note, note_cap, "Out of memory."); return; }
    *saved = working;
    bool saved_new = working_new, saved_dirty = working_dirty;
    unsigned saved_editor_row = editor_row;
    char saved_status[sizeof(status)];
    memcpy(saved_status, status, sizeof(status));
    open_editor(id, false);
    working = *saved;
    working_new = saved_new; working_dirty = saved_dirty;
    editor_row = saved_editor_row;
    memcpy(status, saved_status, sizeof(status));
    free(saved);
    if (find_edit(id))
        snprintf(note, note_cap, "Phase mission %u edited; draft saved without clearing the chain.", id);
    else
        snprintf(note, note_cap, "Returned from phase mission %u (no changes saved).", id);
}

static void open_survival_screen(void)
{
    uint8_t base_count = 0, base_flag = 0;
    uint16_t base_ids[7];
    survival_read(working.id, &working, &base_count, base_ids, &base_flag);
    uint16_t owner = 0; unsigned phase_no = 0;
    if (survival_phase_owner(working.id, &owner, &phase_no)) {
        uint8_t oc = 0, of = 0; uint16_t och[7];
        survival_read(owner, NULL, &oc, och, &of);
        for (;;) {
            ui_begin();
            ui_text_box(24, 12, 912, 30, 22, GOLD, "Survival Mission — linked phase");
            char msg[240];
            snprintf(msg, sizeof(msg), "This mission ID %u is already Phase %u of survival mission P1 ID %u.",
                     working.id, phase_no, owner);
            ui_text_box(24, 48, 912, 42, 17, TEXT, msg);
            char tbuf[64];
            mission_title_by_id(owner, tbuf, sizeof(tbuf));
            snprintf(msg, sizeof(msg), "Phase 1: ID %u  %s", owner, tbuf);
            ui_text_box(40, 104, 880, 24, 18, GOLD, msg);
            for (unsigned k = 0; k < oc; ++k) {
                const char *label = (k + 2 == phase_no) ? "  <== selected phase" : "";
                mission_title_by_id(och[k], tbuf, sizeof(tbuf));
                snprintf(msg, sizeof(msg), "Phase %u: ID %u  %s%s", k + 2, och[k], tbuf, label);
                ui_text_box(40, 134 + (int)k * 30, 880, 24, 17,
                            k + 2 == phase_no ? ACCENT : TEXT, msg);
            }
            ui_text_box(24, 474, 912, 22, 15, GOLD,
                        "R edit this linked phase mission without unchaining   Circle back");
            ui_text_box(24, 510, 912, 20, 14, MUTED,
                        "It remains reserved as this chain's phase; editing it does not release the chain.");
            ui_present();
            uint32_t p = poll_pressed();
            if (p & SCE_CTRL_RTRIGGER) {
                snprintf(status, sizeof(status), "Editing linked phase mission %u without clearing chain.", working.id);
                return;
            }
            if (p & (SCE_CTRL_CIRCLE | SCE_CTRL_CROSS)) break;
        }
        return;
    }
    bool existing = base_count > 0 || base_flag != 0;
    uint8_t tmp_count = base_count > 7 ? 7 : base_count;
    uint16_t tmp[7];
    memcpy(tmp, base_ids, sizeof(tmp));
    uint8_t tmp_flag = base_flag ? base_flag : 1;
    unsigned sel = 0;
    char note[220] = "";
    for (;;) {
        if (sel > tmp_count) sel = tmp_count;
        ui_begin();
        ui_text_box(24, 10, 912, 30, 22, GOLD,
                    tmp_count ? "Survival Mission Chain — phase order" : "Create Survival Mission");
        ui_text_box(24, 42, 912, 20, 14, MUTED,
                    "Phase 1 is the mission currently being edited. Select at least 1 more free mission (2+ phases).");
        char tbuf[64], line[280];
        int y = 72;
        ui_fill(24, y, 912, 34, sel == 0 ? SELECTED : PANEL);
        mission_title_by_id(working.id, tbuf, sizeof(tbuf));
        snprintf(line, sizeof(line), "Phase 1   ID %u   %s   [current mission]", working.id, tbuf);
        ui_text_box(36, y + 7, 890, 24, 18, GOLD, line);
        for (unsigned i = 0; i < tmp_count; ++i) {
            y = 110 + (int)i * 36;
            ui_fill(24, y, 912, 32, sel == i + 1 ? SELECTED : PANEL);
            mission_title_by_id(tmp[i], tbuf, sizeof(tbuf));
            const RbEdit *e = find_edit(tmp[i]);
            const RcMission *m = rc_find(&catalog, tmp[i]);
            unsigned rank = e ? e->rank : m ? m->rank : 0;
            unsigned field = e ? e->field : m ? m->field : 0;
            snprintf(line, sizeof(line), "Phase %u   ID %u   R%-2u F%-2u   %s",
                     i + 2, tmp[i], rank, field, tbuf);
            ui_text_box(36, y + 6, 890, 22, 17, TEXT, line);
        }
        if (!tmp_count) {
            ui_fill(24, 114, 912, 70, PANEL);
            ui_text_box(40, 128, 880, 24, 17, MUTED,
                        "No additional phases selected. Press Select to choose Phase 2 from free missions.");
            ui_text_box(40, 154, 880, 20, 14, MUTED,
                        "Mission BGM / Create Survival Mission tab links Phase 1 with the chosen phase order.");
        }
        snprintf(line, sizeof(line), "Total phases: %u   (phase 1 + %u additional, max 8 total)", tmp_count + 1, tmp_count);
        ui_text_box(24, 398, 912, 22, 15, ACCENT, line);
        ui_text_box(24, 428, 912, 20, 15, GOLD,
                    "Up/Down phase   Select add   Cross replace   Triangle remove   Square finish/link");
        ui_text_box(24, 450, 912, 20, 15, GOLD,
                    "R edit selected phase mission   Start clear/unlink chain   Circle cancel/back");
        ui_text_box(24, 490, 912, 20, 14, MUTED,
                    "Linked phase missions become reserved hidden phases and cannot be linked elsewhere.");
        ui_text_box(24, 514, 912, 20, 14, TEXT, note[0] ? note : status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; else sel = tmp_count; }
        if (p & SCE_CTRL_DOWN) { if (sel < tmp_count) ++sel; else sel = 0; }
        if (p & SCE_CTRL_RTRIGGER) {
            if (sel == 0) snprintf(note, sizeof(note), "Phase 1 is the current mission; Circle back to edit it.");
            else edit_survival_phase(tmp[sel - 1], note, sizeof(note));
            continue;
        }
        if (p & SCE_CTRL_CIRCLE) break;
        if (p & SCE_CTRL_START) {
            if (!tmp_count && !existing) {
                snprintf(note, sizeof(note), "No survival chain to clear.");
            } else if (confirm_yesno("Clear this survival mission chain and release its phases?")) {
                memset(working.survival_phases, 0, sizeof(working.survival_phases));
                working.survival_dirty = 1; working.survival_count = 0; working.survival_flag = 0;
                working.kst_dirty = 1; working_dirty = true;
                snprintf(status, sizeof(status), "Survival chain cleared for mission %u.", working.id);
                return;
            }
        }
        if (p & SCE_CTRL_SELECT) {
            if (tmp_count >= 7) { snprintf(note, sizeof(note), "Maximum 8 phases total (phase 1 + 7)."); continue; }
            uint16_t picked = 0;
            if (survival_pick_free(working.id, tmp, tmp_count, &picked)) {
                tmp[tmp_count++] = picked;
                sel = tmp_count;
                snprintf(note, sizeof(note), "Phase %u set to mission ID %u.", tmp_count + 1, picked);
            }
        }
        if (p & SCE_CTRL_CROSS) {
            if (sel == 0) {
                if (tmp_count >= 7) { snprintf(note, sizeof(note), "Maximum 8 phases total (phase 1 + 7)."); continue; }
                uint16_t picked = 0;
                if (survival_pick_free(working.id, tmp, tmp_count, &picked)) {
                    tmp[tmp_count++] = picked;
                    sel = tmp_count;
                    snprintf(note, sizeof(note), "Phase %u set to mission ID %u.", tmp_count + 1, picked);
                }
            } else {
                uint16_t picked = 0;
                if (survival_pick_free(working.id, tmp, tmp_count, &picked)) {
                    tmp[sel - 1] = picked;
                    snprintf(note, sizeof(note), "Phase %u replaced with mission ID %u.", sel + 1, picked);
                }
            }
        }
        if (p & SCE_CTRL_TRIANGLE) {
            if (!sel) snprintf(note, sizeof(note), "Phase 1 is the current mission and cannot be removed.");
            else {
                uint16_t removed = tmp[sel - 1];
                for (unsigned i = sel; i < tmp_count; ++i) tmp[i - 1] = tmp[i];
                tmp[--tmp_count] = 0;
                if (sel > tmp_count) sel = tmp_count;
                snprintf(note, sizeof(note), "Phase mission %u removed from chain.", removed);
            }
        }
        if (p & SCE_CTRL_SQUARE) {
            if (tmp_count < 1) {
                snprintf(note, sizeof(note), "Select at least one additional free mission: minimum 2 phases total.");
                continue;
            }
            working.survival_dirty = 1;
            working.survival_count = tmp_count;
            memcpy(working.survival_phases, tmp, sizeof(tmp));
            working.survival_flag = tmp_flag ? tmp_flag : 1;
            working.kst_dirty = 1; working_dirty = true;
            snprintf(status, sizeof(status), "Survival mission linked: %u phases starting at mission ID %u.",
                     tmp_count + 1, working.id);
            return;
        }
    }
}

static bool entry_point_name_valid(const char *name)
{
    size_t n = strnlen(name, RB_SPAWN_NAME);
    if (!n || n >= RB_SPAWN_NAME) return false;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c <= 0x20 || c >= 0x7f) return false;
    }
    return true;
}

static void open_entry_points_screen(void)
{
    char err[200] = "";
    if (!ensure_game(err, sizeof(err))) { snprintf(status, sizeof(status), "%s", err); return; }
    RbEncounter *enc = calloc(1, sizeof(*enc));
    if (!enc) { snprintf(status, sizeof(status), "Out of memory opening entry points."); return; }
    if (!reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err))) {
        snprintf(status, sizeof(status), "%s", err);
        free(enc); return;
    }
    if (!enc->entry_points_present || enc->entry_point_count != RB_SPAWN_POINTS) {
        snprintf(status, sizeof(status),
                 "StartVolumeName_str is missing or does not contain 8 entry names.");
        rb_game_encounter_free(enc); free(enc); return;
    }
    if (!working.spawn_dirty) {
        for (unsigned i = 0; i < RB_SPAWN_POINTS; ++i)
            snprintf(working.spawn_points[i], RB_SPAWN_NAME, "%s", enc->entry_points[i]);
    }
    unsigned sel = 0;
    for (;;) {
        ui_begin();
        ui_text_box(26, 12, 910, 30, 22, GOLD,
                    "Player / NPC entry points — StartVolumeName_str");
        ui_text_box(26, 42, 910, 20, 14, MUTED,
                    "Module group-6 field geometry entries (8 space-separated names, mirrored to all 3 locales).");
        for (unsigned i = 0; i < RB_SPAWN_POINTS; ++i) {
            int y = 70 + (int)i * 44;
            ui_fill(26, y, 908, 38, i == sel ? SELECTED : PANEL);
            char label[40];
            if (i < 4) snprintf(label, sizeof(label), "Slot %u  NPC %u", i + 1, i + 1);
            else snprintf(label, sizeof(label), "Slot %u  Player %u", i + 1, i - 3);
            ui_text_box(38, y + 7, 180, 24, 18, i == sel ? GOLD : ACCENT, label);
            ui_text_box(230, y + 7, 690, 24, 19, TEXT, working.spawn_points[i]);
        }
        ui_text_box(26, 430, 910, 20, 15, GOLD,
                    "Up/Down entry   Cross edit name   Circle back to editor (Start there saves draft)");
        ui_text_box(26, 452, 910, 18, 13, TEXT,
                    "Slots 1-4 = NPC spawn points, slots 5-8 = player spawn points.");
        ui_text_box(26, 474, 910, 18, 13, MUTED,
                    "Names must match entries in geometry_volume.gmvl (for example FIX_Event_Entry_0001).");
        ui_text_box(26, 504, 910, 22, 14, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) sel = (sel + RB_SPAWN_POINTS - 1) % RB_SPAWN_POINTS;
        if (p & SCE_CTRL_DOWN) sel = (sel + 1) % RB_SPAWN_POINTS;
        if (p & SCE_CTRL_CROSS) {
            char buf[RB_SPAWN_NAME];
            snprintf(buf, sizeof(buf), "%s", working.spawn_points[sel]);
            char caption[96];
            snprintf(caption, sizeof(caption), "Slot %u (%s %u) entry name",
                     sel + 1, sel < 4 ? "NPC" : "Player", sel < 4 ? sel + 1 : sel - 3);
            if (keyboard(caption, buf, sizeof(buf), false)) {
                if (!entry_point_name_valid(buf)) {
                    snprintf(status, sizeof(status),
                             "Entry name must be 1..%u printable non-space characters.",
                             RB_SPAWN_NAME - 1);
                } else if (strcmp(buf, working.spawn_points[sel])) {
                    snprintf(working.spawn_points[sel], RB_SPAWN_NAME, "%s", buf);
                    working.spawn_dirty = 1;
                    working.enemy_dirty = 1;
                    working_dirty = true;
                    snprintf(status, sizeof(status),
                             "Entry slot %u set to %s.", sel + 1, buf);
                }
            }
        }
        if (p & SCE_CTRL_CIRCLE) break;
    }
    rb_game_encounter_free(enc);
    free(enc);
}

static void open_icons_screen(void)
{
    char err[200] = "";
    if (!ensure_game(err, sizeof(err))) { snprintf(status, sizeof(status), "%s", err); return; }
    if (!working.enemy_icon_dirty) {
        uint16_t source = edit_module_mission(&working);
        uint8_t n = 0, tmp[5] = {0};
        if (!rb_game_mission_enemy_icons(&game, source, &n, tmp, err, sizeof(err))) {
            snprintf(status, sizeof(status), "%s", err); return;
        }
        working.enemy_icon_count = n > 5 ? 5 : n;
        memcpy(working.enemy_icons, tmp, 5);
        for (unsigned i = 0; i < 5; ++i)
            if (working.enemy_icons[i] > 96) working.enemy_icons[i] = 0;
    }
    unsigned sel = 0;
    for (;;) {
        unsigned count = working.enemy_icon_count > 5 ? 5 : working.enemy_icon_count;
        if (count && sel >= count) sel = count - 1;
        ui_begin();
        ui_text_box(26, 12, 910, 30, 22, GOLD, "Expected enemy icons — mission.kst +0xf8/+0xf9");
        ui_text_box(26, 42, 910, 20, 14, MUTED,
                    "1..5 Aragami card frames (0..96) from AvatarCard_Aragami.gxt; frame 96 is UNKNOWN.");
        for (unsigned i = 0; i < count; ++i) {
            int y = 70 + (int)i * 76;
            ui_fill(26, y, 908, 70, i == sel ? SELECTED : PANEL);
            if (ui_icons_ready()) ui_icon(working.enemy_icons[i], 34, y + 4, 136, 62);
            else {
                ui_fill(34, y + 4, 136, 62, 0xff2f1f15);
                ui_text_box(38, y + 24, 128, 18, 12, MUTED, "icons.vdb missing");
            }
            char line[220];
            snprintf(line, sizeof(line), "Slot %u   frame %u%s", i + 1,
                     working.enemy_icons[i],
                     working.enemy_icons[i] == 96 ? "   [UNKNOWN placeholder]" : "");
            ui_text_box(184, y + 10, 730, 24, 18, TEXT, line);
            snprintf(line, sizeof(line), "mission.kst +0xf9[%u] = %u", i, working.enemy_icons[i]);
            ui_text_box(184, y + 38, 730, 20, 14, MUTED, line);
        }
        if (!count) {
            ui_fill(26, 110, 908, 80, PANEL);
            ui_text_box(44, 130, 870, 30, 18, MUTED,
                        "No expected enemy icons. Press Select to add one.");
        }
        ui_text_box(26, 462, 910, 22, 15, GOLD,
                    "Up/Down slot   Cross change icon (preview picker)   Triangle remove   Select add");
        ui_text_box(26, 488, 910, 20, 14, MUTED,
                    "The Mission Order info panel displays these Aragami cards. Build writes +0xf8/+0xf9.");
        ui_text_box(26, 512, 910, 20, 14, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (count && (p & SCE_CTRL_UP)) { if (sel) --sel; }
        if (count && (p & SCE_CTRL_DOWN)) { if (sel + 1 < count) ++sel; }
        if (count && (p & SCE_CTRL_CROSS)) {
            uint8_t frame = 0;
            if (choose_enemy_icon(working.enemy_icons[sel], &frame)) {
                working.enemy_icons[sel] = frame;
                working.enemy_icon_dirty = 1; working.kst_dirty = 1; working_dirty = true;
                snprintf(status, sizeof(status), "Icon slot %u set to frame %u%s.",
                         sel + 1, frame, frame == 96 ? " (UNKNOWN)" : "");
            }
        }
        if (count && (p & SCE_CTRL_TRIANGLE)) {
            for (unsigned i = sel; i + 1 < count; ++i) working.enemy_icons[i] = working.enemy_icons[i + 1];
            working.enemy_icons[count - 1] = 0;
            working.enemy_icon_count = (uint8_t)(count - 1);
            working.enemy_icon_dirty = 1; working.kst_dirty = 1; working_dirty = true;
            if (sel && sel >= count - 1) --sel;
            snprintf(status, sizeof(status), "Icon slot removed.");
        }
        if (p & SCE_CTRL_SELECT) {
            if (count >= 5) snprintf(status, sizeof(status), "Icon list full (5 slots).");
            else {
                uint8_t frame = 0;
                if (choose_enemy_icon(0, &frame)) {
                    working.enemy_icons[count] = frame;
                    working.enemy_icon_count = (uint8_t)(count + 1);
                    working.enemy_icon_dirty = 1; working.kst_dirty = 1; working_dirty = true;
                    sel = count;
                    snprintf(status, sizeof(status), "Icon slot %u added (frame %u).", count + 1, frame);
                }
            }
        }
        if (p & SCE_CTRL_CIRCLE) break;
    }
}

static bool save_working_to_drafts(void)
{
    RbEdit *slot = find_edit(working.id);
    RbEdit *previous = NULL;
    unsigned old_count = edit_count;
    if (!slot) {
        if (edit_count >= RB_MAX_EDITS) { snprintf(status, sizeof(status), "Draft limit reached."); return false; }
        slot = edits + edit_count++;
    } else {
        previous = malloc(sizeof(*previous));
        if (!previous) { snprintf(status, sizeof(status), "Cannot stage draft save; existing draft kept."); return false; }
        *previous = *slot;
    }
    *slot = working;
    bool saved = save_project();
    if (!saved) {
        if (previous) *slot = *previous;
        edit_count = old_count;
    } else rebuild_visible();
    free(previous);
    return saved;
}

static void open_editor(uint16_t id, bool clone_new)
{
    const RcMission *m = rc_find(&catalog, id);
    if (!m && !clone_new) {
        RbEdit *e = find_edit(id);
        if (!e) { snprintf(status, sizeof(status), "Mission %u not found in catalog.", id); return; }
        /* A clone draft not in stock catalog cannot be opened without donor metadata. */
        if (!e->is_clone) { snprintf(status, sizeof(status), "Mission %u not found in catalog.", id); return; }
        working = *e; working_new = false; working_dirty = false;
    } else if (clone_new) {
        if (!m) { snprintf(status, sizeof(status), "Select a stock mission to clone."); return; }
        uint16_t new_id = 0;
        if (!choose_clone_id(id, &new_id)) { snprintf(status, sizeof(status), "No free clone slot for this mission."); return; }
        active_clone_donor = (uint16_t)(id % 10000);
        const RcMission *free_src = catalog_free_source(&catalog, m);
        const RcMission *twin = catalog_free_twin(&catalog, m);
        bool remapped = twin && twin != m;
        init_edit_from_mission(&working, m, true, new_id);
        working_new = true; working_dirty = true;
        log_write("Clone created: selected=%u \"%s\" -> draft=%u donor=%u \"%s\" source_kind=%s free_twin=%s field=%u rank=%u time=%u",
                  (unsigned)m->id, m->str[0][0], (unsigned)working.id,
                  (unsigned)working.donor, free_src->str[0][0],
                  remapped ? "story-version" : "free-mission",
                  remapped ? "remapped" : "not-needed",
                  (unsigned)working.field, (unsigned)working.rank, (unsigned)working.time);
    } else {
        RbEdit *existing = find_edit(id);
        if (existing) { working = *existing; working_new = false; working_dirty = false; }
        else { init_edit_from_mission(&working, m, false, id); working_new = false; working_dirty = false; }
    }
    if (!working.player_count_dirty) {
        char pc_err[160] = "";
        if (ensure_game(pc_err, sizeof(pc_err))) {
            uint8_t pc = 0;
            if (rb_game_mission_player_count(&game, edit_module_mission(&working), &pc,
                                             pc_err, sizeof(pc_err)))
                working.player_count = pc;
        }
    }
    if (working.player_count != 1 && working.player_count != 4) working.player_count = 4;
    editor_row = 0;
    for (;;) {
        ui_begin();
        ui_text_box(26, 12, 640, 32, 23, GOLD, edit_title(&working));
        char sub[160];
        snprintf(sub, sizeof(sub), "ID %u%s  rank %u  field %u  time %us", working.id,
                 working.is_clone ? " (clone)" : "", (unsigned)working.rank,
                 (unsigned)working.field, working.time);
        ui_text_box(26, 44, 640, 22, 16, MUTED, sub);
        for (unsigned r = 0; r < ED_COUNT; ++r) {
            int y = 62 + (int)r * 22;
            ui_fill(24, y, 640, 21, r == editor_row ? SELECTED : PANEL);
            const char *rlabel = editor_field_label(r);
            if (r == ED_SURVIVAL) rlabel = editor_survival_label(&working);
            ui_text_box(34, y + 1, 370, 20, 15, TEXT, rlabel);
            char value[180] = "";
            if (r <= ED_CONTEXT) {
                const char *s = working.str[0][r];
                snprintf(value, sizeof(value), "%.34s%s", s, strlen(s) > 34 ? "..." : "");
                if (strcmp(working.str[1][r], s) || strcmp(working.str[2][r], s)) strncat(value, " [3 langs]", sizeof(value) - strlen(value) - 1);
            } else if (r == ED_TIME) snprintf(value, sizeof(value), "%u s", working.time);
            else if (r == ED_RANK) snprintf(value, sizeof(value), "%u", (unsigned)working.rank);
            else if (r == ED_FIELD) snprintf(value, sizeof(value), "%u  (%.20s)", working.field, edit_field_name(&working));
            else if (r == ED_PLAYERCOUNT) {
                snprintf(value, sizeof(value), "%s%s",
                         working.player_count == 1 ? "1 - Solo (empty NPC roster)" : "4 - 4-player / NPC party",
                         working.player_count_dirty ? " *" : "");
            }
            else if (r == ED_ENEMIES) {
                if (working.class_op_count) snprintf(value, sizeof(value), "%u class op(s) + stats", working.class_op_count);
                else snprintf(value, sizeof(value), "%s", working.enemy_dirty ? "edited" : "Cross to inspect");
            }
            else if (r == ED_SPAWNS) snprintf(value, sizeof(value), "Cross to edit/delete quest_flow");
            else if (r == ED_ENTRYPOINTS) {
                snprintf(value, sizeof(value), "%s", working.spawn_dirty ? "edited (8 entry points)" :
                         "Cross to edit StartVolumeName_str");
            }
            else if (r == ED_LINKSUPPORT) {
                if (working.lsd_dirty)
                    snprintf(value, sizeof(value), "D1 %s  D2 %s", working.lsd_custom[0] ? "custom" :
                             (working.lsd_device[0] ? "stock" : "none"),
                             working.lsd_custom[1] ? "custom" : (working.lsd_device[1] ? "stock" : "none"));
                else snprintf(value, sizeof(value), "Cross to choose / customise");
            }
            else if (r == ED_REWARDS) snprintf(value, sizeof(value), "%s", working.reward_dirty ? "edited" : "Cross to edit 32 slots");
            else if (r == ED_ICONS) {
                if (working.enemy_icon_dirty)
                    snprintf(value, sizeof(value), "%u card(s) selected", working.enemy_icon_count);
                else snprintf(value, sizeof(value), "Cross to preview/edit");
            }
            else if (r == ED_ENEMYDB) snprintf(value, sizeof(value), "%s", enemy_db_count() ? "Cross to browse" : "Cross to load");
            else if (r == ED_AUDIO) snprintf(value, sizeof(value), "%s", working.bgm_dirty ? "replaced (Cross edit)" : "Cross to replace/preview");
            else if (r == ED_SURVIVAL) {
                uint8_t sc, sf; uint16_t sids[7];
                survival_read(working.id, &working, &sc, sids, &sf);
                if (sc) {
                    char tbuf[64];
                    mission_title_by_id(sids[0], tbuf, sizeof(tbuf));
                    snprintf(value, sizeof(value), "%u phase(s)  P2 #%u %.12s", sc + 1, sids[0], tbuf);
                } else if (working.survival_dirty) snprintf(value, sizeof(value), "cleared / not linked");
                else snprintf(value, sizeof(value), "%s",
                              editor_survival_label(&working)[0] == 'S' ? "linked phase" : "Cross to create");
            }
            ui_text_box(400, y + 2, 255, 20, 14, ACCENT, value);
        }
        ui_map(working.field, 684, 96, 248);
        ui_text_box(684, 160, 250, 24, 16, TEXT, edit_field_name(&working));
        ui_text_box(684, 190, 250, 26, 16, ACCENT, working.is_clone ? "Custom clone (editable)" : "Mission draft (saved to data)");
        ui_text_box(684, 232, 250, 120, 15, MUTED,
                    "All string edits show three language bars. Enemy display names and cloned mission strings are written back with the 3-locale TOC repack on build.");
        ui_text_box(26, 476, 910, 20, 15, GOLD, "Up/Down row   Cross edit/open   Left/Right adjust   Start save draft   Circle back");
        char footer[360];
        snprintf(footer, sizeof(footer), "%s%s", working_dirty ? "UNSAVED  " : "", status);
        ui_text_box(26, 504, 910, 24, 15, TEXT, footer);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) editor_row = (editor_row + ED_COUNT - 1) % ED_COUNT;
        if (p & SCE_CTRL_DOWN) editor_row = (editor_row + 1) % ED_COUNT;
        if (p & SCE_CTRL_LEFT || p & SCE_CTRL_RIGHT) {
            int dir = (p & SCE_CTRL_RIGHT) ? 1 : -1;
            if (editor_row == ED_TIME) {
                int v = (int)working.time + (dir < 0 ? -30 : 30);
                if (v < 1) v = 5999;
                if (v > 5999) v = 1;
                working.time = (uint16_t)v; working.meta_dirty = 1; working.kst_dirty = 1; working_dirty = true;
            } else if (editor_row == ED_RANK) {
                int v = (int)working.rank + dir;
                if (v < 1) v = 15;
                if (v > 15) v = 1;
                working.rank = (uint8_t)v; working.meta_dirty = 1; working.kst_dirty = 1; working_dirty = true;
            } else if (editor_row == ED_FIELD) {
                int v = (int)working.field + dir;
                if (v < 1) v = 71;
                if (v > 71) v = 1;
                working.field = (uint8_t)v; working.meta_dirty = 1; working.enemy_dirty = 1; working.kst_dirty = 1; working_dirty = true;
            } else if (editor_row == ED_PLAYERCOUNT) {
                working.player_count = working.player_count == 1 ? 4 : 1;
                working.player_count_dirty = 1; working.kst_dirty = 1; working_dirty = true;
                snprintf(status, sizeof(status), "%s",
                         working.player_count == 1 ?
                         "Player count set to Solo (KST support roster emptied)." :
                         "Player count set to 4-player/NPC (roster enabled). Edit Field name if it still says Solo Mission.");
            }
        }
        if (p & SCE_CTRL_CROSS) {
            if (editor_row <= ED_CONTEXT) {
                int fi = (int)editor_row;
                char *vals[RB_LOCALES]; size_t caps[RB_LOCALES];
                for (int l = 0; l < RB_LOCALES; ++l) {
                    vals[l] = working.str[l][fi];
                    caps[l] = rb_string_caps[fi];
                }
                if (edit_three_bars(rb_string_names[fi], vals, caps, fi == ED_DESC)) {
                    working.kst_dirty = 1; working_dirty = true;
                }
            } else if (editor_row == ED_ENEMIES) open_enemy_screen();
            else if (editor_row == ED_SPAWNS) open_spawns_screen();
            else if (editor_row == ED_ENTRYPOINTS) open_entry_points_screen();
            else if (editor_row == ED_LINKSUPPORT) open_lsd_screen();
            else if (editor_row == ED_REWARDS) open_rewards_screen();
            else if (editor_row == ED_ICONS) open_icons_screen();
            else if (editor_row == ED_ENEMYDB) open_enemy_db_screen();
            else if (editor_row == ED_AUDIO) open_bgm_screen();
            else if (editor_row == ED_SURVIVAL) open_survival_screen();
        }
        if (p & SCE_CTRL_START) {
            if (!working_dirty && !working_new) { snprintf(status, sizeof(status), "No changes in this draft."); }
            else if (save_working_to_drafts()) {
                working_new = false; working_dirty = false;
                snprintf(status, sizeof(status), "Draft saved for mission %u.", working.id);
                rebuild_visible();
            }
        }
        if (p & SCE_CTRL_CIRCLE) {
            if (working_dirty) {
                if (!confirm_yesno("Discard unsaved changes to this mission draft?")) continue;
            }
            break;
        }
    }
}

static void draw_orders(void)
{
    ui_begin();
    ui_text_box(26, 10, 910, 32, 23, GOLD, "GOD EATER 2 RAGE BURST — Mission Order");
    ui_text_box(26, 46, 910, 22, 16, MUTED, "Step 1 / 3 — Select mission order");
    for (unsigned i = 0; i < ORDER_COUNT; ++i) {
        int y = 82 + (int)i * 46;
        ui_fill(28, y, 904, 40, i == order_sel ? SELECTED : PANEL);
        char name[96], count[48];
        snprintf(name, sizeof(name), "%u. %s", i + 1, order_defs[i].name);
        unsigned total = order_total(i);
        if (order_defs[i].custom) snprintf(count, sizeof(count), "%u draft%s", total, total == 1 ? "" : "s");
        else snprintf(count, sizeof(count), "%u missions", total);
        ui_text_box(44, y + 8, 620, 26, 20, TEXT, name);
        ui_text_box(760, y + 9, 160, 24, 17, ACCENT, count);
    }
    char foot[220];
    snprintf(foot, sizeof(foot),
             "Up/Down choose mission order   L/R variant: %s   Cross select rank   Circle exit",
             variant_names[variant_filter[order_sel]]);
    ui_text_box(26, 470, 910, 22, 16, GOLD, foot);
    ui_button(1, 360, 496, 22); ui_text_box(388, 499, 210, 20, 15, MUTED, "RANKS");
    ui_button(4, 590, 496, 22); ui_text(618, 500, 1.5f, MUTED, "BUILD");
    ui_button(0, 720, 496, 22); ui_text(748, 500, 1.5f, MUTED, "EXIT");
    ui_text_box(24, 522, 916, 20, 14, TEXT, status);
    ui_present();
}
static void draw_ranks(void)
{
    const OrderDef *def = &order_defs[order_sel];
    ui_begin();
    char title[160], head[200];
    snprintf(title, sizeof(title), "%s — Select Rank (%s)", def->name,
             variant_names[variant_filter[order_sel]]);
    ui_text_box(26, 10, 910, 32, 23, GOLD, title);
    const char *rhint = "Step 2 / 3 — L/R variant: ALL/FREE/STORY   Up/Down rank   Cross list missions   Circle back";
    if (order_defs[order_sel].type == 3 || order_defs[order_sel].type == 5)
        rhint = "Step 2 / 3 — L/R variant: ALL/FREE/STORY   Up/Down rank   Cross missions   Circle back   (grayed ranks: unavailable/RNG locked)";
    ui_text_box(26, 46, 910, 22, 16, MUTED, rhint);
    for (unsigned r = 0; r < def->rank_count; ++r) {
        unsigned rank = r + 1;
        int y = 72 + (int)r * 25;
        ui_fill(28, y, 904, 23, r == rank_sel ? SELECTED : PANEL);
        char buf[48], count[32];
        const char *label = rank_label(order_sel, rank, buf, sizeof(buf));
        unsigned n = order_rank_count(order_sel, rank);
        snprintf(count, sizeof(count), "%u", n);
        ui_text_box(42, y + 3, 700, 19, 17, n ? TEXT : DIM, label);
        ui_text_box(840, y + 3, 80, 19, 16, n ? ACCENT : DIM, count);
    }
    ui_button(4, 590, 484, 22); ui_text(618, 488, 1.5f, MUTED, "BUILD");
    ui_button(0, 720, 484, 22); ui_text(748, 488, 1.5f, MUTED, "BACK");
    char foot[200];
    snprintf(head, sizeof(head), "%.199s", status);
    snprintf(foot, sizeof(foot), "Up/Down rank   Cross missions   Select/Start build   Circle back");
    ui_text_box(24, 462, 916, 18, 13, GOLD, foot);
    ui_text_box(24, 514, 916, 20, 14, TEXT, head);
    ui_present();
}
static void draw_browser(void)
{
    const OrderDef *def = &order_defs[order_sel];
    ui_begin();
    char rl[48], head[220];
    const char *rank = rank_label(order_sel, rank_sel + 1, rl, sizeof(rl));
    snprintf(head, sizeof(head), "%s  >  %s   %u missions   Drafts: %u   [%s]",
             def->name, rank, visible_count, edit_count,
             def->custom ? "CUSTOM" : variant_names[variant_filter[order_sel]]);
    ui_text_box(26, 10, 910, 30, 22, GOLD, head);
    ui_text_box(26, 42, 910, 20, 15, MUTED,
                def->custom ? "Step 3 / 3 — Cross open   Triangle delete draft   Square briefing   Select/Start build   Circle back"
                            : "Step 3 / 3 — Cross open   Triangle clone/delete draft   Square briefing   L/R variant   Select/Start build   Circle back");
    if (!visible_count) {
        ui_fill(28, 160, 904, 100, PANEL);
        ui_text_box(60, 190, 840, 40, 20, MUTED, def->custom ? "No custom drafts yet. Go back and clone a stock mission with Triangle." : "No missions in this rank.");
    }
    for (unsigned r = 0; r < 10 && browser_scroll + r < visible_count; ++r) {
        unsigned idx = browser_scroll + r;
        const RcMission *m = rc_find(&catalog, (uint16_t)visible_ids[idx]);
        int y = 72 + (int)r * 36;
        ui_fill(24, y, 572, 32, idx == selected ? SELECTED : PANEL);
        char line[220];
        bool clone = is_clone_id((uint16_t)visible_ids[idx]);
        RbEdit *ee = find_edit((uint16_t)visible_ids[idx]);
        const char *title = ee ? edit_title(ee) : m ? m->str[0][0] : "?";
        unsigned rank = ee ? ee->rank : m ? m->rank : 0;
        unsigned field = ee ? ee->field : m ? m->field : 0;
        snprintf(line, sizeof(line), "%c %-5u R%-2u F%-2u  %.52s", clone ? '*' : ' ', visible_ids[idx],
                 rank, field, title);
        ui_text_box(34, y + 6, 556, 24, 18, TEXT, line);
    }
    /* Details panel — one wallpaper banner per highlighted mission */
    const RcMission *selm = visible_count ? rc_find(&catalog, (uint16_t)visible_ids[selected]) : NULL;
    RbEdit *sele = visible_count ? find_edit((uint16_t)visible_ids[selected]) : NULL;
    if (sele || selm) {
        const char *title = sele ? edit_title(sele) : selm->str[0][0];
        unsigned field = sele ? sele->field : selm->field;
        const char *fname = sele ? edit_field_name(sele) : selm->str[0][2];
        const char *obj = sele ? sele->str[0][ED_OBJECTIVE] : selm->str[0][3];
        const char *desc = sele ? sele->str[0][ED_DESC] : selm->str[0][1];
        ui_text_box(610, 72, 326, 28, 20, TEXT, title);
        ui_map(field, 610, 104, 320);
        ui_text_box(610, 190, 326, 22, 17, ACCENT, fname);
        ui_text_box(610, 216, 326, 22, 16, GOLD, obj);
        ui_text_box_scroll(610, 244, 326, 96, 15, MUTED, desc, 0);
        unsigned n_icons = 0;
        uint16_t icons[5] = {0};
        if (sele && sele->enemy_icon_dirty) {
            n_icons = sele->enemy_icon_count > 5 ? 5 : sele->enemy_icon_count;
            for (unsigned i = 0; i < n_icons; ++i) icons[i] = sele->enemy_icons[i];
        } else if (sele && sele->is_clone) {
            const RcMission *base = rc_find(&catalog, sele->donor);
            if (base) {
                n_icons = base->icon_count > 5 ? 5 : base->icon_count;
                for (unsigned i = 0; i < n_icons; ++i) icons[i] = base->icons[i];
            }
        } else if (selm) {
            n_icons = selm->icon_count > 5 ? 5 : selm->icon_count;
            for (unsigned i = 0; i < n_icons; ++i) icons[i] = selm->icons[i];
        }
        char ehead[64];
        snprintf(ehead, sizeof(ehead), "Expected enemies (%u Aragami card%s):",
                 n_icons, n_icons == 1 ? "" : "s");
        ui_text_box(610, 350, 326, 22, 16, ACCENT, ehead);
        if (!n_icons) ui_text_box(610, 378, 326, 24, 14, MUTED, "No expected enemy icons");
        for (unsigned i = 0; i < n_icons && i < 5; ++i) {
            int x = 610 + (int)i * 64;
            ui_fill(x - 1, 373, 60, 30, PANEL);
            ui_icon(icons[i], x, 374, 58, 27);
            char chip[24];
            snprintf(chip, sizeof(chip), "#%u", icons[i]);
            ui_text_box(x, 404, 58, 16, 12, GOLD, chip);
        }
        uint8_t surv_cnt = 0, surv_flag = 0; uint16_t surv_ids[7];
        survival_read((uint16_t)visible_ids[selected], sele, &surv_cnt, surv_ids, &surv_flag);
        if (surv_cnt) {
            char surv_line[220] = "";
            size_t at = 0;
            at += (size_t)snprintf(surv_line + at, sizeof(surv_line) - at,
                                   "Survival chain: P1 #%u", visible_ids[selected]);
            for (unsigned i = 0; i < surv_cnt && at + 10 < sizeof(surv_line); ++i)
                at += (size_t)snprintf(surv_line + at, sizeof(surv_line) - at,
                                       " > P%u #%u", i + 2, surv_ids[i]);
            ui_text_box(610, 432, 326, 44, 13, GOLD, surv_line);
        } else if (sele == NULL && surv_flag != 0) {
            ui_text_box(610, 432, 326, 40, 13, MUTED, "Survival phase row (linked to a chain)");
        }
    }
    ui_button(1, 34, 496, 22); ui_text(62, 500, 1.5f, MUTED, "OPEN");
    ui_button(2, 168, 496, 22); ui_text(196, 500, 1.5f, MUTED, def->custom ? "DELETE" : "CLONE");
    ui_button(3, 302, 496, 22); ui_text(330, 500, 1.5f, MUTED, "BRIEF");
    ui_button(4, 436, 496, 22); ui_text(464, 500, 1.5f, MUTED, "BUILD");
    ui_button(0, 570, 496, 22); ui_text(598, 500, 1.5f, MUTED, "BACK");
    ui_text_box(24, 522, 916, 20, 14, TEXT, status);
    ui_present();
}

static void open_briefing(uint16_t id)
{
    const RcMission *m = rc_find(&catalog, id);
    RbEdit *e = find_edit(id);
    unsigned scroll = 0;
    for (;;) {
        ui_begin();
        const char *title = e ? edit_title(e) : m ? m->str[0][0] : "?";
        unsigned field = e ? e->field : m ? m->field : 0;
        ui_text_box(28, 14, 900, 32, 24, GOLD, title);
        ui_map(field, 28, 56, 300);
        const char *fname = e ? edit_field_name(e) : m ? m->str[0][2] : "";
        ui_text_box(344, 58, 580, 24, 19, ACCENT, fname);
        for (int l = 0; l < RB_LOCALES; ++l) {
            int y = 132 + l * 132;
            ui_fill(24, y, 912, 124, PANEL);
            char lab[24]; snprintf(lab, sizeof(lab), "Lang %d:", l + 1);
            ui_text_box(34, y + 4, 110, 22, 17, GOLD, lab);
            const char *s = e ? e->str[l][ED_DESC] : m ? m->str[l][1] : "";
            ui_text_box_scroll(150, y + 6, 774, 114, 17, TEXT, s, scroll);
        }
        ui_text_box(28, 512, 900, 22, 16, GOLD, "Up/Down scroll briefing   Circle back");
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (scroll) --scroll; }
        if (p & SCE_CTRL_DOWN) ++scroll;
        if (p & SCE_CTRL_CIRCLE) return;
    }
}

static bool copy_override_file(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    if (!in) return false;
    bool ok = !fseek(in, 0, SEEK_END);
    long size = ok ? ftell(in) : -1;
    /* Bundled missionorder is small. Bound allocations before staging. */
    uint8_t *data = size > 0 && size <= 4 * 1024 * 1024 ? malloc((size_t)size) : NULL;
    rewind(in);
    ok = data && fread(data, 1, (size_t)size, in) == (size_t)size;
    if (fclose(in)) ok = false;
    if (ok) ok = storage_write(dst, data, (size_t)size);
    free(data);
    return ok;
}
static bool install_executable_patches(void)
{
    const char *src = DATA_DIR "/missionorder.self";
    FILE *probe = fopen(src, "rb");
    if (!probe) return true; /* optional: only present when packaged */
    fclose(probe);
    sceIoMkdir("ux0:rePatch", 0777);
    sceIoMkdir("ux0:rePatch/PCSE00789", 0777);
    sceIoMkdir("ux0:rePatch/PCSE00789/bin", 0777);
    /* Authority first, executable last. Each file is staged and verified;
     * resource and executable publication are NOT one cross-file transaction. */
    bool ok = copy_override_file(DATA_DIR "/self_auth.bin", "ux0:rePatch/PCSE00789/self_auth.bin") &&
              copy_override_file(DATA_DIR "/self_auth.bin", "ux0:rePatch/PCSE00789/bin/self_auth.bin") &&
              copy_override_file(src, "ux0:rePatch/PCSE00789/bin/missionorder.self");
    log_write("Executable override install %s", ok ? "OK" : "FAILED");
    return ok;
}
typedef struct {
    volatile int done;
    volatile int cancel;
    volatile int ok;
    volatile int cancellable;
    volatile int lock;
    volatile unsigned current;
    volatile unsigned total;
    char phase[180];
    char message[280];
    uint64_t start_us;
    uint64_t end_us;
    unsigned draft_count;
} BuildJob;
static BuildJob build_job;

static void build_job_lock(BuildJob *job)
{
    while (__sync_lock_test_and_set(&job->lock, 1)) sceKernelDelayThread(1000);
}
static void build_job_unlock(BuildJob *job)
{
    __sync_synchronize();
    __sync_lock_release(&job->lock);
}

static void build_progress_callback(void *user, const char *phase, unsigned current,
                                    unsigned total, bool cancellable)
{
    BuildJob *job = user;
    if (!job) return;
    build_job_lock(job);
    snprintf(job->phase, sizeof(job->phase), "%s", phase ? phase : "");
    job->current = current;
    job->total = total;
    job->cancellable = cancellable ? 1 : 0;
    build_job_unlock(job);
}

static int build_thread_entry(SceSize args, void *argp)
{
    (void)args; (void)argp;
    BuildJob *job = &build_job;
    RbBuildHooks hooks;
    memset(&hooks, 0, sizeof(hooks));
    hooks.progress = build_progress_callback;
    hooks.user = job;
    hooks.cancel = &job->cancel;
    char msg[260] = "";
    bool ok = rb_game_build_ex(&game, edits, edit_count, &hooks, msg, sizeof(msg));
    build_job_lock(job);
    snprintf(job->message, sizeof(job->message), "%s", msg);
    job->end_us = (uint64_t)sceKernelGetSystemTimeWide();
    job->ok = ok ? 1 : 0;
    build_job_unlock(job);
    __sync_synchronize();
    job->done = 1;
    return 0;
}

static void do_build(void)
{
    if (!project_writable) { snprintf(status, sizeof(status), "Project recovery required before building; existing output kept."); return; }
    if (!edit_count && !confirm_yesno("No drafts remain. Restore stock patch.rdp and system_update.res in rePatch?")) return;
    char err[220] = "";
    if (!ensure_game(err, sizeof(err))) { snprintf(status, sizeof(status), "%s", err); return; }
    /* The worker thread must never repaint the loading overlay; the main
     * thread owns the build progress screen and all GL state. */
    rb_game_set_load_progress(NULL, NULL);
    enemy_db_set_progress(NULL, NULL);
    memset(&build_job, 0, sizeof(build_job));
    build_job.total = 1;
    build_job.cancellable = 1;
    build_job.draft_count = edit_count;
    build_job.start_us = (uint64_t)sceKernelGetSystemTimeWide();
    snprintf(build_job.phase, sizeof(build_job.phase), "Starting build of %u saved draft(s)...", edit_count);
    SceUID thid = sceKernelCreateThread("ge2rb_build", build_thread_entry, 0x10000100,
                                        1024 * 1024, 0, 0, NULL);
    bool ok = false;
    if (thid >= 0 && sceKernelStartThread(thid, 0, NULL) >= 0) {
        for (;;) {
            uint64_t now = (uint64_t)sceKernelGetSystemTimeWide();
            unsigned elapsed = (unsigned)((now - build_job.start_us) / 1000000ull);
            char phase_copy[180];
            build_job_lock(&build_job);
            snprintf(phase_copy, sizeof(phase_copy), "%s", build_job.phase);
            unsigned bcur = build_job.current, btot = build_job.total;
            bool bcancel = build_job.cancellable != 0;
            build_job_unlock(&build_job);
            ui_compile_progress(phase_copy, bcur, btot, elapsed, bcancel);
            if (build_job.done) break;
            uint32_t p = poll_pressed();
            if (bcancel && (p & SCE_CTRL_CIRCLE)) {
                build_job.cancel = 1;
                build_job_lock(&build_job);
                snprintf(build_job.phase, sizeof(build_job.phase),
                         "Cancelling after the current resource step...");
                build_job_unlock(&build_job);
            }
            sceKernelDelayThread(16000);
        }
        int stat = 0;
        sceKernelWaitThreadEnd(thid, &stat, NULL);
        sceKernelDeleteThread(thid);
        ok = build_job.ok != 0;
    } else {
        if (thid >= 0) sceKernelDeleteThread(thid);
        snprintf(build_job.phase, sizeof(build_job.phase), "Building saved mission drafts...");
        ui_compile_progress(build_job.phase, 0, 1, 0, true);
        char msg[260] = "";
        ok = rb_game_build(&game, edits, edit_count, msg, sizeof(msg));
        snprintf(build_job.message, sizeof(build_job.message), "%s", msg);
        build_job.end_us = (uint64_t)sceKernelGetSystemTimeWide();
        build_job.ok = ok ? 1 : 0;
    }
    rb_game_set_load_progress(loading_overlay_cb, NULL);
    enemy_db_set_progress(loading_overlay_cb, NULL);
    if (ok && edit_count && !install_executable_patches()) {
        ok = false;
        snprintf(build_job.message, sizeof(build_job.message), "Resources built, but executable override installation failed. See log; retry Build.");
    }
    unsigned elapsed = (unsigned)((build_job.end_us > build_job.start_us ?
                                   build_job.end_us - build_job.start_us : 0) / 1000000ull);
    snprintf(status, sizeof(status), "%s", build_job.message);
    log_write("Build %s in %us: %s", ok ? "OK" : "FAILED", elapsed, build_job.message);
    /* Drop every cached glyph and re-upload the full font atlas after the
     * long build loop so no stale atlas cell or GL state can garble labels. */
    ui_reset_cache();
    for (;;) {
        ui_begin();
        ui_text_box(70, 122, 820, 46, 27, ok ? ACCENT : GOLD,
                    ok ? "Build completed" : (build_job.cancel ? "Build cancelled" : "Build failed"));
        ui_text_box(70, 190, 820, 76, 20, TEXT, build_job.message);
        char info[200];
        snprintf(info, sizeof(info), "Drafts processed: %u    Elapsed: %um %02us",
                 build_job.draft_count, elapsed / 60, elapsed % 60);
        ui_text_box(70, 284, 820, 30, 19, MUTED, info);
        ui_text_box(70, 338, 820, 56, 17, MUTED,
                    ok ? "Patched resources are in ux0:rePatch/PCSE00789. Restart the game to load them."
                       : "See the log and any rePatch .prev backups before retrying. Do not launch incomplete output.");
        ui_text_box(70, 452, 820, 28, 18, GOLD, "Cross / Circle: return to editor");
        ui_present();
        uint32_t p = poll_pressed();
        if (p & (SCE_CTRL_CROSS | SCE_CTRL_CIRCLE)) break;
        sceKernelDelayThread(16000);
    }
}

static bool remove_clone_draft(uint16_t id)
{
    RbEdit *e = find_edit(id);
    if (!e || !e->is_clone) return false;
    RbEdit *previous = malloc(sizeof(*previous));
    if (!previous) { snprintf(status, sizeof(status), "Cannot stage deletion; draft kept."); return false; }
    *previous = *e;
    unsigned idx = (unsigned)(e - edits);
    memmove(edits + idx, edits + idx + 1, (edit_count - idx - 1) * sizeof(*edits));
    --edit_count;
    bool saved = save_project();
    if (!saved) {
        memmove(edits + idx + 1, edits + idx, (edit_count - idx) * sizeof(*edits));
        edits[idx] = *previous;
        ++edit_count;
    } else rebuild_visible();
    free(previous);
    return saved;
}
static void delete_clone_draft(uint16_t id)
{
    char msg[180];
    snprintf(msg, sizeof(msg), "Delete custom draft %u? Build afterward to update rePatch.", id);
    if (!confirm_yesno(msg)) return;
    if (remove_clone_draft(id))
        snprintf(status, sizeof(status), "Deleted custom draft %u. Build to update deployed missions.", id);
}
int main(void)
{
    memset(&catalog, 0, sizeof(catalog));
    memset(&game, 0, sizeof(game));
    sceIoMkdir(DATA_DIR, 0777);
    int logging = log_open(DATA_DIR);
    log_write("GE2RB Mission Editor %s starting; logging=%d", BUILD_VERSION, logging);
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    log_write("Initializing vitaGL 960x544");
    int fallback = vglInitExtended(2 * 1024 * 1024, 960, 544, 8 * 1024 * 1024, SCE_GXM_MULTISAMPLE_NONE);
    log_write("vitaGL initialized; resolution fallback=%d", fallback);
    vglWaitVblankStart(GL_TRUE);
    edits = calloc(RB_MAX_EDITS, sizeof(RbEdit));
    if (!edits) { log_error("Out of memory for drafts"); sceKernelExitProcess(0); return 0; }
    game_data_mount(status, sizeof(status));
    if (!rc_load(&catalog)) {
        snprintf(status, sizeof(status), "Missing data/catalog.vcat in " DATA_DIR);
    } else {
        load_project();
    }
    main_thread_id = sceKernelGetThreadId();
    ui_init();
    rb_game_set_load_progress(loading_overlay_cb, NULL);
    enemy_db_set_progress(loading_overlay_cb, NULL);
    ui_loading("Loading read-only catalog, maps and enemy icons...", 0, 1);
    picture_loaded = ui_load_maps(DATA_DIR "/maps.vmap");
    controls_ready = ui_load_controls(DATA_DIR "/controls.vbtn");
    icons_loaded = ui_load_icons(DATA_DIR "/icons.vdb");
    if (!picture_loaded) snprintf(status, sizeof(status), "Map atlas missing: copy data/maps.vmap to " DATA_DIR);
    else if (!icons_loaded) snprintf(status, sizeof(status), "Enemy icon atlas missing: copy data/icons.vdb to " DATA_DIR);
    bgm_load();
    screen = SCREEN_ORDERS;
    rebuild_visible();
    while (!done) {
        if (catalog.count) {
            if (screen == SCREEN_ORDERS) draw_orders();
            else if (screen == SCREEN_RANKS) draw_ranks();
            else draw_browser();
        } else {
            ui_begin();
            ui_text_box(40, 120, 880, 40, 26, GOLD, "GE2RB Mission Editor");
            ui_text_box(40, 190, 880, 80, 20, TEXT, status);
            ui_text_box(40, 300, 880, 80, 18, MUTED,
                        "Copy data/catalog.vcat, maps.vmap, controls.vbtn, enemies.vdb, icons.vdb and resources.vdb to " DATA_DIR);
            ui_present();
        }
        uint32_t p = poll_pressed();
        if (!catalog.count) { if (p & SCE_CTRL_CIRCLE) done = true; continue; }
        if (screen == SCREEN_ORDERS) {
            if (p & SCE_CTRL_UP) { if (order_sel) --order_sel; else order_sel = ORDER_COUNT - 1; }
            if (p & SCE_CTRL_DOWN) { order_sel = (order_sel + 1) % ORDER_COUNT; }
            if (p & SCE_CTRL_LTRIGGER) cycle_variant(-1);
            if (p & SCE_CTRL_RTRIGGER) cycle_variant(1);
            if (p & SCE_CTRL_CROSS) { rank_sel = 0; screen = SCREEN_RANKS; }
            if (p & (SCE_CTRL_START | SCE_CTRL_SELECT)) do_build();
            if (p & SCE_CTRL_CIRCLE) {
                if (confirm_yesno("Exit GE2RB Mission Editor? Saved drafts remain in data.")) done = true;
            }
        } else if (screen == SCREEN_RANKS) {
            unsigned max_rank = order_defs[order_sel].rank_count;
            if (p & SCE_CTRL_UP) { if (rank_sel) --rank_sel; else rank_sel = max_rank - 1; }
            if (p & SCE_CTRL_DOWN) { rank_sel = (rank_sel + 1) % max_rank; }
            if (p & SCE_CTRL_LTRIGGER) cycle_variant(-1);
            if (p & SCE_CTRL_RTRIGGER) cycle_variant(1);
            if (p & SCE_CTRL_CROSS) {
                selected = 0; browser_scroll = 0; rebuild_visible(); screen = SCREEN_MISSIONS;
            }
            if (p & (SCE_CTRL_START | SCE_CTRL_SELECT)) do_build();
            if (p & SCE_CTRL_CIRCLE) screen = SCREEN_ORDERS;
        } else {
            if (p & SCE_CTRL_UP) { if (selected) --selected; rebuild_visible(); }
            if (p & SCE_CTRL_DOWN) { if (selected + 1 < visible_count) ++selected; rebuild_visible(); }
            if (p & SCE_CTRL_LTRIGGER) cycle_variant(-1);
            if (p & SCE_CTRL_RTRIGGER) cycle_variant(1);
            if (visible_count) {
                uint16_t id = (uint16_t)visible_ids[selected];
                if (p & SCE_CTRL_CROSS) open_editor(id, false);
                if (p & SCE_CTRL_TRIANGLE) {
                    if (order_defs[order_sel].custom || is_clone_id(id)) delete_clone_draft(id);
                    else open_editor(id, true);
                }
                if (p & SCE_CTRL_SQUARE) open_briefing(id);
            }
            if (p & (SCE_CTRL_START | SCE_CTRL_SELECT)) do_build();
            if (p & SCE_CTRL_CIRCLE) screen = SCREEN_RANKS;
        }
    }
    audio_end();
    /* Saves are explicit transactions (including successful migrations).
     * Shutdown must not overwrite a project skipped during initialization. */
    rb_game_close(&game);
    rc_close(&catalog);
    ui_shutdown();
    log_close();
    sceKernelExitProcess(0);
    return 0;
}
