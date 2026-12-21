#include "ui.h"
#include "log.h"

#include <vitaGL.h>
#include <psp2/pvf.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include <stddef.h>

enum { ATLAS = 2048, CELL = 32, COLUMNS = ATLAS / CELL, CACHE = COLUMNS * COLUMNS - 1,
       HASH = 8192, MAX_VERTICES = 32766, MAX_RUNS = 128 };
#ifndef DATA_DIR
#define DATA_DIR "ux0:data/GE2RBMission"
#endif
typedef struct { unsigned code, pixels; int left, top, advance; } Glyph;
static Glyph glyphs[CACHE];
static unsigned glyph_count;
static GLuint atlas;
static ScePvfLibId font_library;
static ScePvfFontId latin, japanese;
static uint8_t *game_font_data;
static unsigned game_font_size;
static unsigned latin_size, japanese_size;
static unsigned short glyph_index[HASH];
static uint8_t coverage_atlas[ATLAS * ATLAS];
static unsigned dirty_first, dirty_end;
typedef struct { float x, y, u, v; uint32_t color; } Vertex;
typedef struct { GLuint texture; unsigned first, count; } Run;
static Vertex vertices[MAX_VERTICES];
static Run runs[MAX_RUNS];
static unsigned vertex_count, run_count;
static UiStats stats;
static GLuint map_atlas;
static GLuint control_atlas;
static GLuint icon_atlas;
static unsigned icon_count, icon_frame_w, icon_frame_h, icon_cols, icon_atlas_w, icon_atlas_h;
static int map_pictures[72];
static char map_names[72][88];

static void quad(GLuint texture, float x, float y, float w, float h,
                 float u, float v, float uw, float vh, uint32_t color)
{
    if (vertex_count + 6 > MAX_VERTICES || run_count == MAX_RUNS) return;
    if (!run_count || runs[run_count - 1].texture != texture)
        runs[run_count++] = (Run){texture, vertex_count, 0};
    Vertex *out = vertices + vertex_count;
    out[0] = (Vertex){x, y, u, v, color};
    out[1] = (Vertex){x + w, y, u + uw, v, color};
    out[2] = (Vertex){x + w, y + h, u + uw, v + vh, color};
    out[3] = out[0]; out[4] = out[2];
    out[5] = (Vertex){x, y + h, u, v + vh, color};
    vertex_count += 6;
    runs[run_count - 1].count += 6;
}

static void *font_alloc(void *user, unsigned size) { (void)user; return malloc(size); }
static void *font_realloc(void *user, void *ptr, unsigned size) { (void)user; return realloc(ptr, size); }
static void font_free(void *user, void *ptr) { (void)user; free(ptr); }

int ui_font_ready(void) { return latin && japanese; }

static void fonts_init(void)
{
    ScePvfError error = 0;
    ScePvfInitRec init = {NULL, 2, NULL, NULL, font_alloc, font_realloc, font_free};
    font_library = scePvfNewLib(&init, &error);
    log_write("PVF library=%p error=0x%08x", (void *)font_library, (unsigned)error);
    if (!font_library || error) return;
    scePvfSetEM(font_library, 72.0f / (10.125f * 128.0f));
    scePvfSetResolution(font_library, 128, 128);
    ScePvfFontStyleInfo style = {0};
    style.languageCode = SCE_PVF_LANGUAGE_LATIN;
    int index = scePvfFindOptimumFont(font_library, &style, &error);
    if (!error) latin = scePvfOpen(font_library, index, 0, &error);
    style.languageCode = SCE_PVF_LANGUAGE_J;
    index = scePvfFindOptimumFont(font_library, &style, &error);
    if (!error) japanese = scePvfOpen(font_library, index, 0, &error);
    FILE *file = fopen(DATA_DIR "/game-font.pgf", "rb");
    if (file && !fseek(file, 0, SEEK_END)) {
        long length = ftell(file);
        if (length > 0 && length <= 8 * 1024 * 1024) {
            rewind(file);
            game_font_data = malloc((size_t)length);
            if (game_font_data && fread(game_font_data, 1, (size_t)length, file) == (size_t)length) {
                game_font_size = (unsigned)length;
                ScePvfFontId game_font = scePvfOpenUserMemory(font_library, game_font_data, game_font_size, &error);
                if (game_font && !error) {
                    if (japanese) scePvfClose(japanese);
                    japanese = game_font;
                    log_write("Loaded game PGF: %u bytes", game_font_size);
                } else log_write("Game PGF rejected by PVF: 0x%08x", (unsigned)error);
            }
        }
        fclose(file);
    } else {
        if (file) fclose(file);
        log_write("Game PGF unavailable; using system Japanese font");
    }
    log_write("PVF latin=%p japanese=%p error=0x%08x", (void *)latin, (void *)japanese, (unsigned)error);
}

