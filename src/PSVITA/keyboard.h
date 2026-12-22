#ifndef GE2_VITA_KEYBOARD_H
#define GE2_VITA_KEYBOARD_H

#include <stdbool.h>
#include <stddef.h>

/* US QWERTY on-screen keyboard, rendered by vitaGL. Cancel never changes the caller. */
bool keyboard(const char *title, char *text, size_t capacity, bool multiline);

#endif
