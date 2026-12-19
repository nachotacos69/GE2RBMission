#ifndef GE2RB_GAME_DATA_H
#define GE2RB_GAME_DATA_H
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#ifndef PATCH_OUTPUT_DIR
#define PATCH_OUTPUT_DIR "ux0:rePatch/PCSE00789"
#endif
#ifndef DATA_DIR
#define DATA_DIR "ux0:data/GE2RBMission"
#endif

/* Decrypted read-only installed view for ux0:app/PCSE00789 + ux0:patch/PCSE00789.
 * On emulators/host builds where the mount is unavailable, the already
 * decrypted ux0:app/PCSE00789 tree is used as a read-only fallback. */
bool game_data_mount(char *message, unsigned capacity);
void game_data_unmount(void);
bool game_data_path(char *path, unsigned capacity, const char *relative);
bool game_data_open_read(const char *relative, FILE **out, char *opened, unsigned opened_cap);

#endif