void ui_shutdown(void)
{
    if (atlas) glDeleteTextures(1, &atlas);
    if (map_atlas) glDeleteTextures(1, &map_atlas);
    if (control_atlas) glDeleteTextures(1, &control_atlas);
    if (icon_atlas) glDeleteTextures(1, &icon_atlas);
    if (latin) scePvfClose(latin);
    if (japanese) scePvfClose(japanese);
    if (font_library) scePvfDoneLib(font_library);
    free(game_font_data);
}

static unsigned utf8(const char **text)
{
    const unsigned char *p = (const unsigned char *)*text;
    unsigned value = *p++, count = 0;
    if (value >= 0xf0) { value &= 7; count = 3; }
    else if (value >= 0xe0) { value &= 15; count = 2; }
    else if (value >= 0xc0) { value &= 31; count = 1; }
    while (count--) {
        if ((*p & 0xc0) != 0x80) { value = '?'; break; }
        value = (value << 6) | (*p++ & 63);
    }
    *text = (const char *)p;
    return value <= 65535 ? value : '?';
}

static Glyph *glyph(unsigned code, unsigned pixels)
{
    unsigned bucket = (code * 2654435761u + pixels * 97) & (HASH - 1);
    while (glyph_index[bucket]) {
        Glyph *found = glyphs + glyph_index[bucket] - 1;
        if (found->code == code && found->pixels == pixels) return found;
        bucket = (bucket + 1) & (HASH - 1);
    }
    if (glyph_count == CACHE) return NULL;
    ScePvfFontId font = code < 128 ? latin : japanese;
    if (!font) return NULL;
    unsigned *current_size = code < 128 ? &latin_size : &japanese_size;
    if (*current_size != pixels) {
        float points = pixels * 72.0f / 128.0f;
        if (scePvfSetCharSize(font, points, points) < 0) return NULL;
        /* Measure a reference glyph so PVF's EM/resolution conventions cannot
         * leave a font tiny or clipped. Rasterize once at its actual size. */
        ScePvfCharInfo reference;
        if (scePvfGetCharInfo(font, code < 128 ? 'M' : 0x56fd, &reference) < 0 ||
            reference.glyphMetrics.height64 <= 0) return NULL;
        float height = reference.glyphMetrics.height64 / 64.0f;
        float target = pixels * (code < 128 ? 0.75f : 0.90f);
        points *= target / height;
        if (scePvfSetCharSize(font, points, points) < 0) return NULL;
        *current_size = pixels;
    }
    ScePvfCharInfo info;
    if (scePvfGetCharInfo(font, code, &info) < 0) return NULL;
    int left = info.glyphMetrics.horizontalBearingX64 / 64;
    int top = info.glyphMetrics.horizontalBearingY64 / 64;
    uint8_t coverage[CELL * CELL] = {0};
    ScePvfUserImageBufferRec image = {
        SCE_PVF_USERIMAGE_DIRECT8, -info.glyphMetrics.horizontalBearingX64,
        info.glyphMetrics.horizontalBearingY64, {CELL, CELL}, CELL, 0, coverage
    };
    if (scePvfGetCharGlyphImage(font, code, &image) < 0) return NULL;
    unsigned slot = glyph_count++;
    glyphs[slot] = (Glyph){code, pixels, left, top, info.glyphMetrics.horizontalAdvance64 / 64};
    glyph_index[bucket] = slot + 1;
    unsigned ax = (slot % COLUMNS) * CELL, ay = (slot / COLUMNS) * CELL;
    for (unsigned row = 0; row < CELL; ++row)
        memcpy(coverage_atlas + (ay + row) * ATLAS + ax, coverage + row * CELL, CELL);
    if (ay < dirty_first) dirty_first = ay;
    if (ay + CELL > dirty_end) dirty_end = ay + CELL;
    ++stats.glyphs;
    return glyphs + slot;
}

