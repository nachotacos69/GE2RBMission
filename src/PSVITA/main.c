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

#include <psp2/ctrl.h>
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
#include <unistd.h>
#include <errno.h>

#define BUILD_VERSION "00.05"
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
static uint32_t input_prev;
static bool picture_loaded;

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
enum { SCREEN_ORDERS, SCREEN_RANKS, SCREEN_MISSIONS };
static unsigned screen, order_sel, rank_sel;
static unsigned visible_ids[1024], visible_count, selected;
static unsigned browser_scroll;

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
       ED_TIME, ED_RANK, ED_FIELD, ED_ENEMIES, ED_SPAWNS, ED_ENEMYDB, ED_AUDIO, ED_COUNT };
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
    input_prev = held;
    return pressed;
}
static RbEdit *find_edit(uint16_t id);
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
static unsigned order_rank_count(unsigned order, unsigned rank)
{
    const OrderDef *def = &order_defs[order];
    if (def->custom) {
        unsigned count = 0;
        for (unsigned e = 0; e < edit_count; ++e) if (edits[e].is_clone) ++count;
        return count;
    }
    unsigned count = 0;
    for (unsigned i = 0; i < catalog.count; ++i) {
        const RcMission *m = catalog.items + i;
        if (m->id >= 10000 && m->id < 20000) continue; /* hidden from Mission Order */
        if (m->type != def->type || m->category != rank) continue;
        ++count;
    }
    if (!def->custom && def->type == 2 && rank == 7) {
        for (unsigned e = 0; e < edit_count; ++e) if (edits[e].is_clone) ++count;
    }
    return count;
}
static unsigned order_total(unsigned order)
{
    unsigned total = 0;
    for (unsigned r = 1; r <= order_defs[order].rank_count; ++r) total += order_rank_count(order, r);
    return total;
}
static const char *mission_title(unsigned index)
{
    const RcMission *m = rc_find(&catalog, (uint16_t)visible_ids[index]);
    const RbEdit *e = find_edit((uint16_t)visible_ids[index]);
    return e ? e->str[0][0] : m ? m->str[0][0] : "?";
}
static void rebuild_visible(void)
{
    visible_count = 0;
    const OrderDef *def = &order_defs[order_sel];
    if (def->custom) {
        for (unsigned e = 0; e < edit_count && visible_count < 1024; ++e)
            if (edits[e].is_clone) visible_ids[visible_count++] = edits[e].id;
    } else {
        unsigned rank = rank_sel + 1;
        for (unsigned i = 0; i < catalog.count && visible_count < 1024; ++i) {
            const RcMission *m = catalog.items + i;
            if (m->id >= 10000 && m->id < 20000) continue;
            if (m->type != def->type || m->category != rank) continue;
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
static void init_edit_from_mission(RbEdit *e, const RcMission *m, bool clone, uint16_t new_id)
{
    memset(e, 0, sizeof(*e));
    e->id = clone ? new_id : m->id;
    e->donor = clone ? m->id : 0;
    e->is_clone = clone ? 1 : 0;
    e->kst_dirty = clone ? 1 : 0;
    e->time = m->time; e->type = m->type; e->variant = m->variant;
    e->rank = m->rank; e->field = m->field;
    e->reserved[0] = m->category;
    for (int l = 0; l < RB_LOCALES; ++l)
        for (int k = 0; k < RB_STR_FIELDS; ++k)
            snprintf(e->str[l][k], rb_string_caps[k], "%s", m->str[l][k]);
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
} RbEdit02;
static bool save_project(void)
{
    size_t total = 16 + (size_t)edit_count * sizeof(RbEdit);
    uint8_t *buf = calloc(1, total);
    if (!buf) return false;
    memcpy(buf, "GE2RBD03", 8);
    buf[8] = 1;
    buf[12] = (uint8_t)edit_count; buf[13] = (uint8_t)(edit_count >> 8);
    buf[14] = (uint8_t)(edit_count >> 16); buf[15] = (uint8_t)(edit_count >> 24);
    if (edit_count) memcpy(buf + 16, edits, (size_t)edit_count * sizeof(RbEdit));
    bool ok = storage_write(DATA_DIR "/project.bin", buf, total);
    free(buf);
    return ok;
}
static void load_project(void)
{
    FILE *f = fopen(DATA_DIR "/project.bin", "rb");
    if (!f) return;
    if (fseek(f, 0, SEEK_END)) { fclose(f); return; }
    long sz = ftell(f); rewind(f);
    uint8_t hdr[16];
    if (sz < 16 || fread(hdr, 1, 16, f) != 16) { fclose(f); return; }
    bool old_format = !memcmp(hdr, "GE2RBD02", 8);
    bool new_format = !memcmp(hdr, "GE2RBD03", 8);
    if (!old_format && !new_format) { fclose(f); return; }
    unsigned count = hdr[12] | (unsigned)hdr[13] << 8 | (unsigned)hdr[14] << 16 | (unsigned)hdr[15] << 24;
    if (count > RB_MAX_EDITS) { fclose(f); return; }
    if (new_format) {
        if (sz != (long)(16 + (size_t)count * sizeof(RbEdit))) { fclose(f); return; }
        if (count && fread(edits, sizeof(RbEdit), count, f) != count) { fclose(f); return; }
    } else {
        if (sz != (long)(16 + (size_t)count * sizeof(RbEdit02))) { fclose(f); return; }
        RbEdit02 *old = calloc(count ? count : 1, sizeof(*old));
        if (!old) { fclose(f); return; }
        if (count && fread(old, sizeof(RbEdit02), count, f) != count) { free(old); fclose(f); return; }
        for (unsigned i = 0; i < count; ++i) {
            memset(&edits[i], 0, sizeof(edits[i]));
            edits[i].id = old[i].id; edits[i].donor = old[i].donor;
            edits[i].is_clone = old[i].is_clone; edits[i].kst_dirty = old[i].kst_dirty;
            edits[i].meta_dirty = old[i].meta_dirty; edits[i].enemy_dirty = old[i].enemy_dirty;
            edits[i].time = old[i].time;
            edits[i].type = old[i].type; edits[i].variant = old[i].variant;
            edits[i].rank = old[i].rank; edits[i].field = old[i].field;
            edits[i].enemy_count = old[i].enemy_count;
            edits[i].override_count = old[i].override_count;
            memcpy(edits[i].str, old[i].str, sizeof(edits[i].str));
            memcpy(edits[i].enemy, old[i].enemy, sizeof(edits[i].enemy));
            memcpy(edits[i].overrides, old[i].overrides, sizeof(edits[i].overrides));
        }
        free(old);
        log_write("Migrated %u drafts from project format 02 to 03", count);
    }
    fclose(f);
    edit_count = count;
    bool migrated = old_format;
    for (unsigned i = 0; i < edit_count; ++i) {
        edits[i].str[0][0][RB_MAX_STR - 1] = 0;
        for (int l = 0; l < RB_LOCALES; ++l)
            for (int k = 0; k < RB_STR_FIELDS; ++k)
                edits[i].str[l][k][rb_string_caps[k] - 1] = 0;
        for (int r = 0; r < RB_MAX_ENEMIES; ++r)
            for (int l = 0; l < RB_LOCALES; ++l) edits[i].enemy[r][l][63] = 0;
        if (edits[i].enemy_count > RB_MAX_ENEMIES) edits[i].enemy_count = 0;
        if (edits[i].override_count > RB_MAX_OVERRIDES) edits[i].override_count = 0;
        for (int oi = 0; oi < edits[i].override_count; ++oi) {
            RbOverride *ov = &edits[i].overrides[oi];
            if (ov->table >= RB_TABLE_COUNT || ov->size == 0 || ov->size > RB_OVERRIDE_BYTES) { ov->size = 0; }
        }
        if (edits[i].class_op_count > RB_MAX_CLASS_OPS) edits[i].class_op_count = 0;
        for (int ci = 0; ci < edits[i].class_op_count; ++ci) {
            RbClassOp *op = &edits[i].class_ops[ci];
            if (op->action > 2 || op->target > 9) op->action = 0;
        }
        edits[i].bgm_dirty = edits[i].bgm_dirty ? 1 : 0;
        if (!edits[i].reserved[0] && !edits[i].is_clone) {
            const RcMission *cm = rc_find(&catalog, edits[i].id);
            if (cm) edits[i].reserved[0] = cm->category;
        }
        if (edits[i].is_clone && edits[i].id >= 10000 && edits[i].id < 20000) {
            uint16_t moved = 0;
            if (choose_clone_id_excluding(edits[i].donor, edits[i].id, &moved)) {
                log_write("Migrated hidden clone ID %u to %u", edits[i].id, moved);
                edits[i].id = moved;
                migrated = true;
            }
        }
    }
    if (migrated) save_project();
    log_write("Loaded %u saved mission drafts", edit_count);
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
static bool choose_clone_id_excluding(uint16_t donor, uint16_t skip_id, uint16_t *out)
{
    (void)donor;
    uint16_t max_id = 0;
    for (unsigned i = 0; i < catalog.count; ++i) if (catalog.items[i].id > max_id) max_id = catalog.items[i].id;
    /* Mission Order ignores IDs 10000..19999 and accepts 30000..39999 for
     * non-type-2 missions; stay inside the stock KST bitmap max ID. */
    for (unsigned cand = 30000; cand <= max_id && cand <= 65535; ++cand) {
        if (rc_find(&catalog, (uint16_t)cand)) continue;
        RbEdit *existing = find_edit((uint16_t)cand);
        if (existing && (uint16_t)cand != skip_id) continue;
        *out = (uint16_t)cand;
        return true;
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
    case ED_ENEMIES: return "Enemies / stats / localized names";
    case ED_SPAWNS: return "Spawns (quest_flow.tr2)";
    case ED_ENEMYDB: return "Enemy database";
    case ED_AUDIO: return "Mission BGM slots / preview";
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
            snprintf(line, sizeof(line), "Slot %d   ID %u   %s", i + 1, slots[i],
                     b ? (b->name[0] ? b->name : b->label) : "Invalid track ID");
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
                    snprintf(line, sizeof(line), "%3u  %-30s  %s", idx, b ? (b->name[0] ? b->name : b->label) : "?",
                             b ? b->path : "");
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
    if (!rb_game_encounter_load(&game, mission_id, enc, err, errcap)) return false;
    rb_game_encounter_apply_view(enc, edit);
    return true;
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
static void open_enemy_db_screen(void)
{
    if (!enemy_db_load()) { snprintf(status, sizeof(status), "Missing data/enemies.vdb"); return; }
    unsigned total = enemy_db_count(), sel = 0, scroll = 0;
    for (;;) {
        ui_begin();
        ui_text_box(28, 14, 900, 30, 23, GOLD, "Enemy database — donor classes");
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
            char line[240];
            snprintf(line, sizeof(line), "D%-5u C%d  %-22s  %-16s HP %u  lim %u  fam %u  field %u",
                     e->donor, e->class_id, e->display, e->model, e->hp[0], e->limit, e->family, e->field);
            ui_text_box(34, y + 7, 894, 24, 16, TEXT, line);
        }
        if (total) {
            const RbEnemyRecord *e = enemy_db_at(sel);
            char detail[260];
            snprintf(detail, sizeof(detail), "Internal %s | HP %u/%u/%u/%u | genus %u | behavior %s",
                     e->behavior, e->hp[0], e->hp[1], e->hp[2], e->hp[3], e->genus, e->behavior);
            ui_text_box(28, 462, 900, 22, 15, ACCENT, detail);
        }
        ui_text_box(28, 494, 900, 24, 16, GOLD, "Up/Down browse   L/R jump 50   Circle back");
        ui_text_box(28, 518, 900, 20, 14, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; }
        if (p & SCE_CTRL_DOWN) { if (sel + 1 < total) ++sel; }
        if (p & SCE_CTRL_LEFT) sel = sel > 50 ? sel - 50 : 0;
        if (p & SCE_CTRL_RIGHT) { sel += 50; if (sel >= total) sel = total ? total - 1 : 0; }
        if (p & SCE_CTRL_CIRCLE) return;
    }
}

static int open_enemy_db_pick(void)
{
    if (!enemy_db_load()) { snprintf(status, sizeof(status), "Missing data/enemies.vdb"); return -1; }
    unsigned total = enemy_db_count(), sel = 0, scroll = 0;
    if (!total) { snprintf(status, sizeof(status), "Enemy database is empty."); return -1; }
    for (;;) {
        ui_begin();
        ui_text_box(28, 12, 900, 30, 22, GOLD, "Enemy database — choose replacement class");
        ui_text_box(28, 42, 900, 22, 15, MUTED, "The selected donor class replaces the target class behavior, tables, model and Smi resources.");
        unsigned page = 10;
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + page) scroll = sel - page + 1;
        for (unsigned r = 0; r < page && scroll + r < total; ++r) {
            const RbEnemyRecord *e = enemy_db_at(scroll + r);
            if (!e) continue;
            int y = 72 + (int)r * 36;
            ui_fill(24, y, 912, 32, scroll + r == sel ? SELECTED : PANEL);
            char line[240];
            snprintf(line, sizeof(line), "D%-5u C%-2u %-22s  %-16s  HP %-7u fam %-3u field %u",
                     e->donor, e->class_id, e->display, e->model, e->hp[0], e->family, e->field);
            ui_text_box(34, y + 6, 894, 22, 16, TEXT, line);
        }
        const RbEnemyRecord *e = enemy_db_at(sel);
        if (e) {
            char detail[240];
            snprintf(detail, sizeof(detail), "Internal %s | HP %u/%u/%u/%u | limit %u | genus %u",
                     e->behavior, e->hp[0], e->hp[1], e->hp[2], e->hp[3], e->limit, e->genus);
            ui_text_box(28, 448, 900, 22, 15, ACCENT, detail);
        }
        ui_text_box(28, 478, 900, 24, 16, GOLD, "Up/Down choose donor   L/R jump 50   Cross apply replacement   Circle cancel");
        ui_text_box(28, 510, 900, 22, 15, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; }
        if (p & SCE_CTRL_DOWN) { if (sel + 1 < total) ++sel; }
        if (p & SCE_CTRL_LEFT) sel = sel > 50 ? sel - 50 : 0;
        if (p & SCE_CTRL_RIGHT) { sel += 50; if (sel >= total) sel = total - 1; }
        if (p & SCE_CTRL_CROSS) return (int)sel;
        if (p & SCE_CTRL_CIRCLE) return -1;
    }
}

static const RbClassOp *class_op_find(const RbEdit *e, unsigned target)
{
    for (unsigned i = 0; i < e->class_op_count; ++i)
        if (e->class_ops[i].action && e->class_ops[i].target == target) return &e->class_ops[i];
    return NULL;
}
static void class_op_clear(RbEdit *e, unsigned target)
{
    for (unsigned i = 0; i < e->class_op_count; ) {
        if (e->class_ops[i].target == target) {
            for (unsigned j = i; j + 1 < e->class_op_count; ++j) e->class_ops[j] = e->class_ops[j + 1];
            --e->class_op_count;
        } else ++i;
    }
}
static bool class_op_set(RbEdit *e, uint8_t action, uint8_t target, uint16_t donor_mission, uint16_t donor_class)
{
    class_op_clear(e, target);
    if (e->class_op_count >= RB_MAX_CLASS_OPS) return false;
    RbClassOp *op = &e->class_ops[e->class_op_count++];
    memset(op, 0, sizeof(*op));
    op->action = action; op->target = target;
    op->donor_mission = donor_mission; op->donor_class = donor_class;
    return true;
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
    if (!working.enemy_dirty || working.enemy_count == 0) {
        working.enemy_count = (uint8_t)en->rows;
        for (unsigned r = 0; r < en->rows; ++r)
            for (int l = 0; l < RB_LOCALES; ++l)
                snprintf(working.enemy[r][l], 64, "%s", en->display[r][l]);
    } else {
        if (working.enemy_count < en->rows) {
            for (unsigned r = working.enemy_count; r < en->rows; ++r)
                for (int l = 0; l < RB_LOCALES; ++l)
                    snprintf(working.enemy[r][l], 64, "%s", en->display[r][l]);
        }
        working.enemy_count = (uint8_t)en->rows;
    }
    unsigned sel = 0;
    bool have_enc = reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err));
    unsigned scroll = 0;
    for (;;) {
        uint32_t hp1[RB_MAX_ENEMIES] = {0}; uint8_t lim[RB_MAX_ENEMIES] = {0};
        if (en->tr2[0].count) {
            RbTr2 *ot = &en->tr2[0];
            int oh = rb_tr2_column(ot, "en_base_hp"), ol = rb_tr2_column(ot, "en_base_entry_limit");
            for (unsigned r = 0; r < en->rows; ++r) {
                int ri = rb_tr2_row_index(ot, en->ids[r]);
                if (ri >= 0) {
                    if (oh >= 0) cell_u32(ot, oh, (uint32_t)ri, 0, &hp1[r]);
                    if (ol >= 0) cell_u8(ot, ol, (uint32_t)ri, 0, &lim[r]);
                }
            }
        }
        ui_begin();
        ui_text_box(28, 10, 900, 30, 22, GOLD, "Mission enemies — replace, delete or edit classes");
        ui_text_box(28, 40, 900, 20, 14, MUTED,
                    "Cross stats/names   Square replace class   Triangle delete class (+spawns)   L trigger restore   Circle back");
        unsigned page = 6;
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + page) scroll = sel - page + 1;
        for (unsigned r = 0; r < page && scroll + r < en->rows; ++r) {
            unsigned row = scroll + r;
            int y = 68 + (int)r * 40;
            ui_fill(28, y, 900, 36, row == sel ? SELECTED : PANEL);
            const RbClassOp *op = class_op_find(&working, en->ids[row]);
            char tag[80] = "";
            if (op && op->action == 1)
                snprintf(tag, sizeof(tag), " REPLACED by D%u C%u", op->donor_mission, op->donor_class);
            else if (op && op->action == 2)
                snprintf(tag, sizeof(tag), " DELETED (+spawns removed)");
            char line[360];
            snprintf(line, sizeof(line), "%u  id=%u  %-20s  HP %u lim %u [%s]%s",
                     row, en->ids[row], en->internal[row], hp1[row], lim[row],
                     row < working.enemy_count ? working.enemy[row][0] : en->display[row][0], tag);
            ui_text_box(40, y + 7, 876, 24, 16, (op && op->action == 2) ? MUTED : TEXT, line);
        }
        if (en->rows) {
            const RbClassOp *op = class_op_find(&working, en->ids[sel]);
            int y = 68 + (int)page * 40 + 2;
            if (op && op->action == 1) {
                char line[180];
                snprintf(line, sizeof(line), "Selected class %u will be rebuilt from donor mission %u class %u.",
                         en->ids[sel], op->donor_mission, op->donor_class);
                ui_text_box(32, y, 890, 22, 15, ACCENT, line);
            } else if (op && op->action == 2) {
                char line[180];
                snprintf(line, sizeof(line), "Selected class %u is marked deleted; its spawn rows are removed on build.",
                         en->ids[sel]);
                ui_text_box(32, y, 890, 22, 15, GOLD, line);
            } else {
                ui_text_box(32, y, 890, 22, 15, ACCENT, "Selected enemy display names (3 stored languages):");
            }
            y += 24;
            for (int l = 0; l < RB_LOCALES; ++l) {
                char line[200];
                snprintf(line, sizeof(line), "Lang %d: %s", l + 1,
                         sel < working.enemy_count ? working.enemy[sel][l] : en->display[sel][l]);
                ui_text_box(40, y + l * 21, 876, 21, 15, TEXT, line);
            }
        }
        ui_text_box(28, 492, 900, 24, 16, GOLD, "Up/Down class   Cross inspect/edit   Square replace   Triangle delete   L reset   Circle back");
        ui_text_box(28, 518, 900, 20, 14, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; }
        if (p & SCE_CTRL_DOWN) { if (sel + 1 < en->rows) ++sel; }
        if ((p & SCE_CTRL_CROSS) && en->rows) {
            const RbClassOp *op = class_op_find(&working, en->ids[sel]);
            if (op && op->action == 2) snprintf(status, sizeof(status), "Restore this class with L before editing its stats.");
            else {
                open_enemy_class_detail(en, sel);
                if (have_enc) rb_game_encounter_free(enc);
                have_enc = reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err));
            }
        }
        if ((p & SCE_CTRL_SQUARE) && en->rows) {
            int pick = open_enemy_db_pick();
            if (pick >= 0) {
                const RbEnemyRecord *rec = enemy_db_at((unsigned)pick);
                if (rec && class_op_set(&working, 1, (uint8_t)en->ids[sel], rec->donor, rec->class_id)) {
                    working.enemy_dirty = 1; working_dirty = true;
                    snprintf(status, sizeof(status), "Class %u replaced with D%u C%u (%s).",
                             en->ids[sel], rec->donor, rec->class_id, rec->display);
                    if (have_enc) rb_game_encounter_free(enc);
                    have_enc = reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err));
                } else snprintf(status, sizeof(status), "Could not store class replacement.");
            }
        }
        if ((p & SCE_CTRL_TRIANGLE) && en->rows) {
            uint8_t target = (uint8_t)en->ids[sel];
            const RbClassOp *cur = class_op_find(&working, target);
            if (cur && cur->action == 2) {
                if (confirm_yesno("Restore this enemy class and its spawn rows?")) {
                    class_op_clear(&working, target);
                    working.enemy_dirty = 1; working_dirty = true;
                    snprintf(status, sizeof(status), "Class %u restored.", target);
                    if (have_enc) rb_game_encounter_free(enc);
                    have_enc = reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err));
                }
            } else {
                unsigned alive = 0;
                for (unsigned r = 0; r < en->rows; ++r) {
                    const RbClassOp *op = class_op_find(&working, en->ids[r]);
                    if (!(op && op->action == 2)) ++alive;
                }
                if (alive <= 1) {
                    snprintf(status, sizeof(status), "Cannot delete the last remaining enemy class.");
                } else {
                    unsigned nspawn = 0;
                    char e2[128] = "";
                    RbEncounter *orig = calloc(1, sizeof(*orig));
                    if (orig && reload_encounter(orig, edit_module_mission(&working), NULL, e2, sizeof(e2)))
                        nspawn = spawn_rows_for_class(orig, en->ids[sel]);
                    if (orig) { rb_game_encounter_free(orig); free(orig); }
                    char msg[240];
                    snprintf(msg, sizeof(msg),
                             "Delete class %u (%s)? %u spawn row(s) using it will be removed together with its listing.",
                             en->ids[sel], en->internal[sel], nspawn);
                    if (confirm_yesno(msg)) {
                        if (class_op_set(&working, 2, target, 0, 0)) {
                            working.enemy_dirty = 1; working_dirty = true;
                            snprintf(status, sizeof(status), "Class %u marked for deletion.", target);
                            if (have_enc) rb_game_encounter_free(enc);
                            have_enc = reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err));
                        }
                    }
                }
            }
        }
        if ((p & SCE_CTRL_LTRIGGER) && en->rows) {
            if (class_op_find(&working, en->ids[sel])) {
                class_op_clear(&working, en->ids[sel]);
                working.enemy_dirty = 1; working_dirty = true;
                snprintf(status, sizeof(status), "Class %u restored to original.", en->ids[sel]);
                if (have_enc) rb_game_encounter_free(enc);
                have_enc = reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err));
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
                if (!reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err)))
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

