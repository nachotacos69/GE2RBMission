#ifndef GE2_VITA_UI_H
#define GE2_VITA_UI_H

#include <stdint.h>
#include <stdbool.h>

void ui_init(void);
void ui_begin(void);
void ui_reset_cache(void);
void ui_present(void);
void ui_loading(const char *message, unsigned current, unsigned total);
void ui_compile_progress(const char *phase, unsigned current, unsigned total,
                         unsigned elapsed_sec, bool cancellable);
void ui_shutdown(void);
int ui_font_ready(void);
int ui_load_maps(const char *path);
int ui_load_controls(const char *path);
int ui_load_icons(const char *path);
void ui_button(unsigned button, int x, int y, int size);
const char *ui_map_name(unsigned field);
void ui_map(unsigned field, int x, int y, int width);
int ui_icons_ready(void);
void ui_icon(unsigned frame, int x, int y, int width, int height);
typedef struct { unsigned draws, glyphs, uploads, vertices; } UiStats;
UiStats ui_stats(void);
void ui_fill(float x, float y, float width, float height, uint32_t rgba);
void ui_text(float x, float y, float scale, uint32_t rgba, const char *text);
void ui_text_box(int x, int y, int width, int height, unsigned pixels, uint32_t rgba, const char *text);
void ui_text_box_scroll(int x, int y, int width, int height, unsigned pixels, uint32_t rgba, const char *text, unsigned skip);

#endif
