#ifndef GE2RB_BGM_H
#define GE2RB_BGM_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char name[64];
    char label[64];
    char path[96];
    uint32_t loop_start, loop_end;
} RbBgm;

typedef struct {
    uint32_t id;
    int16_t progress;
    int16_t tracks[5];
    char name[96];
} RbBgmSet;

bool bgm_load(void);
unsigned bgm_count(void);
const RbBgm *bgm_at(unsigned id);
unsigned bgm_set_count(void);
const RbBgmSet *bgm_set_at(unsigned index);

#endif
