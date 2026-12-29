/* Build a supplied format-09 project without loading/saving it in the editor.
 * PATCH_OUTPUT_DIR is supplied by the runner and always lives under build/. */
#include "rb_game.h"
#include "project_format.h"
#include "log.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc != 2) return 1;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 1;
    bool ok = !fseek(f, 0, SEEK_END);
    long length = ok ? ftell(f) : -1;
    uint8_t *file = length >= 24 && length <= 4 * 1024 * 1024 ? malloc((size_t)length) : NULL;
    rewind(f);
    ok = file && fread(file, 1, (size_t)length, f) == (size_t)length;
    if (fclose(f)) ok = false;
    if (!ok || memcmp(file, "GE2RBD09", 8)) { free(file); return 1; }
    unsigned count = (unsigned)file[12] | (unsigned)file[13] << 8 |
                     (unsigned)file[14] << 16 | (unsigned)file[15] << 24;
    if (count > RB_MAX_EDITS) { free(file); return 1; }
    size_t raw_size = 0;
    RbEdit *edits = (RbEdit *)rb_project_unpack(file, (size_t)length, count, sizeof(RbEdit), &raw_size);
    free(file);
    if (!edits) return 1;
    for (unsigned i = 0; i < count; ++i)
        for (unsigned lang = 0; lang < RB_LOCALES; ++lang)
            for (unsigned field = 0; field < RB_STR_FIELDS; ++field)
                edits[i].str[lang][field][rb_string_caps[field] - 1] = 0;
    RbGame game;
    char message[256] = "";
    ok = rb_game_open(&game, message, sizeof(message));
    if (ok) {
        ok = rb_game_build(&game, edits, count, message, sizeof(message));
        rb_game_close(&game);
    }
    printf("Supplied project: %u drafts, %zu decoded bytes, build %s: %s\n",
           count, raw_size, ok ? "OK" : "FAILED", message);
    free(edits);
    return ok ? 0 : 1;
}

void log_write(const char *fmt, ...) { (void)fmt; }
void log_warn(const char *fmt, ...) { (void)fmt; }
void log_error(const char *fmt, ...) { (void)fmt; }
void log_debug(const char *fmt, ...) { (void)fmt; }