static int draw_glyph(int x, int y, unsigned pixels, uint32_t rgba, unsigned code)
{
    Glyph *g = glyph(code, pixels);
    if (!g) return (int)pixels;
    unsigned slot = (unsigned)(g - glyphs);
    float u = (slot % COLUMNS) / (float)COLUMNS, v = (slot / COLUMNS) / (float)COLUMNS;
    x += g->left; y += (int)pixels - g->top;
    quad(atlas, x, y, CELL, CELL, u, v, 1.0f / COLUMNS, 1.0f / COLUMNS, rgba);
    return g->advance;
}

static void texture_parameters(void)
{
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static uint32_t little32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int ui_load_maps(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file) { log_write("Map atlas unavailable: %s", path); return 0; }
    uint8_t header[44];
    const unsigned tile_w = 384, tile_h = 96, tiles = 30, cols = 4, rows = 8, fields = 72;
    const unsigned aw = 2048, ah = 1024;
    const unsigned payload = fields * 2 + aw * ah * 4;
    if (fread(header, 1, sizeof(header), file) != sizeof(header) || memcmp(header, "GE2RBM01", 8)) {
        fclose(file); log_write("Invalid GE2RB map atlas header"); return 0;
    }
    if (little32(header + 8) != tile_w || little32(header + 12) != tile_h ||
        little32(header + 16) != tiles || little32(header + 20) != cols ||
        little32(header + 24) != rows || little32(header + 28) != fields ||
        little32(header + 32) != aw || little32(header + 36) != ah) {
        fclose(file); log_write("Unexpected GE2RB map atlas geometry"); return 0;
    }
    uint8_t *data = malloc(payload);
    int ok = data && fread(data, 1, payload, file) == payload && fgetc(file) == EOF;
    fclose(file);
    if (ok) {
        uint32_t sum = 2166136261u;
        for (unsigned i = 0; i < payload; ++i) sum = (sum ^ data[i]) * 16777619u;
        ok = sum == little32(header + 40);
    }
    if (ok) {
        for (unsigned i = 0; i < fields; ++i) {
            int16_t pic = (int16_t)(data[i * 2] | (uint16_t)data[i * 2 + 1] << 8);
            map_pictures[i] = pic;
            map_names[i][0] = 0;
            if (pic < -1 || pic >= (int)tiles) ok = 0;
        }
    }
    if (ok) {
        glGenTextures(1, &map_atlas);
        glBindTexture(GL_TEXTURE_2D, map_atlas);
        texture_parameters();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, aw, ah, 0, GL_RGBA, GL_UNSIGNED_BYTE, data + fields * 2);
        ok = glGetError() == GL_NO_ERROR;
        if (!ok) { glDeleteTextures(1, &map_atlas); map_atlas = 0; }
    }
    free(data);
    log_write("Map atlas %s: %s", ok ? "loaded (30 wallpapers)" : "rejected", path);
    return ok;
}

int ui_load_controls(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file) { log_write("Control texture atlas unavailable: %s", path); return 0; }
    uint8_t header[24];
    const unsigned size = 256 * 32 * 4;
    if (fread(header, 1, sizeof(header), file) != sizeof(header) ||
        memcmp(header, "GE2BTN02", 8) || little32(header + 8) != 6 ||
        little32(header + 12) != 32 || little32(header + 16) != 32) {
        fclose(file); log_write("Invalid control texture header"); return 0;
    }
    uint8_t *data = malloc(size);
    int ok = data && fread(data, 1, size, file) == size && fgetc(file) == EOF;
    fclose(file);
    uint32_t sum = 2166136261u;
    for (unsigned i = 0; ok && i < size; ++i) sum = (sum ^ data[i]) * 16777619u;
    ok = ok && sum == little32(header + 20);
    if (ok) {
        glGenTextures(1, &control_atlas); glBindTexture(GL_TEXTURE_2D, control_atlas);
        texture_parameters();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
        ok = glGetError() == GL_NO_ERROR;
        if (!ok) { glDeleteTextures(1, &control_atlas); control_atlas = 0; }
    }
    free(data);
    log_write("Control texture atlas %s: %s", ok ? "loaded (6 Trg_ textures)" : "rejected", path);
    return ok;
}

