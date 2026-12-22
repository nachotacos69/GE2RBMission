/* US QWERTY on-screen keyboard rendered with vitaGL.  Preserves the front
 * touch/controller actions from the older grid keyboard: Symbols, Shift, Caps,
 * accelerated Delete, Clear, Space, New line, Keep and Cancel. */
#include "keyboard.h"
#include "ui.h"
#include "log.h"

#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/touch.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TEXT 0xffcae7f4u
#define GOLD 0xff6fc0ebu
#define INK 0xff0b111au
#define FOCUS 0xffa4ddf1u
#define PANEL 0xff1d222au
#define DIMC 0xff5b6577u
#define MUTED 0xff92a3bbu

#define KB_CHAR_X 36
#define KB_CHAR_Y 200
#define KB_CHAR_W 80
#define KB_CHAR_H 46
#define KB_STEP_X 90
#define KB_STEP_Y 52
#define KB_ACTION_X 30
#define KB_ACTION_Y 408
#define KB_ACTION_W 174
#define KB_ACTION_H 42
#define KB_ACTION_STEP 180
#define KB_CTRL_Y 456
#define KB_CTRL_H 34
#define KB_ACTION_KEY_BASE 40

enum { KB_ACT_SPACE = 0, KB_ACT_NEWLINE, KB_ACT_KEEP, KB_ACT_CANCEL, KB_ACT_CLEAR, KB_ACT_COUNT };
enum { KB_CTRL_SYMBOLS = 0, KB_CTRL_SHIFT, KB_CTRL_CAPS, KB_CTRL_BACKSPACE, KB_CTRL_COUNT };

typedef struct {
    const char *keys;
    unsigned count;
} KbRow;

typedef struct {
    KbRow row[4];
    unsigned rows;
} KbPage;

static const KbPage kb_pages[2] = {
    { { {"1234567890", 10}, {"qwertyuiop", 10}, {"asdfghjkl", 9}, {"zxcvbnm", 7} }, 4 },
    { { {"!@#$%^&*()", 10}, {"-_=+[]{}\\|", 10}, {";:'\",.<>/?", 10}, {"`~", 2} }, 4 },
};

static size_t before(const char *s, size_t caret)
{
    if (caret) { --caret; while (caret && ((unsigned char)s[caret] & 0xc0) == 0x80) --caret; }
    return caret;
}

static size_t after(const char *s, size_t caret)
{
    if (s[caret]) { ++caret; while (((unsigned char)s[caret] & 0xc0) == 0x80) ++caret; }
    return caret;
}

static unsigned page_key_count(const KbPage *pg)
{
    unsigned n = 0;
    for (unsigned r = 0; r < pg->rows; ++r) n += pg->row[r].count;
    return n;
}

static unsigned row_base(const KbPage *pg, unsigned row)
{
    unsigned n = 0;
    for (unsigned r = 0; r < row && r < pg->rows; ++r) n += pg->row[r].count;
    return n;
}

static int row_x(const KbPage *pg, unsigned row)
{
    return KB_CHAR_X + (int)(10u - pg->row[row].count) * KB_STEP_X / 2;
}

static bool locate_key(const KbPage *pg, unsigned idx, unsigned *row_out, unsigned *col_out)
{
    if (idx >= page_key_count(pg)) return false;
    unsigned base = 0;
    for (unsigned r = 0; r < pg->rows; ++r) {
        if (idx < base + pg->row[r].count) {
            if (row_out) *row_out = r;
            if (col_out) *col_out = idx - base;
            return true;
        }
        base += pg->row[r].count;
    }
    return false;
}

static char page_key_char(const KbPage *pg, unsigned idx)
{
    unsigned base = 0;
    for (unsigned r = 0; r < pg->rows; ++r) {
        if (idx < base + pg->row[r].count) return pg->row[r].keys[idx - base];
        base += pg->row[r].count;
    }
    return 0;
}

