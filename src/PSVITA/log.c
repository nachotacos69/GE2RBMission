#include "log.h"

#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

static FILE *output;

int log_open(const char *directory)
{
    char current[192], previous[192];
    sceIoMkdir(directory, 0777);
    snprintf(current, sizeof(current), "%s/logs", directory);
    sceIoMkdir(current, 0777);
    snprintf(current, sizeof(current), "%s/logs/editor.log", directory);
    snprintf(previous, sizeof(previous), "%s/logs/editor.previous.log", directory);
    if (access(current, F_OK) == 0) {
        remove(previous);
        rename(current, previous);
    }
    output = fopen(current, "w");
    if (output) setvbuf(output, NULL, _IONBF, 0);
    return output != NULL;
}

static void write_level(const char *level, const char *format, va_list args)
{
    if (!output) return;
    uint64_t now = sceKernelGetProcessTimeWide();
    fprintf(output, "[%llu.%03u] %-5s ", (unsigned long long)(now / 1000000), (unsigned)(now / 1000 % 1000), level);
    vfprintf(output, format, args);
    fputc('\n', output);
    fflush(output);
}

#define LOGGER(name, level) \
    void name(const char *format, ...) { \
        va_list args; va_start(args, format); \
        write_level(level, format, args); va_end(args); \
    }
LOGGER(log_write, "INFO")
LOGGER(log_warn, "WARN")
LOGGER(log_error, "ERROR")
LOGGER(log_debug, "DEBUG")

void log_close(void)
{
    if (output) fclose(output);
    output = NULL;
}
