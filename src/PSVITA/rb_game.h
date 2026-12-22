#ifndef GE2RB_GAME_H
#define GE2RB_GAME_H

#include "rb_format.h"
#include <stdio.h>

typedef struct {
    FILE *package, *patch;
    int package_fd, patch_fd;
    uint8_t *sys_buf, *menu_buf, *game_buf, *base_buf, *db_buf;
    size_t sys_size, menu_size, game_size, base_size, db_size;
    RbRes sys_res, menu_res, game_res, base_res, db_res;
    bool opened;
} RbGame;

bool rb_game_open(RbGame *game, char *error, size_t error_cap);
void rb_game_close(RbGame *game);

bool rb_game_kst(RbGame *game, uint8_t *kst_data[RB_LOCALES], size_t kst_sizes[RB_LOCALES],
                 RbKst docs[RB_LOCALES], char *error, size_t error_cap);

typedef struct {
    uint8_t *module_buf;
    size_t module_size;
    RbRes res;
    uint8_t *tr2_data[RB_LOCALES];
    size_t tr2_size[RB_LOCALES];
    RbTr2 tr2[RB_LOCALES];
    unsigned rows;
    uint32_t ids[RB_MAX_ENEMIES];
    char internal[RB_MAX_ENEMIES][64];
    char model[RB_MAX_ENEMIES][64];
    char display[RB_MAX_ENEMIES][RB_LOCALES][64];
} RbEnemies;

bool rb_game_enemies_load(RbGame *game, uint16_t mission_id, RbEnemies *out,
                          char *error, size_t error_cap);
void rb_game_enemies_free(RbEnemies *enemies);

typedef struct {
    uint8_t *data;
    size_t size;
    RbTr2 tr2;
    bool present;
} RbEncTable;

typedef struct {
    uint8_t *module_buf;
    size_t module_size;
    RbRes res;
    uint16_t mission_id;
    RbEncTable tab[RB_TABLE_COUNT];
    char labels[RB_TABLE_COUNT][160];
    unsigned volume_count;
    char volumes[48][64];
    unsigned class_count;
    char class_display[RB_MAX_ENEMIES][64];
    char class_internal[RB_MAX_ENEMIES][64];
    char class_model[RB_MAX_ENEMIES][64];
    bool bgm_present;
    uint32_t bgm[5];
    unsigned reserve_points;  /* 48 / Parameter_tbl[1]; 0 = no reserve pool */
    bool entry_points_present;
    unsigned entry_point_count;
    char entry_points[RB_SPAWN_POINTS][RB_SPAWN_NAME]; /* group-6 StartVolumeName_str */
    /* Live quest_flow preview mapping. View IDs are the final compacted row
     * IDs shown in the UI and written on build; source IDs identify the
     * stock/synthetic row used by project overrides. */
    uint8_t quest_view_to_source[256];
    uint8_t quest_source_to_view[256];
    uint8_t quest_source_present[256];
} RbEncounter;


typedef struct {
    uint8_t kind;            /* 0 original class, 1 donor replacement/add */
    uint8_t old_class;
    uint16_t donor_mission, donor_class;
    char internal[64];
    char display[64];
    char model[64];
    uint8_t family;
    uint8_t limit;
} RbClassOption;

bool rb_game_class_options(RbGame *game, uint16_t module_mission, const RbEdit *edit,
                           RbClassOption *out, unsigned capacity, unsigned *count,
                           char *error, size_t error_cap);

typedef struct {
    uint16_t id;
    char name[96];
    char description[256];
    uint8_t effect_count;
    uint16_t effect_id[3];
    RbLsdDevice device;
} RbLsdChoice;

bool rb_game_lsd_devices(RbGame *game, RbLsdChoice **out, unsigned *count,
                         char *error, size_t error_cap);
void rb_game_lsd_devices_free(RbLsdChoice *list);
bool rb_game_mission_lsd(RbGame *game, uint16_t mission_id, uint16_t out[2],
                         char *error, size_t error_cap);

typedef void (*RbLoadProgressFn)(void *user, const char *phase, unsigned current, unsigned total);
void rb_game_set_load_progress(RbLoadProgressFn fn, void *user);

typedef struct {
    uint16_t id;
    uint8_t type;
    char name[80];
} RbArticle;

bool rb_game_articles(RbGame *game, RbArticle **out, unsigned *count,
                      char *error, size_t error_cap);
void rb_game_articles_free(RbArticle *list);
bool rb_game_mission_rewards(RbGame *game, uint16_t mission_id, uint16_t ids[32],
                             uint8_t weights[32], uint8_t quantities[32], uint8_t extra[32],
                             char *error, size_t error_cap);
bool rb_game_mission_icons(RbGame *game, uint16_t mission_id, uint16_t *count,
                           uint16_t icons[RB_MAX_ICONS], char *error, size_t error_cap);
bool rb_game_mission_enemy_icons(RbGame *game, uint16_t mission_id, uint8_t *count,
                                 uint8_t icons[5], char *error, size_t error_cap);
bool rb_game_mission_player_count(RbGame *game, uint16_t mission_id, uint8_t *player_count,
                                  char *error, size_t error_cap);
void rb_game_encounter_apply_scope(RbEncounter *enc, const RbEdit *edit,
                                   uint16_t donor_mission, uint16_t donor_class);

bool rb_game_encounter_load(RbGame *game, uint16_t mission_id, RbEncounter *out,
                            char *error, size_t error_cap);
void rb_game_encounter_apply_view(RbEncounter *enc, const RbEdit *edit);
uint32_t rb_game_quest_source_id(const RbEncounter *enc, uint32_t view_id);
uint32_t rb_game_quest_view_id(const RbEncounter *enc, uint32_t source_id);
uint32_t rb_game_quest_next_source_id(const RbEncounter *enc);
void rb_game_encounter_free(RbEncounter *enc);

typedef struct {
    void (*progress)(void *user, const char *phase, unsigned current, unsigned total, bool cancellable);
    void *user;
    volatile int *cancel;
} RbBuildHooks;
bool rb_game_build(RbGame *game, const RbEdit *edits, unsigned edit_count,
                   char *message, size_t message_cap);
bool rb_game_build_ex(RbGame *game, const RbEdit *edits, unsigned edit_count,
                      const RbBuildHooks *hooks, char *message, size_t message_cap);

#endif