static bool touch_position(int *ox, int *oy, int *width, int *height)
{
    SceTouchData td;
    memset(&td, 0, sizeof(td));
    if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &td, 1) < 0 || td.reportNum == 0) return false;
    SceTouchPanelInfo panel;
    memset(&panel, 0, sizeof(panel));
    int ax0 = 0, ay0 = 0, ax1 = 1919, ay1 = 1087;
    if (sceTouchGetPanelInfo(SCE_TOUCH_PORT_FRONT, &panel) >= 0 &&
        panel.maxAaX > panel.minAaX && panel.maxAaY > panel.minAaY) {
        ax0 = panel.minAaX; ay0 = panel.minAaY;
        ax1 = panel.maxAaX; ay1 = panel.maxAaY;
    }
    int rx = td.report[0].x, ry = td.report[0].y;
    int x = (rx - ax0) * 960 / (ax1 - ax0 + 1);
    int y = (ry - ay0) * 544 / (ay1 - ay0 + 1);
    if (x < 0) x = 0;
    if (x > 959) x = 959;
    if (y < 0) y = 0;
    if (y > 543) y = 543;
    *ox = x; *oy = y; *width = 960; *height = 544;
    return true;
}

bool keyboard(const char *title, char *target, size_t capacity, bool multiline)
{
    static const char *actions[] = {"Space", "New line", "Keep", "Cancel", "Clear"};
    char s[1024], preview[1028], caption[80];
    if (!target || !capacity || capacity > sizeof(s)) return false;
    size_t len = strnlen(target, capacity), caret = len;
    if (len == capacity) { log_error("Keyboard: unterminated input (%u bytes)", (unsigned)capacity); return false; }
    memcpy(s, target, len + 1);
    unsigned key = 0, page = 0;
    bool caps = false, shift = false;
    SceCtrlData pad = {.lx = 128, .ly = 128};
    sceCtrlPeekBufferPositive(0, &pad, 1);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    uint32_t previous = pad.buttons, last_held = 0;
    uint64_t repeat_at = 0;
    bool touch_prev = false, touch_backspace_held = false;
    uint64_t touch_backspace_start = 0, touch_backspace_repeat = 0;
    bool delete_active = false;
    uint64_t delete_start = 0;
    log_write("Keyboard open (US QWERTY): %s capacity=%u multiline=%d",
              title, (unsigned)capacity, multiline);
    for (;;) {
        const KbPage *pg = &kb_pages[page];
        unsigned count = page_key_count(pg);
        unsigned rows = pg->rows;
        ui_begin();
        ui_text_box(30, 18, 630, 30, 22, GOLD, title);
        snprintf(caption, sizeof(caption), "%u / %u bytes", (unsigned)len, (unsigned)(capacity - 1));
        ui_text_box(714, 22, 220, 26, 18, TEXT, caption);
        ui_fill(28, 58, 904, 132, FOCUS);
        /* Show a UTF-8-aligned window around the caret for long briefings. */
        size_t first = caret > 170 ? caret - 170 : 0;
        while (first < caret && ((unsigned char)s[first] & 0xc0) == 0x80) ++first;
        size_t n = caret - first;
        memcpy(preview, s + first, n); preview[n++] = '|';
        memcpy(preview + n, s + caret, len - caret + 1);
        ui_text_box(42, 70, 868, 112, 20, INK, preview);
        for (unsigned r = 0; r < rows; ++r) {
            const KbRow *krow = &pg->row[r];
            int x0 = row_x(pg, r);
            int y = KB_CHAR_Y + (int)r * KB_STEP_Y;
            unsigned base = row_base(pg, r);
            for (unsigned c = 0; c < krow->count; ++c) {
                unsigned idx = base + c;
                char ch = krow->keys[c];
                if (page == 0 && caps != shift && ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
                char label[2] = {ch, 0};
                int x = x0 + (int)c * KB_STEP_X;
                ui_fill(x, y, KB_CHAR_W, KB_CHAR_H, key == idx ? FOCUS : PANEL);
                ui_text_box(x + 28, y + 10, 42, 30, 24, key == idx ? INK : TEXT, label);
            }
        }
        for (unsigned i = 0; i < KB_ACT_COUNT; ++i) {
            int x = KB_ACTION_X + (int)i * KB_ACTION_STEP;
            bool enabled = i != KB_ACT_NEWLINE || multiline;
            bool focused = key == KB_ACTION_KEY_BASE + i;
            ui_fill(x, KB_ACTION_Y, KB_ACTION_W, KB_ACTION_H,
                    focused ? FOCUS : PANEL);
            ui_text_box(x + 18, KB_ACTION_Y + 9, KB_ACTION_W - 28, 28, 20,
                        !enabled ? DIMC : focused ? INK : TEXT, actions[i]);
        }
        static const char *ctrls[] = {"Symbols", "Shift", "Caps", "Delete"};
        for (unsigned i = 0; i < KB_CTRL_COUNT; ++i) {
            int x = 24 + (int)i * 128;
            bool active = (i == KB_CTRL_SYMBOLS && page == 1) ||
                          (i == KB_CTRL_SHIFT && shift) ||
                          (i == KB_CTRL_CAPS && caps);
            ui_fill(x, KB_CTRL_Y, 120, KB_CTRL_H, active ? FOCUS : PANEL);
            ui_text_box(x + 12, KB_CTRL_Y + 6, 104, 24, 17,
                        active ? INK : TEXT, ctrls[i]);
        }
        ui_text_box(548, KB_CTRL_Y + 7, 380, 24, 15, GOLD,
                    "US QWERTY  Cross input  Circle delete  Start keep");
        ui_text_box(24, 502, 912, 20, 15, TEXT,
                    "Touch keys/actions or D-pad   Square shift  Triangle caps  Select symbols");
        ui_text_box(24, 522, 912, 18, 13, MUTED,
                    "L/R caret   Hold Circle/Delete to erase faster   Clear removes all text");
        ui_present();
        if (sceCtrlPeekBufferPositive(0, &pad, 1) < 0) { log_error("Keyboard controller read failed"); return false; }
        uint32_t held = pad.buttons;
        if (pad.ly < 40) held |= SCE_CTRL_UP;
        if (pad.ly > 215) held |= SCE_CTRL_DOWN;
        if (pad.lx < 40) held |= SCE_CTRL_LEFT;
        if (pad.lx > 215) held |= SCE_CTRL_RIGHT;
        uint32_t prev_held = previous;
        uint32_t edge = held & ~prev_held;
        uint32_t p = edge;
        uint32_t repeat = held & (SCE_CTRL_UP | SCE_CTRL_DOWN | SCE_CTRL_LEFT | SCE_CTRL_RIGHT |
                                  SCE_CTRL_CIRCLE | SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER);
        uint64_t now = sceKernelGetProcessTimeWide();
        if (repeat != last_held) {
            last_held = repeat;
            uint64_t delay = (repeat & SCE_CTRL_CIRCLE) && !(repeat & ~SCE_CTRL_CIRCLE) ? 260000 : 300000;
            repeat_at = now + delay;
        } else if (repeat && now >= repeat_at) {
            p |= repeat;
            uint64_t interval = 80000;
            if ((repeat & SCE_CTRL_CIRCLE) && !(repeat & ~SCE_CTRL_CIRCLE)) {
                uint64_t held_us = now - (delete_active ? delete_start : now);
                interval = held_us > 900000 ? 30000 : 42000;
            }
            repeat_at = now + interval;
        }
        previous = held;

        /* Front-touch tap handling. */
        int tx, ty, tw, th;
        bool touched = touch_position(&tx, &ty, &tw, &th);
        bool tap = touched && !touch_prev;
        uint32_t tp = 0;
        if (tap) {
            if (ty >= KB_ACTION_Y && ty < KB_ACTION_Y + KB_ACTION_H &&
                tx >= KB_ACTION_X && tx < KB_ACTION_X + KB_ACT_COUNT * KB_ACTION_STEP) {
                unsigned ai = (unsigned)(tx - KB_ACTION_X) / KB_ACTION_STEP;
                int lx = (tx - KB_ACTION_X) % KB_ACTION_STEP;
                if (ai < KB_ACT_COUNT && lx < KB_ACTION_W &&
                    (ai != KB_ACT_NEWLINE || multiline)) {
                    key = KB_ACTION_KEY_BASE + ai;
                    tp |= SCE_CTRL_CROSS;
                }
            } else if (ty >= KB_CTRL_Y && ty < KB_CTRL_Y + KB_CTRL_H && tx >= 24 && tx < 536) {
                unsigned ci = (unsigned)(tx - 24) / 128;
                if (ci < KB_CTRL_COUNT) {
                    if (ci == KB_CTRL_SYMBOLS) tp |= SCE_CTRL_SELECT;
                    else if (ci == KB_CTRL_SHIFT) tp |= SCE_CTRL_SQUARE;
                    else if (ci == KB_CTRL_CAPS) tp |= SCE_CTRL_TRIANGLE;
                    else if (ci == KB_CTRL_BACKSPACE) {
                        tp |= SCE_CTRL_CIRCLE;
                        touch_backspace_held = true;
                        touch_backspace_start = now;
                        touch_backspace_repeat = now + 260000;
                    }
                }
            } else if (ty >= KB_CHAR_Y && ty < KB_CHAR_Y + (int)rows * KB_STEP_Y) {
                for (unsigned r = 0; r < rows; ++r) {
                    int x0 = row_x(pg, r);
                    int y = KB_CHAR_Y + (int)r * KB_STEP_Y;
                    const KbRow *krow = &pg->row[r];
                    if (ty >= y && ty < y + KB_CHAR_H && tx >= x0 &&
                        tx < x0 + (int)krow->count * KB_STEP_X) {
                        unsigned col = (unsigned)(tx - x0) / KB_STEP_X;
                        int lx = (tx - x0) % KB_STEP_X;
                        if (col < krow->count && lx < KB_CHAR_W) {
                            key = row_base(pg, r) + col;
                            tp |= SCE_CTRL_CROSS;
                        }
                        break;
                    }
                }
            }
        } else if (touched && touch_backspace_held) {
            if (now >= touch_backspace_repeat) {
                tp |= SCE_CTRL_CIRCLE;
                touch_backspace_repeat = now + (now - touch_backspace_start > 900000 ? 30000 : 42000);
            }
        }
        if (!touched) touch_backspace_held = false;
        touch_prev = touched;
        p |= tp;
        bool circle_down = (held & SCE_CTRL_CIRCLE) || touch_backspace_held;
        if (circle_down) {
            if (!delete_active) { delete_active = true; delete_start = now; }
        } else delete_active = false;

        if ((p & SCE_CTRL_CROSS) && key == KB_ACTION_KEY_BASE + KB_ACT_CANCEL) {
            log_write("Keyboard cancelled: %s", title);
            return false;
        }
        if ((p & SCE_CTRL_START) || ((p & SCE_CTRL_CROSS) && key == KB_ACTION_KEY_BASE + KB_ACT_KEEP)) {
            memcpy(target, s, len + 1);
            log_write("Keyboard kept: %s bytes=%u", title, (unsigned)len);
            return true;
        }
        if (p & SCE_CTRL_SELECT) { page ^= 1; key = 0; }
        else if (p & SCE_CTRL_SQUARE) shift = !shift;
        else if (p & SCE_CTRL_TRIANGLE) { caps = !caps; shift = false; }
        else if (p & SCE_CTRL_LTRIGGER) caret = before(s, caret);
        else if (p & SCE_CTRL_RTRIGGER) caret = after(s, caret);
        else if (p & SCE_CTRL_CIRCLE) {
            unsigned steps = 1;
            uint64_t held_us = now - delete_start;
            if (held_us > 220000) {
                steps = 1 + (unsigned)(held_us / 140000);
                if (steps > 24) steps = 24;
            }
            while (steps-- && len) {
                size_t at = before(s, caret);
                memmove(s + at, s + caret, len - caret + 1);
                len -= caret - at; caret = at;
            }
        } else if ((p & SCE_CTRL_CROSS) && key == KB_ACTION_KEY_BASE + KB_ACT_CLEAR) {
            s[0] = 0; len = 0; caret = 0;
        } else if (p & SCE_CTRL_CROSS) {
            bool char_key = key < count || key == KB_ACTION_KEY_BASE + KB_ACT_SPACE ||
                            (key == KB_ACTION_KEY_BASE + KB_ACT_NEWLINE && multiline);
            if (char_key) {
                if (len + 1 < capacity) {
                    char ch = 0;
                    if (key == KB_ACTION_KEY_BASE + KB_ACT_SPACE) ch = ' ';
                    else if (key == KB_ACTION_KEY_BASE + KB_ACT_NEWLINE) ch = '\n';
                    else if (key < count) {
                        ch = page_key_char(pg, key);
                        if (page == 0 && caps != shift && ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
                    }
                    if (ch) {
                        memmove(s + caret + 1, s + caret, len - caret + 1);
                        s[caret++] = ch; ++len; shift = false;
                    }
                } else {
                    log_warn("Keyboard byte limit: %s capacity=%u", title, (unsigned)capacity);
                }
            }
        } else if (p & SCE_CTRL_LEFT) {
            if (key < count) { if (key) --key; }
            else if (key >= KB_ACTION_KEY_BASE) {
                unsigned ai = key - KB_ACTION_KEY_BASE;
                if (ai) --ai;
                key = KB_ACTION_KEY_BASE + ai;
            }
        } else if (p & SCE_CTRL_RIGHT) {
            if (key < count) {
                if (key + 1 < count) ++key;
                else key = KB_ACTION_KEY_BASE + KB_ACT_SPACE;
            } else if (key >= KB_ACTION_KEY_BASE) {
                unsigned ai = key - KB_ACTION_KEY_BASE;
                if (ai + 1 < KB_ACT_COUNT) ++ai;
                key = KB_ACTION_KEY_BASE + ai;
                if (!multiline && key == KB_ACTION_KEY_BASE + KB_ACT_NEWLINE)
                    key = KB_ACTION_KEY_BASE + KB_ACT_CLEAR;
            }
        } else if (p & SCE_CTRL_UP) {
            if (key >= KB_ACTION_KEY_BASE) {
                unsigned ai = key - KB_ACTION_KEY_BASE;
                unsigned r = rows - 1;
                unsigned n = pg->row[r].count;
                unsigned col = n ? (ai * n) / KB_ACT_COUNT : 0;
                if (col >= n) col = n ? n - 1 : 0;
                key = row_base(pg, r) + col;
            } else {
                unsigned r = 0, c = 0;
                if (locate_key(pg, key, &r, &c)) {
                    if (r > 0) {
                        unsigned nr = r - 1, nc = c;
                        if (nc >= pg->row[nr].count) nc = pg->row[nr].count - 1;
                        key = row_base(pg, nr) + nc;
                    } else {
                        key = KB_ACTION_KEY_BASE + (multiline ? KB_ACT_SPACE : KB_ACT_KEEP);
                    }
                }
            }
        } else if (p & SCE_CTRL_DOWN) {
            if (key < count) {
                unsigned r = 0, c = 0;
                if (locate_key(pg, key, &r, &c)) {
                    if (r + 1 < rows) {
                        unsigned nr = r + 1, nc = c;
                        if (nc >= pg->row[nr].count) nc = pg->row[nr].count - 1;
                        key = row_base(pg, nr) + nc;
                    } else {
                        unsigned n = pg->row[r].count;
                        unsigned ai = n ? (c * KB_ACT_COUNT) / n : 0;
                        if (ai >= KB_ACT_COUNT) ai = KB_ACT_COUNT - 1;
                        if (!multiline && ai == KB_ACT_NEWLINE) ai = KB_ACT_CLEAR;
                        key = KB_ACTION_KEY_BASE + ai;
                    }
                }
            }
        }
    }
}
