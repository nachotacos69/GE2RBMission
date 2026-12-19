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

#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <vitaGL.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

#define BUILD_VERSION "00.01"
#ifdef __vita__
unsigned int _newlib_heap_size_user = 192 * 1024 * 1024;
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

static const char *const tab_names[] = {"ALL", "BASE", "EXPANSION", "CUSTOM"};
enum { TAB_ALL, TAB_BASE, TAB_EXPANSION, TAB_CUSTOM, TAB_COUNT };
static unsigned tab, rank_filter;
static unsigned visible_ids[1024], visible_count, selected;
static unsigned browser_scroll;

enum { ED_TITLE, ED_DESC, ED_FIELDNAME, ED_OBJECTIVE, ED_CONTEXT,
       ED_TIME, ED_RANK, ED_FIELD, ED_ENEMIES, ED_AUDIO, ED_COUNT };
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
static const char *mission_title(unsigned index)
{
    const RcMission *m = rc_find(&catalog, (uint16_t)visible_ids[index]);
    return m ? m->str[0][0] : "?";
}
static void rebuild_visible(void)
{
    visible_count = 0;
    for (unsigned i = 0; i < catalog.count; ++i) {
        const RcMission *m = catalog.items + i;
        if (rank_filter && m->rank != rank_filter - 1) continue;
        bool clone = false;
        for (unsigned e = 0; e < edit_count; ++e) if (edits[e].is_clone && edits[e].id == m->id) clone = true;
        if (tab == TAB_BASE && (m->id >= 10000 || clone)) continue;
        if (tab == TAB_EXPANSION && (m->id < 10000 || clone)) continue;
        if (tab == TAB_CUSTOM && !clone) continue;
        if (visible_count < 1024) visible_ids[visible_count++] = m->id;
    }
    /* Clones created in this session/from drafts that are not stock KST rows. */
    for (unsigned e = 0; e < edit_count; ++e) {
        if (!edits[e].is_clone) continue;
        if (rc_find(&catalog, edits[e].id)) continue;
        if (tab == TAB_BASE || tab == TAB_EXPANSION) continue;
        if (rank_filter && edits[e].rank != rank_filter - 1) continue;
        if (visible_count < 1024) visible_ids[visible_count++] = edits[e].id;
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
static bool save_project(void)
{
    size_t total = 16 + (size_t)edit_count * sizeof(RbEdit);
    uint8_t *buf = calloc(1, total);
    if (!buf) return false;
    memcpy(buf, "GE2RBD01", 8);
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
    if (sz < 16 || fread(hdr, 1, 16, f) != 16 || memcmp(hdr, "GE2RBD01", 8)) { fclose(f); return; }
    unsigned count = hdr[12] | (unsigned)hdr[13] << 8 | (unsigned)hdr[14] << 16 | (unsigned)hdr[15] << 24;
    if (count > RB_MAX_EDITS || sz != (long)(16 + (size_t)count * sizeof(RbEdit))) { fclose(f); return; }
    if (count && fread(edits, sizeof(RbEdit), count, f) != count) { fclose(f); return; }
    fclose(f);
    edit_count = count;
    for (unsigned i = 0; i < edit_count; ++i) {
        edits[i].str[0][0][RB_MAX_STR - 1] = 0;
        for (int l = 0; l < RB_LOCALES; ++l)
            for (int k = 0; k < RB_STR_FIELDS; ++k)
                edits[i].str[l][k][rb_string_caps[k] - 1] = 0;
        for (int r = 0; r < RB_MAX_ENEMIES; ++r)
            for (int l = 0; l < RB_LOCALES; ++l) edits[i].enemy[r][l][63] = 0;
        if (edits[i].enemy_count > RB_MAX_ENEMIES) edits[i].enemy_count = 0;
    }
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
static bool choose_clone_id(uint16_t donor, uint16_t *out)
{
    uint16_t max_id = 0;
    for (unsigned i = 0; i < catalog.count; ++i) if (catalog.items[i].id > max_id) max_id = catalog.items[i].id;
    unsigned base = donor % 10000;
    for (unsigned k = 0; k < 4; ++k) {
        unsigned cand = base + k * 10000u;
        if (cand < 1 || cand > max_id || cand > 65535 || cand == donor) continue;
        if (rc_find(&catalog, (uint16_t)cand) || find_edit((uint16_t)cand)) continue;
        *out = (uint16_t)cand;
        return true;
    }
    return false;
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
    case ED_ENEMIES: return "Enemies / localized display names";
    case ED_AUDIO: return "BGM preview (nus3bank ATRAC9)";
    default: return "";
    }
}

static void open_audio_screen(void)
{
    if (!bgm_load()) { snprintf(status, sizeof(status), "Missing data/resources.vdb."); return; }
    unsigned mode = 0, idx = 0;
    unsigned total = mode == 0 ? bgm_set_count() : bgm_count();
    bool playing = false;
    char audio_msg[160] = "";
    unsigned pos = 0, tot = 0;
    for (;;) {
        if (playing) {
            int rc = audio_pump(&pos, &tot);
            if (rc >= 0) { if (rc == 1) { audio_end(); playing = false; } }
            else { audio_end(); playing = false; snprintf(audio_msg, sizeof(audio_msg), "Playback error"); }
        }
        ui_begin();
        ui_text_box(28, 16, 900, 32, 24, GOLD, mode == 0 ? "BGM song sets (mission_bgm.tr2)" : "External BGM tracks (nus3bank / AT9)");
        if (mode == 0) {
            unsigned start = idx > 8 ? idx - 8 : 0;
            for (unsigned r = 0; r < 10 && start + r < bgm_set_count(); ++r) {
                const RbBgmSet *s = bgm_set_at(start + r);
                int y = 66 + (int)r * 34;
                ui_fill(30, y, 900, 30, start + r == idx ? SELECTED : PANEL);
                char line[180];
                snprintf(line, sizeof(line), "%2u  %-30s  tracks: %d %d %d %d %d", s->id, s->name,
                         s->tracks[0], s->tracks[1], s->tracks[2], s->tracks[3], s->tracks[4]);
                ui_text_box(42, y + 4, 880, 24, 18, TEXT, line);
            }
        } else {
            unsigned start = idx > 8 ? idx - 8 : 0;
            for (unsigned r = 0; r < 10 && start + r < bgm_count(); ++r) {
                const RbBgm *b = bgm_at(start + r);
                int y = 66 + (int)r * 34;
                ui_fill(30, y, 900, 30, start + r == idx ? SELECTED : PANEL);
                char line[220];
                snprintf(line, sizeof(line), "%3u  %-42s  %s", start + r, b->label, b->path);
                ui_text_box(42, y + 4, 880, 24, 17, TEXT, line);
            }
        }
        if (playing) {
            ui_fill(40, 440, 880, 10, PANEL);
            if (tot) ui_fill(40, 440, 880.0f * (pos > tot ? tot : pos) / tot, 10, ACCENT);
            char prog[96];
            snprintf(prog, sizeof(prog), "Playing %u / %u frames", pos, tot);
            ui_text_box(40, 456, 880, 22, 16, ACCENT, prog);
        } else if (audio_msg[0]) ui_text_box(40, 456, 880, 22, 16, MUTED, audio_msg);
        ui_text_box(28, 486, 900, 24, 16, GOLD, "Up/Down choose   L/R switch list   Cross play/stop   Circle back");
        ui_text_box(28, 512, 900, 22, 15, TEXT, "Audio is read from external data_X files; PACK/RIFF AT9 payload is decoded by sceAtrac.");
        ui_present();
        uint32_t p = poll_pressed();
        total = mode == 0 ? bgm_set_count() : bgm_count();
        if (p & SCE_CTRL_LTRIGGER) { mode = 0; idx = 0; audio_end(); playing = false; }
        if (p & SCE_CTRL_RTRIGGER) { mode = 1; idx = 0; audio_end(); playing = false; }
        if (p & SCE_CTRL_UP) { if (idx) --idx; }
        if (p & SCE_CTRL_DOWN) { if (idx + 1 < total) ++idx; }
        if (p & SCE_CTRL_CROSS) {
            if (playing) { audio_end(); playing = false; }
            else {
                const RbBgm *track = NULL;
                if (mode == 0) {
                    const RbBgmSet *s = bgm_set_at(idx);
                    if (s) {
                        for (int k = 0; k < 5 && !track; ++k)
                            if (s->tracks[k] >= 0 && bgm_at((unsigned)s->tracks[k])) track = bgm_at((unsigned)s->tracks[k]);
                    }
                } else track = bgm_at(idx);
                if (track) {
                    audio_msg[0] = 0;
                    if (audio_begin(track, audio_msg, sizeof(audio_msg))) playing = true;
                    else snprintf(audio_msg, sizeof(audio_msg), "Cannot play selected track.");
                }
            }
        }
        if (p & SCE_CTRL_CIRCLE) { audio_end(); return; }
    }
}

static void open_enemy_screen(void)
{
    char err[160] = "";
    if (!ensure_game(err, sizeof(err))) { snprintf(status, sizeof(status), "%s", err); return; }
    RbEnemies en;
    if (!rb_game_enemies_load(&game, working.id, &en, err, sizeof(err))) {
        snprintf(status, sizeof(status), "%s", err);
        return;
    }
    if (!working.enemy_dirty || working.enemy_count == 0) {
        working.enemy_count = (uint8_t)en.rows;
        for (unsigned r = 0; r < en.rows; ++r)
            for (int l = 0; l < RB_LOCALES; ++l)
                snprintf(working.enemy[r][l], 64, "%s", en.display[r][l]);
    }
    unsigned sel = 0;
    for (;;) {
        ui_begin();
        ui_text_box(28, 16, 900, 32, 23, GOLD, "Mission enemies — localized TR2 display names");
        ui_text_box(28, 50, 900, 22, 16, MUTED, "Edits update en_base_display_name in every locale copy (3 stored languages).");
        for (unsigned r = 0; r < en.rows && r < 8; ++r) {
            int y = 82 + (int)r * 44;
            ui_fill(28, y, 900, 40, r == sel ? SELECTED : PANEL);
            char line[240];
            snprintf(line, sizeof(line), "%u  id=%u  %-22s  [%s]", r, en.ids[r], en.internal[r],
                     r < working.enemy_count ? working.enemy[r][0] : en.display[r][0]);
            ui_text_box(40, y + 8, 870, 26, 18, TEXT, line);
        }
        if (en.rows) {
            int y = 82 + (int)(en.rows < 8 ? en.rows : 8) * 44 + 6;
            ui_text_box(28, y, 900, 24, 16, ACCENT, "Selected enemy preview (3 languages):");
            for (int l = 0; l < RB_LOCALES; ++l) {
                char line[160];
                snprintf(line, sizeof(line), "Lang %d: %s", l + 1,
                         sel < working.enemy_count ? working.enemy[sel][l] : en.display[sel][l]);
                ui_text_box(40, y + 24 + l * 22, 870, 22, 17, TEXT, line);
            }
        }
        ui_text_box(28, 500, 900, 24, 16, GOLD, "Up/Down enemy   Cross edit 3 language bars   Circle back");
        ui_present();
        uint32_t p = poll_pressed();
        if (p & SCE_CTRL_UP) { if (sel) --sel; }
        if (p & SCE_CTRL_DOWN) { if (sel + 1 < en.rows) ++sel; }
        if ((p & SCE_CTRL_CROSS) && en.rows) {
            char *vals[RB_LOCALES]; size_t caps[RB_LOCALES];
            for (int l = 0; l < RB_LOCALES; ++l) {
                vals[l] = working.enemy[sel][l];
                caps[l] = 64;
            }
            char title[128];
            snprintf(title, sizeof(title), "Enemy %u display name (%s)", sel, en.internal[sel]);
            if (edit_three_bars(title, vals, caps, false)) {
                working.enemy_dirty = 1;
                working_dirty = true;
                working.enemy_count = (uint8_t)en.rows;
            }
        }
        if (p & SCE_CTRL_CIRCLE) break;
    }
    rb_game_enemies_free(&en);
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
                 working.is_clone ? " (clone)" : "", (unsigned)working.rank + 1,
                 (unsigned)working.field, working.time);
        ui_text_box(26, 44, 640, 22, 16, MUTED, sub);
        for (unsigned r = 0; r < ED_COUNT; ++r) {
            int y = 76 + (int)r * 39;
            ui_fill(24, y, 640, 35, r == editor_row ? SELECTED : PANEL);
            ui_text_box(34, y + 7, 390, 24, 18, TEXT, editor_field_label(r));
            char value[180] = "";
            if (r <= ED_CONTEXT) {
                const char *s = working.str[0][r];
                snprintf(value, sizeof(value), "%.38s%s", s, strlen(s) > 38 ? "..." : "");
                if (strcmp(working.str[1][r], s) || strcmp(working.str[2][r], s)) strncat(value, " [3 langs]", sizeof(value) - strlen(value) - 1);
            } else if (r == ED_TIME) snprintf(value, sizeof(value), "%u s", working.time);
            else if (r == ED_RANK) snprintf(value, sizeof(value), "%u", (unsigned)working.rank + 1);
            else if (r == ED_FIELD) snprintf(value, sizeof(value), "%u  (%s)", working.field, edit_field_name(&working));
            else if (r == ED_ENEMIES) snprintf(value, sizeof(value), "%s", working.enemy_dirty ? "edited" : "Cross to inspect");
            else if (r == ED_AUDIO) snprintf(value, sizeof(value), "Cross to play");
            ui_text_box(430, y + 7, 225, 24, 16, ACCENT, value);
        }
        ui_map(working.field, 684, 96, 248);
        ui_text_box(684, 160, 250, 24, 16, TEXT, edit_field_name(&working));
        ui_text_box(684, 190, 250, 26, 16, ACCENT, working.is_clone ? "Custom clone (editable)" : "Mission draft (saved to data)");
        ui_text_box(684, 232, 250, 120, 15, MUTED,
                    "All string edits show three language bars. Enemy display names and cloned mission strings are written back with the 3-locale TOC repack on build.");
        ui_text_box(26, 490, 910, 22, 16, GOLD, "Up/Down row   Cross edit/open   Left/Right adjust   Start save draft   Circle back");
        char footer[220];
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
                if (v < 0) v = 14;
                if (v > 14) v = 0;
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
            else if (editor_row == ED_AUDIO) open_audio_screen();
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

static void draw_browser(void)
{
    ui_begin();
    ui_text_box(26, 10, 600, 30, 22, GOLD, "GOD EATER 2 RAGE BURST — Mission Editor");
    char head[200];
    snprintf(head, sizeof(head), "TAB: %s   Rank: %s   %u missions   Drafts: %u",
             tab_names[tab], rank_filter ? (rank_filter == 1 ? "1" : "1+") : "ALL", visible_count, edit_count);
    ui_text_box(26, 40, 910, 22, 16, MUTED, head);
    if (rank_filter) {
        /* Show actual rank number (1..15). */
        snprintf(head, sizeof(head), "TAB: %s   Rank: %u   %u missions   Drafts: %u",
                 tab_names[tab], rank_filter, visible_count, edit_count);
        ui_text_box(26, 40, 910, 22, 16, MUTED, head);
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
        snprintf(line, sizeof(line), "%c %-5u R%-2u F%-2u  %s", clone ? '*' : ' ', visible_ids[idx],
                 rank + 1, field, title);
        ui_text_box(34, y + 6, 556, 24, 18, TEXT, line);
    }
    /* Details panel */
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
        /* Expected enemy icon IDs from KST row +0x11c. */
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
    ui_button(2, 168, 496, 22); ui_text(196, 500, 1.5f, MUTED, "CLONE");
    ui_button(3, 302, 496, 22); ui_text(330, 500, 1.5f, MUTED, "BRIEF");
    ui_button(4, 436, 496, 22); ui_text(464, 500, 1.5f, MUTED, "BUILD");
    ui_button(0, 570, 496, 22); ui_text(598, 500, 1.5f, MUTED, "EXIT");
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

static void do_build(void)
{
    if (!edit_count) { snprintf(status, sizeof(status), "No saved drafts to build. Edit a mission and press Start."); return; }
    char err[220] = "";
    if (!ensure_game(err, sizeof(err))) { snprintf(status, sizeof(status), "%s", err); return; }
    ui_loading("Building 3-locale mission resources into ux0:rePatch/PCSE00789...", 0, 1);
    char msg[220] = "";
    bool ok = rb_game_build(&game, edits, edit_count, msg, sizeof(msg));
    snprintf(status, sizeof(status), "%s", msg);
    log_write("Build %s: %s", ok ? "OK" : "FAILED", msg);
    ui_loading(msg, 1, 1);
    sceKernelDelayThread(900000);
}

int main(void)
{
    memset(&catalog, 0, sizeof(catalog));
    memset(&game, 0, sizeof(game));
    sceIoMkdir(DATA_DIR, 0777);
    log_open(DATA_DIR);
    log_write("GE2RB Mission Editor %s starting", BUILD_VERSION);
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
    rebuild_visible();
    while (!done) {
        if (catalog.count) draw_browser();
        else {
            ui_begin();
            ui_text_box(40, 120, 880, 40, 26, GOLD, "GE2RB Mission Editor");
            ui_text_box(40, 190, 880, 80, 20, TEXT, status);
            ui_text_box(40, 300, 880, 80, 18, MUTED,
                        "Copy data/catalog.vcat, maps.vmap, controls.vbtn and resources.vdb to " DATA_DIR);
            ui_present();
        }
        uint32_t p = poll_pressed();
        if (!catalog.count) { if (p & SCE_CTRL_CIRCLE) done = true; continue; }
        if (p & SCE_CTRL_LTRIGGER) { tab = (tab + TAB_COUNT - 1) % TAB_COUNT; selected = 0; browser_scroll = 0; rebuild_visible(); }
        if (p & SCE_CTRL_RTRIGGER) { tab = (tab + 1) % TAB_COUNT; selected = 0; browser_scroll = 0; rebuild_visible(); }
        if (p & SCE_CTRL_UP) { if (selected) --selected; rebuild_visible(); }
        if (p & SCE_CTRL_DOWN) { if (selected + 1 < visible_count) ++selected; rebuild_visible(); }
        if (p & SCE_CTRL_LEFT) { rank_filter = rank_filter ? rank_filter - 1 : 15; selected = 0; browser_scroll = 0; rebuild_visible(); }
        if (p & SCE_CTRL_RIGHT) { rank_filter = rank_filter < 15 ? rank_filter + 1 : 0; selected = 0; browser_scroll = 0; rebuild_visible(); }
        if (!visible_count) continue;
        uint16_t id = (uint16_t)visible_ids[selected];
        if (p & SCE_CTRL_CROSS) open_editor(id, false);
        if (p & SCE_CTRL_SELECT && tab != TAB_CUSTOM) open_editor(id, true);
        if (p & SCE_CTRL_SQUARE) open_briefing(id);
        if (p & SCE_CTRL_START) do_build();
        if (p & SCE_CTRL_CIRCLE) {
            if (confirm_yesno("Exit GE2RB Mission Editor? Saved drafts remain in data.")) done = true;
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
