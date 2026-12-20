#ifndef GE2RB_ENEMY_DB_H
#define GE2RB_ENEMY_DB_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint16_t donor;
    uint16_t class_id;
    uint8_t field, family, genus, limit;
    uint32_t hp[4];
    char behavior[40];
    char display[64];
    char model[48];
} RbEnemyRecord;

typedef void (*EnemyDbProgressFn)(void *user, const char *phase, unsigned current, unsigned total);
void enemy_db_set_progress(EnemyDbProgressFn fn, void *user);
bool enemy_db_load(void);
unsigned enemy_db_count(void);
const RbEnemyRecord *enemy_db_at(unsigned index);

#endif
