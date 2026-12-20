/* Port of src/PSP/keyboard.c: same pages, actions and button assignments.
 * Keep drawing/presenting each frame. No system-dialog or UTF-16 lifecycle. */
#include "keyboard.h"
#include "ui.h"
#include "log.h"

#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TEXT 0xffcae7f4u
#define GOLD 0xff6fc0ebu
#define INK 0xff0b111au
#define FOCUS 0xffa4ddf1u
#define PANEL 0xff1d222au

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

bool keyboard(const char *title, char *target, size_t capacity, bool multiline)
{
    static const char *pages[] = {"1234567890abcdefghijklmnopqrstuvwxyz.,-!", "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~"};
    static const char *actions[] = {"Space", "New line", "Keep", "Cancel"};
    char s[1024], preview[1028], caption[80];
    if (!target || !capacity || capacity > sizeof(s)) return false;
    size_t len = strnlen(target, capacity), caret = len;
    if (len == capacity) { log_error("Keyboard: unterminated input (%u bytes)", (unsigned)capacity); return false; }
    memcpy(s, target, len + 1);
    unsigned key = 0, page = 0;
    bool caps = false, shift = false;
    SceCtrlData pad = {.lx = 128, .ly = 128};
    sceCtrlPeekBufferPositive(0, &pad, 1);
    uint32_t previous = pad.buttons, last_held = 0;
    uint64_t repeat_at = 0;
    log_write("Keyboard open: %s capacity=%u multiline=%d", title, (unsigned)capacity, multiline);
    for (;;) {
        const char *keys = pages[page];
        unsigned count = (unsigned)strlen(keys);
        ui_begin();
        ui_text_box(30, 20, 630, 30, 22, GOLD, title);
        snprintf(caption, sizeof(caption), "%u / %u bytes", (unsigned)len, (unsigned)(capacity - 1));
        ui_text_box(714, 24, 220, 26, 18, TEXT, caption);
        ui_fill(28, 62, 904, 130, FOCUS);
        /* Show a UTF-8-aligned window around the caret for long briefings. */
        size_t first = caret > 170 ? caret - 170 : 0;
        while (first < caret && ((unsigned char)s[first] & 0xc0) == 0x80) ++first;
        size_t n = caret - first;
        memcpy(preview, s + first, n); preview[n++] = '|';
        memcpy(preview + n, s + caret, len - caret + 1);
        ui_text_box(42, 76, 868, 108, 20, INK, preview);
        for (unsigned i = 0; i < count; ++i) {
            int x = 36 + i % 10 * 90, y = 206 + i / 10 * 52;
            char ch = keys[i];
            if (caps != shift && ch >= 'a' && ch <= 'z') ch -= 32;
            char label[2] = {ch, 0};
            ui_fill(x, y, 80, 46, key == i ? FOCUS : PANEL);
            ui_text_box(x + 28, y + 10, 42, 30, 24, key == i ? INK : TEXT, label);
        }
        for (unsigned i = 0; i < 4; ++i) {
            if (i == 1 && !multiline) continue;
            int x = 36 + i * 224;
            ui_fill(x, 416, 214, 46, key == 40 + i ? FOCUS : PANEL);
            ui_text_box(x + 20, 428, 180, 28, 20, key == 40 + i ? INK : TEXT, actions[i]);
        }
        ui_text_box(30, 480, 904, 28, 18, GOLD, "Cross input    Circle delete    L/R caret    Start keep");
        ui_text_box(30, 510, 904, 26, 16, TEXT, "Select symbols    Square shift    Triangle caps    Choose Cancel to discard");
        ui_present();
        if (sceCtrlPeekBufferPositive(0, &pad, 1) < 0) { log_error("Keyboard controller read failed"); return false; }
        uint32_t held = pad.buttons;
        if (pad.ly < 40) held |= SCE_CTRL_UP;
        if (pad.ly > 215) held |= SCE_CTRL_DOWN;
        if (pad.lx < 40) held |= SCE_CTRL_LEFT;
        if (pad.lx > 215) held |= SCE_CTRL_RIGHT;
        uint32_t p = held & ~previous;
        uint32_t repeat = held & (SCE_CTRL_UP | SCE_CTRL_DOWN | SCE_CTRL_LEFT | SCE_CTRL_RIGHT |
                                  SCE_CTRL_CIRCLE | SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER);
        uint64_t now = sceKernelGetProcessTimeWide();
        if (repeat != last_held) { last_held = repeat; repeat_at = now + 320000; }
        else if (repeat && now >= repeat_at) { p |= repeat; repeat_at = now + 85000; }
        previous = held;
        if ((p & SCE_CTRL_CROSS) && key == 43) { log_write("Keyboard cancelled: %s", title); return false; }
        if ((p & SCE_CTRL_START) || ((p & SCE_CTRL_CROSS) && key == 42)) {
            memcpy(target, s, len + 1); log_write("Keyboard kept: %s bytes=%u", title, (unsigned)len); return true;
        }
        if (p & SCE_CTRL_SELECT) { page ^= 1; key = 0; }
        else if (p & SCE_CTRL_SQUARE) shift = !shift;
        else if (p & SCE_CTRL_TRIANGLE) { caps = !caps; shift = false; }
        else if (p & SCE_CTRL_LTRIGGER) caret = before(s, caret);
        else if (p & SCE_CTRL_RTRIGGER) caret = after(s, caret);
        else if (p & SCE_CTRL_CIRCLE) {
            size_t at = before(s, caret);
            memmove(s + at, s + caret, len - caret + 1); len -= caret - at; caret = at;
        } else if ((p & SCE_CTRL_CROSS) && len + 1 < capacity) {
            char ch = key == 40 ? ' ' : key == 41 ? '\n' : keys[key];
            if (caps != shift && ch >= 'a' && ch <= 'z') ch -= 32;
            memmove(s + caret + 1, s + caret, len - caret + 1);
            s[caret++] = ch; ++len; shift = false;
        } else if (p & SCE_CTRL_CROSS) log_warn("Keyboard byte limit: %s capacity=%u", title, (unsigned)capacity);
        else if (p & SCE_CTRL_LEFT) { if (key && key != 40) --key; if (key == 41 && !multiline) --key; }
        else if (p & SCE_CTRL_RIGHT) { if (key + 1 < count || (key >= 40 && key < 43)) ++key; if (key == 41 && !multiline) ++key; }
        else if (p & SCE_CTRL_UP) {
            if (key >= 40) { key = 31 + (key - 40) * 2; if (key >= count) key = count - 1; }
            else key = key >= 10 ? key - 10 : 40;
        } else if (p & SCE_CTRL_DOWN) {
            if (key + 10 < count) key += 10;
            else if (key < 40) key = 40 + (key % 10 >= 8 ? 3 : key % 10 >= 6 ? 2 : multiline && key % 10 >= 3);
        }
    }
}