int ui_load_icons(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file) { log_write("Enemy icon atlas unavailable: %s", path); return 0; }
    uint8_t header[40];
    if (fread(header, 1, sizeof(header), file) != sizeof(header) || memcmp(header, "GE2ICN01", 8)) {
        fclose(file); log_write("Invalid GE2RB enemy icon atlas header"); return 0;
    }
    unsigned version = little32(header + 8), count = little32(header + 12);
    unsigned tw = little32(header + 16), th = little32(header + 20);
    unsigned cols = little32(header + 24), aw = little32(header + 28), ah = little32(header + 32);
    if (version != 1 || !count || count > 255 || tw != 96 || th != 44 || !cols ||
        aw > 2048 || ah > 2048 || (uint64_t)aw * ah > 4 * 1024 * 1024) {
        fclose(file); log_write("Unsupported GE2RB enemy icon atlas geometry"); return 0;
    }
    size_t payload = (size_t)aw * ah * 4;
    uint8_t *data = malloc(payload);
    int ok = data && fread(data, 1, payload, file) == payload && fgetc(file) == EOF;
    fclose(file);
    if (ok) {
        uint32_t sum = 2166136261u;
        for (size_t i = 0; i < payload; ++i) sum = (sum ^ data[i]) * 16777619u;
        ok = sum == little32(header + 36);
    }
    if (ok) {
        glGenTextures(1, &icon_atlas);
        glBindTexture(GL_TEXTURE_2D, icon_atlas);
        texture_parameters();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)aw, (GLsizei)ah, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, data);
        ok = glGetError() == GL_NO_ERROR;
        if (!ok) { glDeleteTextures(1, &icon_atlas); icon_atlas = 0; }
        else {
            icon_count = count; icon_frame_w = tw; icon_frame_h = th;
            icon_cols = cols; icon_atlas_w = aw; icon_atlas_h = ah;
        }
    }
    free(data);
    log_write("Enemy icon atlas %s: %s (%u Aragami cards)", ok ? "loaded" : "rejected", path,
              ok ? icon_count : 0u);
    return ok;
}

void ui_button(unsigned button, int x, int y, int size)
{
    if (!control_atlas || button >= 6) return;
    quad(control_atlas, x, y, size, size, button / 8.0f, 0, 1.0f / 8.0f, 1, 0xffffffff);
}

void ui_loading(const char *message, unsigned current, unsigned total)
{
    ui_begin();
    ui_text_box(70, 142, 820, 48, 28, 0xfff7e6d5, "GE2RB Mission Editor");
    ui_text_box(70, 212, 820, 60, 22, 0xffc0db52, message);
    ui_fill(70, 302, 820, 12, 0xff2f1f15);
    if (total) ui_fill(70, 302, 820.0f * current / total, 12, 0xffc0db52);
    char value[64];
    snprintf(value, sizeof(value), "%u%%", total ? (unsigned)(100ull * current / total) : 0);
    ui_text_box(70, 340, 820, 32, 20, 0xffbba392, value);
    ui_present();
}

void ui_compile_progress(const char *phase, unsigned current, unsigned total,
                         unsigned elapsed_sec, bool cancellable)
{
    ui_begin();
    ui_text_box(70, 112, 820, 48, 28, 0xfff7e6d5, "GE2RB Mission Editor — Build");
    ui_text_box(70, 174, 820, 70, 21, 0xffc0db52, phase && phase[0] ? phase : "Preparing build...");
    ui_fill(70, 274, 820, 14, 0xff2f1f15);
    if (total) ui_fill(70, 274, 820.0f * (current > total ? total : current) / total, 14, 0xffc0db52);
    char text[200];
    snprintf(text, sizeof(text), "%u%%   Elapsed %um %02us", total ? (unsigned)(100ull * (current > total ? total : current) / total) : 0,
             elapsed_sec / 60, elapsed_sec % 60);
    ui_text_box(70, 312, 820, 32, 21, 0xffbba392, text);
    if (current > 0 && total > current) {
        unsigned remain = (unsigned)((unsigned long long)elapsed_sec * (total - current) / current);
        snprintf(text, sizeof(text), "Estimated remaining: %um %02us", remain / 60, remain % 60);
    } else {
        snprintf(text, sizeof(text), "Staged output is only published after every resource verifies.");
    }
    ui_text_box(70, 356, 820, 32, 18, 0xffbba392, text);
    ui_text_box(70, 420, 820, 68, 18, 0xffbba392,
                cancellable ? "Circle: cancel this build and keep the previous rePatch output.\nSaved drafts remain untouched in project.bin."
                            : "Publishing verified output. Please wait and do not power off.");
    ui_present();
}

const char *ui_map_name(unsigned field)
{
    return field < 72 && map_names[field][0] ? map_names[field] : "Field";
}

