#ifndef GE2_VITA_LOG_H
#define GE2_VITA_LOG_H

int log_open(const char *directory);
void log_write(const char *format, ...) __attribute__((format(printf, 1, 2)));
void log_warn(const char *format, ...) __attribute__((format(printf, 1, 2)));
void log_error(const char *format, ...) __attribute__((format(printf, 1, 2)));
void log_debug(const char *format, ...) __attribute__((format(printf, 1, 2)));
void log_close(void);

#endif