static const char *quest_col_label(int col)
{
    static const char *labels[20] = {
        "start_elapse_time", "start_condition", "start_reaching_ids", "start_reaching_states",
        "climax_elapse_time", "climax_condition", "climax_enemy_vitality",
        "end_elapse_time", "end_condition", "end_enemy_defeat_number",
        "end_enemy_defeat_family", "enemy_entry_delay", "enemy_entry_class_id",
        "enemy_entry_number", "enemy_entry_volume", "is_mission_goal",
        "enemy_entry_is_reserve", "is_no_entry_notice", "release_reserve", "enemy_entry_state"};
    return col >= 0 && col < 20 ? labels[col] : "column";
}

static void edit_quest_row(RbEncounter *enc, uint32_t row_id)
{
    int cur = 0;
    char err[160];
    for (;;) {
        if (!enc->tab[RB_TAB_QUEST_FLOW].present) return;
        RbTr2 *t = &enc->tab[RB_TAB_QUEST_FLOW].tr2;
        int row = rb_tr2_row_index(t, row_id);
        if (row < 0) return;
        ui_begin();
        char title[128];
        snprintf(title, sizeof(title), "Quest %u — field editor", row_id);
        ui_text_box(28, 14, 900, 30, 23, GOLD, title);
        for (int c = 0; c < 20 && c < (int)t->fields; ++c) {
            int y = 56 + c * 22;
            ui_fill(24, y, 900, 20, c == cur ? SELECTED : PANEL);
            ui_text_box(34, y + 2, 270, 18, 15, TEXT, quest_col_label(c));
            char value[128];
            describe_quest_cell(t, c, (uint32_t)row, value, sizeof(value));
            ui_text_box(310, y + 2, 600, 18, 15, ACCENT, value);
        }
        ui_text_box(28, 504, 900, 22, 15, GOLD, "Up/Down column   Cross edit scalar/volume   Circle back");
        ui_text_box(28, 526, 900, 16, 13, MUTED, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) cur = (cur + 19) % 20;
        if (p & SCE_CTRL_DOWN) cur = (cur + 1) % 20;
        if (p & SCE_CTRL_CIRCLE) return;
        if (p & SCE_CTRL_CROSS) {
            bool reload = false;
            if (cur == 14) {
                /* Volume string picker from geometry_volume.gmvl */
                unsigned vsel = 0;
                for (unsigned i = 0; i < enc->volume_count; ++i) {
                    char current[64] = "";
                    uint32_t len = 0; const uint8_t *cc = rb_tr2_cell(t, cur, (uint32_t)row, &len);
                    if (cc) { size_t n = strnlen((const char *)cc, len < 63 ? len : 63); memcpy(current, cc, n); current[n] = 0; }
                    if (!strcmp(current, enc->volumes[i])) vsel = i;
                }
                for (;;) {
                    ui_begin();
                    ui_text_box(40, 18, 880, 30, 22, GOLD, "Spawn volume (geometry_volume.gmvl entries)");
                    if (!enc->volume_count) ui_text_box(60, 100, 840, 30, 18, MUTED, "No entry volumes found in this module.");
                    for (unsigned i = 0; i < enc->volume_count && i < 14; ++i) {
                        unsigned start = vsel > 6 ? vsel - 6 : 0;
                        if (i >= 14) break;
                        if (start + i >= enc->volume_count) break;
                        int y = 66 + (int)i * 28;
                        ui_fill(40, y, 880, 25, start + i == vsel ? SELECTED : PANEL);
                        ui_text_box(54, y + 4, 840, 22, 17, TEXT, enc->volumes[start + i]);
                    }
                    ui_text_box(40, 500, 880, 22, 15, GOLD, "Up/Down choose   Cross apply   Circle cancel");
                    ui_present();
                    uint32_t q = poll_pressed();
                    if (q & SCE_CTRL_UP) { if (vsel) --vsel; }
                    if (q & SCE_CTRL_DOWN) { if (vsel + 1 < enc->volume_count) ++vsel; }
                    if ((q & SCE_CTRL_CROSS) && enc->volume_count) {
                        size_t n = strlen(enc->volumes[vsel]) + 1;
                        if (n <= RB_OVERRIDE_BYTES && rb_override_set(&working, RB_TAB_QUEST_FLOW, row_id, 14, 0, enc->volumes[vsel], (unsigned)n)) {
                            working.enemy_dirty = 1; working_dirty = true; reload = true;
                        }
                        break;
                    }
                    if (q & SCE_CTRL_CIRCLE) break;
                }
            } else if (cur < (int)t->fields) {
                uint32_t width = t->col[cur].width;
                uint32_t len = 0;
                const uint8_t *cell = rb_tr2_cell(t, cur, (uint32_t)row, &len);
                if (width && cell && len == width) {
                    uint32_t v = 0;
                    if (width == 1) v = cell[0];
                    else if (width == 2) v = cell[0] | (unsigned)cell[1] << 8;
                    else if (width == 4) v = cell[0] | (unsigned)cell[1] << 8 | (unsigned)cell[2] << 16 | (unsigned)cell[3] << 24;
                    uint32_t nv = v;
                    char ttl[96]; snprintf(ttl, sizeof(ttl), "%s (row %u)", quest_col_label(cur), row_id);
                    if (number_prompt(ttl, v, &nv)) {
                        uint8_t bytes[4] = {(uint8_t)nv, (uint8_t)(nv >> 8), (uint8_t)(nv >> 16), (uint8_t)(nv >> 24)};
                        if (rb_override_set(&working, RB_TAB_QUEST_FLOW, row_id, cur, 0, bytes, width)) {
                            working.enemy_dirty = 1; working_dirty = true; reload = true;
                        }
                    }
                } else snprintf(status, sizeof(status), "Column %s is an array/read-only column", quest_col_label(cur));
            }
            if (reload) {
                if (!reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err)))
                    snprintf(status, sizeof(status), "%s", err);
            }
        }
    }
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
    unsigned sel = 0;
    for (;;) {
        RbTr2 *t = &enc->tab[RB_TAB_QUEST_FLOW].tr2;
        ui_begin();
        unsigned deleted_count = 0;
        for (unsigned q = 0; q < 256; ++q) if (working.deleted_quests[q]) ++deleted_count;
        ui_text_box(28, 14, 900, 30, 23, GOLD, "Mission spawns / quest_flow.tr2");
        char sub[220];
        snprintf(sub, sizeof(sub), "%u quest rows  %u enemy classes  %u spawn volumes  %u row(s) marked deleted",
                 t->count, enc->class_count, enc->volume_count, deleted_count);
        ui_text_box(28, 44, 900, 22, 15, MUTED, sub);
        ui_text_box(28, 66, 900, 16, 12, DIM, "Class deletions remove their spawn rows and remap remaining class IDs on build.");
        unsigned start = sel > 9 ? sel - 9 : 0;
        for (unsigned r = 0; r < 10 && start + r < t->count; ++r) {
            uint32_t row = start + r;
            int y = 86 + (int)r * 37;
            ui_fill(24, y, 912, 33, row == sel ? SELECTED : PANEL);
            char vol[64] = "", line[260];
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
            snprintf(line, sizeof(line), "Q%-4u %s  cls %u x%u  vol %-22s st %u end %u delay %u",
                     rd32_local(t, row), goal ? "GOAL" : "    ", cls, num, vol, sc, ec, del);
            ui_text_box(34, y + 6, 894, 24, 16, TEXT, line);
        }
        ui_text_box(28, 486, 900, 24, 16, GOLD, "Up/Down spawn   Cross edit fields   Triangle delete row   Square restore deleted   Circle back");
        ui_text_box(28, 512, 900, 22, 15, TEXT, status);
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; }
        if (p & SCE_CTRL_DOWN) { if (sel + 1 < t->count) ++sel; }
        if ((p & SCE_CTRL_CROSS) && t->count) {
            uint32_t row_id = rd32_local(t, sel);
            edit_quest_row(enc, row_id);
        }
        if ((p & SCE_CTRL_TRIANGLE) && t->count) {
            uint32_t row_id = rd32_local(t, sel);
            if (row_id >= 256) {
                snprintf(status, sizeof(status), "Spawn row Q%u is outside the deletable draft range.", row_id);
            } else if (t->count <= 1) {
                snprintf(status, sizeof(status), "Cannot delete the last remaining spawn row.");
            } else {
                char msg[220];
                snprintf(msg, sizeof(msg),
                         "Delete spawn row Q%u from quest_flow? Later prerequisites that reference it are cleared.", row_id);
                if (confirm_yesno(msg)) {
                    working.deleted_quests[row_id] = 1;
                    working.enemy_dirty = 1; working_dirty = true;
                    if (!reload_encounter(enc, edit_module_mission(&working), &working, err, sizeof(err))) {
                        snprintf(status, sizeof(status), "%s", err);
                    } else {
                        snprintf(status, sizeof(status), "Spawn row Q%u deleted.", row_id);
                        if (sel && sel >= enc->tab[RB_TAB_QUEST_FLOW].tr2.count) --sel;
                    }
                }
            }
        }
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