void ui_map(unsigned field, int x, int y, int width)
{
    if (map_atlas && field < 72 && map_pictures[field] >= 0) {
        unsigned picture = (unsigned)map_pictures[field];
        /* The atlas is 2048x1024 but tiles are 384x96 at 4x8 grid (not
         * 2048-wide tiles).  Use exact pixel UVs so one banner is shown. */
        const float aw = 2048.0f, ah = 1024.0f, tw = 384.0f, th = 96.0f;
        quad(map_atlas, x, y, width, width / 4.0f,
             (picture % 4) * (tw / aw), (picture / 4) * (th / ah),
             tw / aw, th / ah, 0xffffffff);
    } else {
        ui_fill(x, y, width, width / 4.0f, 0xff2f1f15);
        ui_text(x + 8, y + 8, 2, 0xffbba392, "Map preview unavailable");
    }
}

int ui_icons_ready(void) { return icon_atlas != 0; }

void ui_icon(unsigned frame, int x, int y, int width, int height)
{
    if (icon_atlas && frame < icon_count) {
        float u = (float)(frame % icon_cols) * icon_frame_w / icon_atlas_w;
        float v = (float)(frame / icon_cols) * icon_frame_h / icon_atlas_h;
        float uw = (float)icon_frame_w / icon_atlas_w;
        float vh = (float)icon_frame_h / icon_atlas_h;
        quad(icon_atlas, (float)x, (float)y, (float)width, (float)height, u, v, uw, vh, 0xffffffff);
    } else {
        ui_fill((float)x, (float)y, (float)width, (float)height, 0xff2f1f15);
        ui_text((float)x + 4, (float)y + height * 0.25f, 1.0f, 0xffbba392, "NO ICON");
    }
}

void ui_init(void)
{
    glViewport(0, 0, 960, 544);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthof(0.0f, 960.0f, 544.0f, 0.0f, -1.0f, 1.0f);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_TEXTURE_2D);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glGenTextures(1, &atlas);
    glBindTexture(GL_TEXTURE_2D, atlas);
    texture_parameters();
    coverage_atlas[ATLAS * ATLAS - 1] = 255;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, ATLAS, ATLAS, 0, GL_ALPHA, GL_UNSIGNED_BYTE, coverage_atlas);
    dirty_first = ATLAS; dirty_end = 0;
    fonts_init();
    log_write("Renderer: batched triangles, %u glyph slots, GL error=0x%x", CACHE, glGetError());
}

static void cache_clear(void)
{
    glFinish();
    glyph_count = 0;
    memset(glyph_index, 0, sizeof(glyph_index));
    memset(glyphs, 0, sizeof(glyphs));
    memset(coverage_atlas, 0, sizeof(coverage_atlas));
    coverage_atlas[ATLAS * ATLAS - 1] = 255;
    latin_size = japanese_size = 0;
    /* Force a complete atlas upload on the next present so stale glyph
     * cells can never survive a cache recycle/build transition. */
    dirty_first = 0;
    dirty_end = ATLAS;
}

void ui_reset_cache(void)
{
    cache_clear();
}

void ui_begin(void)
{
    if (glyph_count > CACHE - 512) {
        cache_clear();
        log_write("Font cache recycled");
    }
    stats = (UiStats){0};
    vertex_count = run_count = 0;
    glClearColor(0.035f, 0.047f, 0.070f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glLoadIdentity();
}

void ui_present(void)
{
    if (dirty_end > dirty_first) {
        glBindTexture(GL_TEXTURE_2D, atlas);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, dirty_first, ATLAS, dirty_end - dirty_first,
                        GL_ALPHA, GL_UNSIGNED_BYTE, coverage_atlas + dirty_first * ATLAS);
        ++stats.uploads;
        dirty_first = ATLAS; dirty_end = 0;
    }
    glVertexPointer(2, GL_FLOAT, sizeof(Vertex), &vertices[0].x);
    glTexCoordPointer(2, GL_FLOAT, sizeof(Vertex), &vertices[0].u);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(Vertex), &vertices[0].color);
    for (unsigned i = 0; i < run_count; ++i) {
        glBindTexture(GL_TEXTURE_2D, runs[i].texture);
        glDrawArrays(GL_TRIANGLES, runs[i].first, runs[i].count);
        ++stats.draws;
    }
    stats.vertices = vertex_count;
    vglSwapBuffers(GL_FALSE);
}

UiStats ui_stats(void) { return stats; }

void ui_fill(float x, float y, float width, float height, uint32_t rgba)
{
    float white = (ATLAS - 0.5f) / ATLAS;
    quad(atlas, x, y, width, height, white, white, 0, 0, rgba);
}