static bool save_working_to_drafts(void)
{
    RbEdit *slot = find_edit(working.id);
    if (!slot) {
        if (edit_count >= RB_MAX_EDITS) { snprintf(status, sizeof(status), "Draft limit reached."); return false; }
        slot = edits + edit_count++;
    }
    *slot = working;
    save_project();
    rebuild_visible();
    return true;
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
        init_edit_from_mission(&working, m, true, new_id);
        working_new = true; working_dirty = true;
    } else {
        RbEdit *existing = find_edit(id);
        if (existing) { working = *existing; working_new = false; working_dirty = false; }
        else { init_edit_from_mission(&working, m, false, id); working_new = false; working_dirty = false; }
    }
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
            int y = 64 + (int)r * 33;
            ui_fill(24, y, 640, 30, r == editor_row ? SELECTED : PANEL);
            ui_text_box(34, y + 5, 370, 22, 16, TEXT, editor_field_label(r));
            char value[180] = "";
            if (r <= ED_CONTEXT) {
                const char *s = working.str[0][r];
                snprintf(value, sizeof(value), "%.34s%s", s, strlen(s) > 34 ? "..." : "");
                if (strcmp(working.str[1][r], s) || strcmp(working.str[2][r], s)) strncat(value, " [3 langs]", sizeof(value) - strlen(value) - 1);
            } else if (r == ED_TIME) snprintf(value, sizeof(value), "%u s", working.time);
            else if (r == ED_RANK) snprintf(value, sizeof(value), "%u", (unsigned)working.rank);
            else if (r == ED_FIELD) snprintf(value, sizeof(value), "%u  (%.20s)", working.field, edit_field_name(&working));
            else if (r == ED_ENEMIES) {
                if (working.class_op_count) snprintf(value, sizeof(value), "%u class op(s) + stats", working.class_op_count);
                else snprintf(value, sizeof(value), "%s", working.enemy_dirty ? "edited" : "Cross to inspect");
            }
            else if (r == ED_SPAWNS) snprintf(value, sizeof(value), "Cross to edit/delete quest_flow");
            else if (r == ED_ENEMYDB) snprintf(value, sizeof(value), "%s", enemy_db_count() ? "Cross to browse" : "Cross to load");
            else if (r == ED_AUDIO) snprintf(value, sizeof(value), "%s", working.bgm_dirty ? "replaced (Cross edit)" : "Cross to replace/preview");
            ui_text_box(400, y + 5, 255, 22, 15, ACCENT, value);
        }
        ui_map(working.field, 684, 96, 248);
        ui_text_box(684, 160, 250, 24, 16, TEXT, edit_field_name(&working));
        ui_text_box(684, 190, 250, 26, 16, ACCENT, working.is_clone ? "Custom clone (editable)" : "Mission draft (saved to data)");
        ui_text_box(684, 232, 250, 120, 15, MUTED,
                    "All string edits show three language bars. Enemy display names and cloned mission strings are written back with the 3-locale TOC repack on build.");
        ui_text_box(26, 490, 910, 22, 16, GOLD, "Up/Down row   Cross edit/open   Left/Right adjust   Start save draft   Circle back");
        char footer[360];
        snprintf(footer, sizeof(footer), "%s%s", working_dirty ? "UNSAVED  " : "", status);
        ui_text_box(26, 514, 910, 22, 15, TEXT, footer);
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
                working.field = (uint8_t)v; working.meta_dirty = 1; working.kst_dirty = 1; working_dirty = true;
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
            else if (editor_row == ED_ENEMYDB) open_enemy_db_screen();
            else if (editor_row == ED_AUDIO) open_bgm_screen();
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
    ui_text_box(26, 470, 910, 22, 16, GOLD, "Up/Down choose mission order   Cross select rank   Circle exit");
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
    snprintf(title, sizeof(title), "%s — Select Rank", def->name);
    ui_text_box(26, 10, 910, 32, 23, GOLD, title);
    const char *rhint = "Step 2 / 3 — Up/Down rank   Cross list missions   Circle back";
    if (order_defs[order_sel].type == 3 || order_defs[order_sel].type == 5)
        rhint = "Step 2 / 3 — Up/Down rank   Cross list missions   Circle back   (grayed ranks: unavailable/RNG locked in Mission Order)";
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
    rank_label(order_sel, rank_sel + 1, rl, sizeof(rl));
    snprintf(head, sizeof(head), "%s  >  %s   %u missions   Drafts: %u",
             def->name, rl, visible_count, edit_count);
    ui_text_box(26, 10, 910, 30, 22, GOLD, head);
    ui_text_box(26, 42, 910, 20, 15, MUTED,
                def->custom ? "Step 3 / 3 — Cross open   Triangle delete draft   Square briefing   Select/Start build   Circle back"
                            : "Step 3 / 3 — Cross open   Triangle clone/delete draft   Square briefing   Select/Start build   Circle back");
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
        uint16_t icons[RB_MAX_ICONS];
        if (selm) {
            n_icons = selm->icon_count;
            for (unsigned i = 0; i < n_icons; ++i) icons[i] = selm->icons[i];
        } else if (sele) {
            const RcMission *base = rc_find(&catalog, sele->donor);
            if (base) { n_icons = base->icon_count; for (unsigned i = 0; i < n_icons; ++i) icons[i] = base->icons[i]; }
        }
        char ehead[64];
        snprintf(ehead, sizeof(ehead), "Expected enemies (%u icon slots):", n_icons);
        ui_text_box(610, 350, 326, 22, 16, ACCENT, ehead);
        for (unsigned i = 0; i < n_icons && i < 24; ++i) {
            int x = 610 + (int)(i % 4) * 80, y = 376 + (int)(i / 4) * 26;
            ui_fill(x, y, 74, 22, PANEL);
            char chip[32];
            snprintf(chip, sizeof(chip), "Icon %u", icons[i]);
            ui_text_box(x + 6, y + 3, 70, 18, 14, GOLD, chip);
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
    uint8_t buf[4096];
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return false; }
    bool ok = true;
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
    }
    if (ferror(in)) ok = false;
    if (fclose(out) != 0) ok = false;
    fclose(in);
    if (!ok) remove(dst);
    return ok;
}
static void install_executable_patches(void)
{
    const char *src = DATA_DIR "/missionorder.self";
    FILE *probe = fopen(src, "rb");
    if (!probe) return; /* optional: only present when packaged */
    fclose(probe);
    sceIoMkdir("ux0:rePatch", 0777);
    sceIoMkdir("ux0:rePatch/PCSE00789", 0777);
    sceIoMkdir("ux0:rePatch/PCSE00789/bin", 0777);
    bool ok = copy_override_file(src, "ux0:rePatch/PCSE00789/bin/missionorder.self");
    if (ok) {
        copy_override_file(DATA_DIR "/self_auth.bin", "ux0:rePatch/PCSE00789/self_auth.bin");
        copy_override_file(DATA_DIR "/self_auth.bin", "ux0:rePatch/PCSE00789/bin/self_auth.bin");
    }
    log_write("Executable override install %s", ok ? "OK" : "FAILED");
}
typedef struct {
    volatile int done;
    volatile int cancel;
    volatile int ok;
    volatile int cancellable;
    volatile unsigned current;
    volatile unsigned total;
    char phase[180];
    char message[280];
    uint64_t start_us;
    uint64_t end_us;
    unsigned draft_count;
} BuildJob;
static BuildJob build_job;

static void build_progress_callback(void *user, const char *phase, unsigned current,
                                    unsigned total, bool cancellable)
{
    BuildJob *job = user;
    if (!job) return;
    snprintf(job->phase, sizeof(job->phase), "%s", phase ? phase : "");
    job->current = current;
    job->total = total;
    job->cancellable = cancellable ? 1 : 0;
    __sync_synchronize();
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
    snprintf(job->message, sizeof(job->message), "%s", msg);
    job->end_us = (uint64_t)sceKernelGetSystemTimeWide();
    job->ok = ok ? 1 : 0;
    __sync_synchronize();
    job->done = 1;
    return 0;
}

static void do_build(void)
{
    if (!edit_count) { snprintf(status, sizeof(status), "No saved drafts to build. Edit a mission and press Start."); return; }
    char err[220] = "";
    if (!ensure_game(err, sizeof(err))) { snprintf(status, sizeof(status), "%s", err); return; }
    memset(&build_job, 0, sizeof(build_job));
    build_job.total = 1;
    build_job.cancellable = 1;
    build_job.draft_count = edit_count;
    build_job.start_us = (uint64_t)sceKernelGetSystemTimeWide();
    snprintf(build_job.phase, sizeof(build_job.phase), "Starting build of %u saved draft(s)...", edit_count);
    SceUID thid = sceKernelCreateThread("ge2rb_build", build_thread_entry, 0x10000100,
                                        512 * 1024, 0, 0, NULL);
    bool ok = false;
    if (thid >= 0 && sceKernelStartThread(thid, 0, NULL) >= 0) {
        for (;;) {
            uint64_t now = (uint64_t)sceKernelGetSystemTimeWide();
            unsigned elapsed = (unsigned)((now - build_job.start_us) / 1000000ull);
            ui_compile_progress(build_job.phase, build_job.current, build_job.total,
                                elapsed, build_job.cancellable != 0);
            if (build_job.done) break;
            uint32_t p = poll_pressed();
            if (build_job.cancellable && (p & SCE_CTRL_CIRCLE)) {
                build_job.cancel = 1;
                snprintf(build_job.phase, sizeof(build_job.phase), "Cancelling after the current resource step...");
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
    if (ok) install_executable_patches();
    unsigned elapsed = (unsigned)((build_job.end_us > build_job.start_us ?
                                   build_job.end_us - build_job.start_us : 0) / 1000000ull);
    snprintf(status, sizeof(status), "%s", build_job.message);
    log_write("Build %s in %us: %s", ok ? "OK" : "FAILED", elapsed, build_job.message);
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
                       : "Previous rePatch outputs were preserved. Fix the issue and build again.");
        ui_text_box(70, 452, 820, 28, 18, GOLD, "Cross / Circle: return to editor");
        ui_present();
        uint32_t p = poll_pressed();
        if (p & (SCE_CTRL_CROSS | SCE_CTRL_CIRCLE)) break;
        sceKernelDelayThread(16000);
    }
}

static void delete_clone_draft(uint16_t id)
{
    RbEdit *e = find_edit(id);
    if (!e || !e->is_clone) return;
    char msg[180];
    snprintf(msg, sizeof(msg), "Delete custom draft %u? Its project entry will be removed.", id);
    if (!confirm_yesno(msg)) return;
    unsigned idx = (unsigned)(e - edits);
    for (unsigned i = idx; i + 1 < edit_count; ++i) edits[i] = edits[i + 1];
    if (edit_count) --edit_count;
    save_project();
    rebuild_visible();
    snprintf(status, sizeof(status), "Deleted custom draft %u.", id);
}
int main(void)
{
    memset(&catalog, 0, sizeof(catalog));
    memset(&game, 0, sizeof(game));
    sceIoMkdir(DATA_DIR, 0777);
    int logging = log_open(DATA_DIR);
    log_write("GE2RB Mission Editor %s starting; logging=%d", BUILD_VERSION, logging);
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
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
    ui_init();
    ui_loading("Loading read-only catalog and map wallpapers...", 0, 1);
    picture_loaded = ui_load_maps(DATA_DIR "/maps.vmap");
    controls_ready = ui_load_controls(DATA_DIR "/controls.vbtn");
    if (!picture_loaded) snprintf(status, sizeof(status), "Map atlas missing: copy data/maps.vmap to " DATA_DIR);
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
                        "Copy data/catalog.vcat, maps.vmap, controls.vbtn and resources.vdb to " DATA_DIR);
            ui_present();
        }
        uint32_t p = poll_pressed();
        if (!catalog.count) { if (p & SCE_CTRL_CIRCLE) done = true; continue; }
        if (screen == SCREEN_ORDERS) {
            if (p & SCE_CTRL_UP) { if (order_sel) --order_sel; else order_sel = ORDER_COUNT - 1; }
            if (p & SCE_CTRL_DOWN) { order_sel = (order_sel + 1) % ORDER_COUNT; }
            if (p & SCE_CTRL_CROSS) { rank_sel = 0; screen = SCREEN_RANKS; }
            if (p & (SCE_CTRL_START | SCE_CTRL_SELECT)) do_build();
            if (p & SCE_CTRL_CIRCLE) {
                if (confirm_yesno("Exit GE2RB Mission Editor? Saved drafts remain in data.")) done = true;
            }
        } else if (screen == SCREEN_RANKS) {
            unsigned max_rank = order_defs[order_sel].rank_count;
            if (p & SCE_CTRL_UP) { if (rank_sel) --rank_sel; else rank_sel = max_rank - 1; }
            if (p & SCE_CTRL_DOWN) { rank_sel = (rank_sel + 1) % max_rank; }
            if (p & SCE_CTRL_CROSS) {
                selected = 0; browser_scroll = 0; rebuild_visible(); screen = SCREEN_MISSIONS;
            }
            if (p & (SCE_CTRL_START | SCE_CTRL_SELECT)) do_build();
            if (p & SCE_CTRL_CIRCLE) screen = SCREEN_ORDERS;
        } else {
            if (p & SCE_CTRL_UP) { if (selected) --selected; rebuild_visible(); }
            if (p & SCE_CTRL_DOWN) { if (selected + 1 < visible_count) ++selected; rebuild_visible(); }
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
    save_project();
    rb_game_close(&game);
    rc_close(&catalog);
    ui_shutdown();
    log_close();
    sceKernelExitProcess(0);
    return 0;
}