static uint8_t glyph_row(char ch, unsigned row)
{
    static const uint8_t digits[10][7] = {
        {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14},
        {14,17,1,2,4,8,31}, {30,1,1,14,1,1,30},
        {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
        {6,8,16,30,17,17,14}, {31,1,2,4,8,8,8},
        {14,17,17,14,17,17,14}, {14,17,17,15,1,2,12}
    };
    static const uint8_t letters[26][7] = {
        {14,17,17,31,17,17,17},{30,17,17,30,17,17,30},
        {14,17,16,16,16,17,14},{30,17,17,17,17,17,30},
        {31,16,16,30,16,16,31},{31,16,16,30,16,16,16},
        {14,17,16,23,17,17,15},{17,17,17,31,17,17,17},
        {14,4,4,4,4,4,14},{7,2,2,2,18,18,12},
        {17,18,20,24,20,18,17},{16,16,16,16,16,16,31},
        {17,27,21,21,17,17,17},{17,25,21,19,17,17,17},
        {14,17,17,17,17,17,14},{30,17,17,30,16,16,16},
        {14,17,17,17,21,18,13},{30,17,17,30,20,18,17},
        {15,16,16,14,1,1,30},{31,4,4,4,4,4,4},
        {17,17,17,17,17,17,14},{17,17,17,17,17,10,4},
        {17,17,17,21,21,21,10},{17,17,10,4,10,17,17},
        {17,17,10,4,4,4,4},{31,1,2,4,8,16,31}
    };
    if (row >= 7) return 0;
    if (ch >= '0' && ch <= '9') return digits[ch - '0'][row];
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    if (ch >= 'A' && ch <= 'Z') return letters[ch - 'A'][row];
    switch (ch) {
    case '-': return row == 3 ? 14 : 0;
    case '.': return row == 6 ? 4 : 0;
    case ':': return row == 2 || row == 5 ? 4 : 0;
    case '?': return row == 0 ? 14 : row == 1 || row == 2 ? 1 : row == 3 ? 6 : row == 6 ? 4 : 0;
    case '/': return (uint8_t)(1u << (row > 4 ? 4 : row + 1));
    case '>': return row == 2 ? 16 : row == 3 ? 8 : row == 4 ? 16 : 0;
    case '<': return row == 2 ? 1 : row == 3 ? 2 : row == 4 ? 1 : 0;
    default: return 0;
    }
}

void ui_text(float x, float y, float scale, uint32_t rgba, const char *text)
{
    if (ui_font_ready()) {
        unsigned pixels = (unsigned)lroundf(scale * 8.0f);
        if (pixels > 28) pixels = 28;
        for (; *text;) x += draw_glyph((int)x, (int)y, pixels, rgba, utf8(&text));
        return;
    }
    scale = fmaxf(1, roundf(scale));
    x = roundf(x); y = roundf(y);
    for (; *text; ++text, x += 6.0f * scale) {
        for (unsigned row = 0; row < 7; ++row) {
            uint8_t bits = glyph_row(*text, row);
            for (unsigned column = 0; column < 5; ++column) {
                if (bits & (1u << (4 - column)))
                    ui_fill(x + column * scale, y + row * scale, scale, scale, rgba);
            }
        }
    }
}

void ui_text_box(int x, int y, int width, int height, unsigned pixels, uint32_t rgba, const char *text)
{
    ui_text_box_scroll(x, y, width, height, pixels, rgba, text, 0);
}

void ui_text_box_scroll(int x, int y, int width, int height, unsigned pixels, uint32_t rgba, const char *text, unsigned skip)
{
    int start = x, end = y + height, top = y;
    y -= (int)skip * ((int)pixels + 7);
    while (*text && y + (int)pixels <= end) {
        unsigned code = utf8(&text);
        if (code == '\n') { x = start; y += pixels + 7; continue; }
        Glyph *g = ui_font_ready() ? glyph(code, pixels) : NULL;
        int advance = g ? g->advance : (int)pixels;
        if (x + advance > start + width) { x = start; y += pixels + 7; }
        if (y + (int)pixels > end) break;
        if (y < top) { x += advance; continue; }
        if (ui_font_ready()) draw_glyph(x, y, pixels, rgba, code);
        else {
            char fallback[2] = {code < 128 ? (char)code : '?', 0};
            ui_text(x, y, 2, rgba, fallback);
        }
        x += advance;
    }
}
