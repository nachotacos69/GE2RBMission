#include "rb_game.h"
#include "rb_format.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_mission_strings(const RbKst docs[RB_LOCALES], uint16_t id, RbEdit *e)
{
    static char scratch[RB_LOCALES][RB_STR_FIELDS][RB_MAX_STR];
    for (int l = 0; l < RB_LOCALES; ++l)
        for (int f = 0; f < RB_STR_FIELDS; ++f) {
            const char *s = rb_kst_text(&docs[l], id, rb_string_offsets[f], scratch[l][f], sizeof(scratch[l][f]));
            snprintf(e->str[l][f], rb_string_caps[f], "%s", s);
        }
}

static uint16_t test_rd16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static uint32_t test_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void assert_stock_rows(const RbKst stock[RB_LOCALES], const RbKst built[RB_LOCALES])
{
    const uint16_t offsets[7] = {0x11c, 0x120, 0x124, 0x128, 0x12c, 0x130, 0x134};
    for (int l = 0; l < RB_LOCALES; ++l)
        for (uint32_t i = 0; i < stock[l].count; ++i) {
            const uint8_t *before = stock[l].data + stock[l].rows_off + (size_t)i * 312;
            const uint8_t *after = NULL;
            assert(rb_kst_row(&built[l], test_rd16(before), &after, NULL));
            assert(!rb_kst_row_is_custom_clone(&built[l], test_rd16(before)));
            assert(!memcmp(before, after, 0x11c));
            for (unsigned v = 0; v < 7; ++v) {
                const uint8_t *a = stock[l].data + test_rd32(before + offsets[v]);
                const uint8_t *b = built[l].data + test_rd32(after + offsets[v]);
                size_t size = 2 + (size_t)test_rd16(a) * (v < 2 ? 2 : 1);
                assert(!memcmp(a, b, size));
            }
        }
}

static void test_clone_survival_rebuild(const RbKst stock[RB_LOCALES])
{
    RbEdit *chain = calloc(8, sizeof(*chain));
    uint16_t refs[8];
    assert(chain);
    for (unsigned i = 0; i < 8; ++i) {
        chain[i].id = (uint16_t)(21313 + i); chain[i].donor = 21312;
        chain[i].is_clone = chain[i].kst_dirty = chain[i].meta_dirty = 1;
        chain[i].time = 2400; chain[i].type = 2; chain[i].variant = 4;
        chain[i].rank = 15; chain[i].field = 9;
        refs[i] = (uint16_t)(722 + i);
        copy_mission_strings(stock, 21312, &chain[i]);
    }
    chain[0].survival_dirty = chain[0].survival_flag = 1;
    chain[0].survival_count = 7;
    for (unsigned i = 0; i < 7; ++i) chain[0].survival_phases[i] = chain[i + 1].id;

    uint8_t *current[RB_LOCALES] = {0}; size_t sizes[RB_LOCALES] = {0};
    RbKst docs[RB_LOCALES];
    memcpy(docs, stock, sizeof(docs));
    /* Build, rebuild twice, delete a phase, unlink, then remove every clone.
     * Each source after the first pass is the previous generated KST. */
    for (unsigned pass = 0; pass < 6; ++pass) {
        unsigned count = pass == 5 ? 0 : pass >= 3 ? 7 : 8;
        if (pass == 3) chain[0].survival_count = 6;
        if (pass == 4) chain[0].survival_count = 0;
        uint8_t *next[RB_LOCALES] = {0}; size_t next_sizes[RB_LOCALES] = {0};
        char error[200] = "";
        if (!rb_kst_build(docs, chain, count, refs, NULL, next, next_sizes, error, sizeof(error))) {
            fprintf(stderr, "Clone Survival rebuild pass %u failed: %s\n", pass, error);
            exit(1);
        }
        for (int l = 0; l < RB_LOCALES; ++l) {
            if (pass == 1 || pass == 2) {
                assert(sizes[l] == next_sizes[l]);
                assert(!memcmp(current[l], next[l], sizes[l]));
            }
            assert(rb_kst_parse(next[l], next_sizes[l], &docs[l]));
            assert(docs[l].count == stock[l].count + count);
            for (unsigned i = 0; i < count; ++i) {
                const uint8_t *row = NULL;
                assert(rb_kst_row(&docs[l], chain[i].id, &row, NULL));
                assert(rb_kst_row_is_custom_clone(&docs[l], chain[i].id));
                assert(row[4] == 2 && row[5] == 4);
                assert(test_rd16(row + 0xf0) == (i && pass < 4 ? 249 : 7));
                assert(row[0x112] == (pass < 4 ? 1 : 0));
                assert(test_rd16(row + 0x110) == (i ? 0 : chain[0].survival_count));
                if (!i)
                    for (unsigned p = 0; p < chain[0].survival_count; ++p)
                        assert(test_rd16(row + 0x102 + p * 2) == chain[p + 1].id);
            }
            for (unsigned i = count; i < 8; ++i)
                assert(!rb_kst_row(&docs[l], chain[i].id, NULL, NULL));
        }
        /* Includes stock type-3/category-249 Survival phases: do not strip
         * them merely because they share the hidden custom category. */
        assert_stock_rows(stock, docs);
        rb_kst_free_outputs(current);
        memcpy(current, next, sizeof(current));
        memcpy(sizes, next_sizes, sizeof(sizes));
    }
    /* Recognizing generated phases must not disable genuine ID collisions. */
    uint8_t *bad[RB_LOCALES]; size_t bad_sizes[RB_LOCALES]; char error[200] = "";
    chain[0].id = 21312;
    assert(!rb_kst_build(docs, chain, 1, refs, NULL, bad, bad_sizes, error, sizeof(error)));
    assert(strstr(error, "Clone ID 21312 already exists"));
    chain[0].id = chain[1].id = 21313;
    assert(!rb_kst_build(docs, chain, 2, refs, NULL, bad, bad_sizes, error, sizeof(error)));
    assert(strstr(error, "Clone ID 21313 already exists"));
    rb_kst_free_outputs(current);
    free(chain);
    puts("Clone Survival KST: repeated builds, seven hidden phases, unlink/delete, stock preservation and collision guards passed");
}

int main(void)
{
    RbGame g; char err[256] = "";
    if (!rb_game_open(&g, err, sizeof(err))) { printf("open fail: %s\n", err); return 1; }
    uint8_t *kdata[RB_LOCALES] = {0}; size_t ksizes[RB_LOCALES] = {0}; RbKst k[RB_LOCALES];
    if (!rb_game_kst(&g, kdata, ksizes, k, err, sizeof(err))) { printf("kst fail: %s\n", err); return 1; }
    test_clone_survival_rebuild(k);
    RbLsdChoice *lsd_choices = NULL; unsigned lsd_count = 0;
    if (!rb_game_lsd_devices(&g, &lsd_choices, &lsd_count, err, sizeof(err)) || lsd_count < 100) {
        printf("lsd list fail: %s\n", err); return 1;
    }
    const RbLsdChoice *c7771 = NULL;
    for (unsigned i = 0; i < lsd_count; ++i) if (lsd_choices[i].id == 7771) c7771 = &lsd_choices[i];
    if (!c7771 || c7771->effect_count != 1 || c7771->effect_id[0] != 21 ||
        c7771->device.effects[0].efficacy_id != 13 || c7771->device.effects[0].efficacy_param != 110) {
        printf("lsd stock device mismatch\n"); return 1;
    }
    rb_game_lsd_devices_free(lsd_choices);
    RbArticle *articles = NULL; unsigned article_count = 0;
    if (!rb_game_articles(&g, &articles, &article_count, err, sizeof(err)) || article_count < 100) {
        printf("article list fail: %s\n", err); return 1;
    }
    rb_game_articles_free(articles);
    uint16_t pre_rewards[32]; uint8_t pre_w[32], pre_q[32], pre_x[32]; uint16_t pre_icons = 0;
    uint16_t pre_icon_list[RB_MAX_ICONS];
    if (!rb_game_mission_rewards(&g, 562, pre_rewards, pre_w, pre_q, pre_x, err, sizeof(err)) ||
        !rb_game_mission_icons(&g, 562, &pre_icons, pre_icon_list, err, sizeof(err)) ||
        pre_icons != 2 || pre_icon_list[0] != 257 || pre_icon_list[1] != 258) {
        printf("mission reward/icon lookup mismatch\n"); return 1;
    }
    uint16_t lsd_initial[2] = {0, 0};
    if (!rb_game_mission_lsd(&g, 21279, lsd_initial, err, sizeof(err)) ||
        lsd_initial[0] != 10192 || lsd_initial[1] != 10190) {
        printf("lsd mission lookup mismatch %u %u\n", lsd_initial[0], lsd_initial[1]); return 1;
    }
    uint8_t player_mode = 0;
    if (!rb_game_mission_player_count(&g, 20842, &player_mode, err, sizeof(err)) || player_mode != 1 ||
        !rb_game_mission_player_count(&g, 562, &player_mode, err, sizeof(err)) || player_mode != 4) {
        printf("mission player-count lookup mismatch\n"); return 1;
    }
    RbEdit edits[7]; memset(edits, 0, sizeof(edits));
    RbEdit *e = &edits[0];
    e->id = 562; e->is_clone = 0; e->kst_dirty = 1; e->meta_dirty = 1; e->time = 1801; e->type = 0; e->variant = 4; e->rank = 1; e->field = 13;
    copy_mission_strings(k, 562, e);
    snprintf(e->str[0][0], rb_string_caps[0], "Whetstone Tested");
    snprintf(e->str[1][0], rb_string_caps[0], "Pierre testee");
    snprintf(e->str[2][1], rb_string_caps[1], "Briefing modifiee en francais.");
    RbEnemies en;
    if (!rb_game_enemies_load(&g, 562, &en, err, sizeof(err))) { printf("enemy load fail: %s\n", err); return 1; }
    e->enemy_dirty = 1;
    e->enemy_count = (uint8_t)(en.rows < RB_MAX_ENEMIES ? en.rows : RB_MAX_ENEMIES);
    for (unsigned r = 0; r < e->enemy_count; ++r)
        for (int l = 0; l < RB_LOCALES; ++l) snprintf(e->enemy[r][l], 64, "%s", en.display[r][l]);
    if (en.rows) snprintf(e->enemy[0][0], 64, "Renamed Boxfish");
    /* Override donor enemy 1 HP and quest row 1 class/count/volume. */
    uint8_t hpv[4] = {0x40,0xe2,0x01,0x00}; /* 123456 */
    rb_override_set(e, RB_TAB_EN_BASE, en.ids[0], 4, 0, hpv, 4);
    uint8_t cls = 2, num = 3;
    rb_override_set(e, RB_TAB_QUEST_FLOW, 1, 12, 0, &cls, 1);
    rb_override_set(e, RB_TAB_QUEST_FLOW, 1, 13, 0, &num, 1);
    rb_override_set(e, RB_TAB_QUEST_FLOW, 1, 14, 0, "FIX_Enemy_Entry_0008", 21);
    e->lsd_dirty = 1; e->lsd_device[0] = 7771; e->lsd_device[1] = 0;
    e->reward_dirty = 1;
    e->reward_id[0] = 1993; e->reward_weight[0] = 55; e->reward_qty[0] = 7; e->reward_extra[0] = 3;
    e->reward_id[1] = 65501; e->reward_weight[1] = 45; e->reward_qty[1] = 1; e->reward_extra[1] = 2;
    uint8_t atk = 9;
    rb_override_set(e, RB_TAB_EN_ATK, 6362, 0, 0, &atk, 1);

    RbEdit *c = &edits[1];
    c->id = 21313; c->donor = 562; c->is_clone = 1; c->kst_dirty = 1;
    c->time = 2400; c->field = 13;
    copy_mission_strings(k, 562, c);
    snprintf(c->str[0][0], rb_string_caps[0], "Cloned Whetstone");
    snprintf(c->str[1][0], rb_string_caps[0], "Clone de Whetstone");
    c->enemy_dirty = 1; c->enemy_count = e->enemy_count;
    for (unsigned r = 0; r < c->enemy_count; ++r)
        for (int l = 0; l < RB_LOCALES; ++l) snprintf(c->enemy[r][l], 64, "%s", en.display[r][l]);
    if (en.rows) snprintf(c->enemy[0][0], 64, "Clone Boxfish");
    uint8_t chp[4] = {0x5e,0x64,0x03,0x00}; /* 222302 */
    rb_override_set(c, RB_TAB_EN_BASE, en.ids[0], 4, 0, chp, 4);
    uint8_t cnum = 1;
    rb_override_set(c, RB_TAB_QUEST_FLOW, 1, 13, 0, &cnum, 1);
    uint8_t cpre_ids[2] = {4, 5}, cpre_states[2] = {4, 4};
    rb_override_set(c, RB_TAB_QUEST_FLOW, 1, 2, 0, cpre_ids, 2);
    rb_override_set(c, RB_TAB_QUEST_FLOW, 1, 3, 0, cpre_states, 2);
    c->lsd_dirty = 1; c->lsd_custom[0] = 1; c->lsd_device[1] = 0;
    for (int i = 0; i < 7; ++i) c->lsd[0].attack[i] = (int16_t)((i < 3) ? (10 * (i + 1)) : 0);
    c->lsd[0].effect_count = 2;
    c->lsd[0].effects[0] = (RbLsdEffect){0, 120, 13, 150, 2, -1, 0, 0, 100, 0};
    c->lsd[0].effects[1] = (RbLsdEffect){300, 60, 12, 170, 2, -1, 4, 0, 75, 0};
    RbQuestRowDef addq; memset(&addq, 0, sizeof(addq));
    addq.id = 5; addq.start_cond = 1; addq.climax_cond = 1; addq.end_cond = 4;
    addq.delay = 1; addq.class_id = 2; addq.number = 1; addq.goal = 1;
    snprintf(addq.volume, sizeof(addq.volume), "FIX_Enemy_Entry_0002");
    if (!rb_quest_add_save(c, 5, &addq)) { printf("quest row add save failed\n"); return 1; }
    c->icon_dirty = 1; c->icon_count = 3;
    c->icons[0] = 101; c->icons[1] = 202; c->icons[2] = 0x0304;
    c->enemy_icon_dirty = 1; c->enemy_icon_count = 2;
    c->enemy_icons[0] = 12; c->enemy_icons[1] = 34;
    c->spawn_dirty = 1;
    for (unsigned i = 0; i < RB_SPAWN_POINTS; ++i)
        snprintf(c->spawn_points[i], RB_SPAWN_NAME, "FIX_Event_Entry_%04u", 31u + i);
    rb_game_enemies_free(&en);

    /* Cross-module class replacement/deletion, explicit spawn deletion and BGM replacement. */
    RbEdit *f = &edits[2];
    f->id = 21128; f->kst_dirty = 1; f->enemy_dirty = 1;
    f->time = 1801; f->type = 1; f->variant = 4; f->rank = 15; f->field = 4;
    f->player_count_dirty = 1; f->player_count = 1;
    f->spawn_dirty = 1;
    for (unsigned i = 0; i < RB_SPAWN_POINTS; ++i)
        snprintf(f->spawn_points[i], RB_SPAWN_NAME, "FIX_Event_Entry_%04u", 11u + i);
    copy_mission_strings(k, 21128, f);
    f->class_op_count = 3;
    f->class_ops[0] = (RbClassOp){1, 6, 562, 3};
    f->class_ops[1] = (RbClassOp){2, 4, 0, 0};
    f->class_ops[2] = (RbClassOp){3, 0, 562, 2};
    f->deleted_quests[6] = 1;
    uint8_t add_class = 9;
    rb_override_set(f, RB_TAB_QUEST_FLOW, 1, 12, 0, &add_class, 1);
    uint8_t donor_hp[4] = {0x8b,0xc8,0x06,0x00}; /* 444555 */
    rb_override_set_scoped(f, RB_TAB_EN_BASE, 2, 4, 0, 562, 2, -1, donor_hp, 4);
    f->bgm_dirty = 1;
    for (int i = 0; i < 5; ++i) f->bgm[i] = (uint16_t)(10 + i);
    f->enemy_icon_dirty = 1; f->enemy_icon_count = 1; f->enemy_icons[0] = 5;

    /* Preview path must hide deleted spawns and remap surviving class IDs. */
    RbEncounter *pv = calloc(1, sizeof(*pv));
    RbEdit pv_edit; memset(&pv_edit, 0, sizeof(pv_edit));
    pv_edit.id = 562; pv_edit.enemy_dirty = 1; pv_edit.class_op_count = 1;
    pv_edit.class_ops[0] = (RbClassOp){2, 2, 0, 0};
    pv_edit.deleted_quests[1] = 1;
    uint8_t pv_explicit_class = 2; /* new-roster slot 2; old class 2 was deleted */
    rb_override_set(&pv_edit, RB_TAB_QUEST_FLOW, 2, 12, 0, &pv_explicit_class, 1);
    if (!rb_quest_add_save(&pv_edit, 5, &addq)) { printf("preview quest add failed\n"); return 1; }
    if (!pv || !rb_game_encounter_load(&g, 562, pv, err, sizeof(err))) {
        printf("preview load fail: %s\n", err); free(pv); return 1;
    }
    rb_game_encounter_apply_view(pv, &pv_edit);
    if (!pv->volume_count || strcmp(pv->volumes[0], "FIX_Enemy_Entry_0001") || pv->reserve_points != 0 ||
        !pv->entry_points_present || pv->entry_point_count != RB_SPAWN_POINTS ||
        strcmp(pv->entry_points[0], "FIX_Event_Entry_0001") ||
        strcmp(pv->entry_points[7], "FIX_Event_Entry_0004")) {
        printf("volume/reserve/entry-point parse mismatch\n"); rb_game_encounter_free(pv); free(pv); return 1;
    }
    if (!pv->tab[RB_TAB_EN_BASE].present || !pv->tab[RB_TAB_QUEST_FLOW].present ||
        pv->tab[RB_TAB_EN_BASE].tr2.count != 2 || pv->tab[RB_TAB_QUEST_FLOW].tr2.count != 3 ||
        rb_tr2_row_index(&pv->tab[RB_TAB_QUEST_FLOW].tr2, 1) < 0 ||
        rb_tr2_row_index(&pv->tab[RB_TAB_QUEST_FLOW].tr2, 2) < 0 ||
        rb_tr2_row_index(&pv->tab[RB_TAB_QUEST_FLOW].tr2, 3) < 0 ||
        rb_tr2_row_index(&pv->tab[RB_TAB_QUEST_FLOW].tr2, 5) >= 0 ||
        rb_game_quest_source_id(pv, 1) != 2 || rb_game_quest_source_id(pv, 2) != 3 ||
        rb_game_quest_source_id(pv, 3) != 5 || rb_game_quest_view_id(pv, 5) != 3 ||
        rb_game_quest_view_id(pv, 1) != 0 || rb_game_quest_next_source_id(pv) != 6) {
        printf("preview transform mismatch\n"); rb_game_encounter_free(pv); free(pv); return 1;
    }
    {
        RbTr2 *qt = &pv->tab[RB_TAB_QUEST_FLOW].tr2;
        int cc = rb_tr2_column(qt, "quest_flow_enemy_entry_class_id");
        int cr = rb_tr2_column(qt, "quest_flow_start_reaching_quest_ids");
        uint32_t clen = 0, prlen = 0;
        const uint8_t *cl = rb_tr2_cell(qt, cc, 0, &clen);
        const uint8_t *pr = rb_tr2_cell(qt, cr, 0, &prlen);
        if (!cl || clen < 1 || cl[0] != 2) {
            printf("preview explicit class remap mismatch\n");
            rb_game_encounter_free(pv); free(pv); return 1;
        }
        if (!pr || prlen != 0) {
            printf("preview prerequisite cleanup mismatch\n");
            rb_game_encounter_free(pv); free(pv); return 1;
        }
    }
    rb_game_encounter_free(pv); free(pv);

    /* Deleting a stock quest row must compact view IDs and remap surviving
     * prerequisite references exactly like build output. */
    RbEncounter *pv2 = calloc(1, sizeof(*pv2));
    RbEdit pv2_edit; memset(&pv2_edit, 0, sizeof(pv2_edit));
    pv2_edit.id = 562; pv2_edit.deleted_quests[1] = 1;
    if (!pv2 || !rb_game_encounter_load(&g, 562, pv2, err, sizeof(err))) {
        printf("preview2 load fail: %s\n", err); free(pv2); return 1;
    }
    rb_game_encounter_apply_view(pv2, &pv2_edit);
    {
        RbTr2 *qt = &pv2->tab[RB_TAB_QUEST_FLOW].tr2;
        int cr = rb_tr2_column(qt, "quest_flow_start_reaching_quest_ids");
        int cs = rb_tr2_column(qt, "quest_flow_start_reaching_quest_states");
        uint32_t rl = 0, sl = 0;
        const uint8_t *rp = qt ? rb_tr2_cell(qt, cr, 0, &rl) : NULL;
        const uint8_t *sp = qt ? rb_tr2_cell(qt, cs, 0, &sl) : NULL;
        if (!qt || qt->count != 3 || rb_game_quest_source_id(pv2, 1) != 2 ||
            rb_game_quest_source_id(pv2, 2) != 3 || rb_game_quest_source_id(pv2, 3) != 4 ||
            !rp || rl != 1 || rp[0] != 3 || !sp || sl != 1 || sp[0] != 4) {
            printf("preview compaction/prerequisite remap mismatch\n");
            rb_game_encounter_free(pv2); free(pv2); return 1;
        }
    }
    rb_game_encounter_free(pv2); free(pv2);

    /* Deleting every stock quest row via class deletion must show an empty
     * quest table (not fall back to unfiltered rows), and a new added row
     * must still be appendable from the empty template. */
    RbEncounter *pv3 = calloc(1, sizeof(*pv3));
    RbEdit pv3_edit; memset(&pv3_edit, 0, sizeof(pv3_edit));
    pv3_edit.id = 562; pv3_edit.class_ops[0] = (RbClassOp){2, 2, 0, 0};
    pv3_edit.class_ops[1] = (RbClassOp){2, 3, 0, 0}; pv3_edit.class_op_count = 2;
    if (!pv3 || !rb_game_encounter_load(&g, 562, pv3, err, sizeof(err))) {
        printf("preview3 load fail: %s\n", err); free(pv3); return 1;
    }
    rb_game_encounter_apply_view(pv3, &pv3_edit);
    if (!pv3->tab[RB_TAB_QUEST_FLOW].present || pv3->tab[RB_TAB_QUEST_FLOW].tr2.count != 0 ||
        rb_game_quest_next_source_id(pv3) != 5) {
        printf("empty quest preview mismatch count=%u\n", pv3->tab[RB_TAB_QUEST_FLOW].tr2.count);
        rb_game_encounter_free(pv3); free(pv3); return 1;
    }
    RbQuestRowDef addq3 = addq;
    addq3.class_id = 1;
    if (!rb_quest_add_save(&pv3_edit, 5, &addq3)) { printf("pv3 add failed\n"); return 1; }
    rb_game_encounter_free(pv3);
    if (!rb_game_encounter_load(&g, 562, pv3, err, sizeof(err))) {
        printf("preview3 reload fail: %s\n", err); free(pv3); return 1;
    }
    rb_game_encounter_apply_view(pv3, &pv3_edit);
    if (pv3->tab[RB_TAB_QUEST_FLOW].tr2.count != 1 ||
        rb_tr2_row_index(&pv3->tab[RB_TAB_QUEST_FLOW].tr2, 1) < 0 ||
        rb_game_quest_source_id(pv3, 1) != 5) {
        printf("empty quest preview add mismatch count=%u\n",
               pv3->tab[RB_TAB_QUEST_FLOW].tr2.count);
        rb_game_encounter_free(pv3); free(pv3); return 1;
    }
    rb_game_encounter_free(pv3); free(pv3);

    /* Survival mission creation: current mission 567 is phase 1, 568/569 follow. */
    RbEdit *sv = &edits[3];
    sv->id = 567; sv->kst_dirty = 1; sv->survival_dirty = 1; sv->survival_count = 2;
    sv->survival_flag = 1; sv->survival_phases[0] = 568; sv->survival_phases[1] = 569;
    copy_mission_strings(k, 567, sv);

    /* Story-mission clone must be sanitized against a free mission reference. */
    RbEdit *st = &edits[4];
    st->id = 21314; st->donor = 20647; st->is_clone = 1; st->kst_dirty = 1;
    st->meta_dirty = 1; st->time = 1800; st->field = 4;
    copy_mission_strings(k, 20647, st);
    snprintf(st->str[0][0], rb_string_caps[0], "Clean Free Clone");
    /* Force a group-2 roster append to exercise clean-default reparse. */
    st->enemy_dirty = 1; st->class_op_count = 1;
    st->class_ops[0] = (RbClassOp){1, 4, 562, 2};

    /* Story-version twin of a free mission (donor 31298, free twin 21298):
     * field swap + donor class import appends group-2 entries and must not
     * corrupt inline group-5/6 tables in any locale, and untouched story
     * briefings must be replaced by the free twin's strings. */
    RbEdit *tw = &edits[5];
    tw->id = 21315; tw->donor = 31298; tw->is_clone = 1; tw->kst_dirty = 1;
    tw->meta_dirty = 1; tw->time = 2400; tw->type = 2; tw->variant = 4;
    tw->rank = 15; tw->field = 54; tw->reserved[0] = 5;
    copy_mission_strings(k, 31298, tw);
    snprintf(tw->str[0][0], rb_string_caps[0], "Twin Clean Clone");
    tw->enemy_dirty = 1; tw->class_op_count = 1;
    tw->class_ops[0] = (RbClassOp){1, 2, 21311, 4};
    tw->bgm_dirty = 1;
    tw->bgm[0] = 209; tw->bgm[1] = 36; tw->bgm[2] = 264; tw->bgm[3] = 38; tw->bgm[4] = 39;

    /* Mission 20842 is the stock SOLO Mission (empty KST +0x11c roster).
     * Switching it to 4-player/NPC must write the standard 45-pair roster. */
    RbEdit *pc4 = &edits[6];
    pc4->id = 20842; pc4->kst_dirty = 1;
    pc4->time = 2400; pc4->type = 1; pc4->variant = 4; pc4->rank = 15; pc4->field = 71;
    pc4->player_count_dirty = 1; pc4->player_count = 4;
    copy_mission_strings(k, 20842, pc4);

    char msg[256] = "";
    bool ok = rb_game_build(&g, edits, 7, msg, sizeof(msg));
    printf("build %d: %s\n", ok, msg);
    if (ok) {
        char badmsg[256] = "";
        RbEdit *bad = calloc(1, sizeof(*bad));
        if (!bad) ok = false;
        if (ok) {
            *bad = *c;
            uint8_t reserve = 1;
            rb_override_set(bad, RB_TAB_QUEST_FLOW, 1, 16, 0, &reserve, 1);
            badmsg[0] = 0;
            if (rb_game_build(&g, bad, 1, badmsg, sizeof(badmsg))) {
                printf("reserve-without-pool build unexpectedly succeeded\n"); ok = false;
            } else printf("rejected reserve rule: %s\n", badmsg);

            *bad = *c;
            RbQuestRowDef badq = addq;
            badq.start_time = 30;
            if (!rb_quest_add_save(bad, 5, &badq)) ok = false;
            badmsg[0] = 0;
            if (ok && rb_game_build(&g, bad, 1, badmsg, sizeof(badmsg))) {
                printf("inactive added-row field unexpectedly built\n"); ok = false;
            } else if (ok) printf("rejected inactive added rule: %s\n", badmsg);

            *bad = *c;
            badq = addq;
            badq.number = 7; /* class 2 entry limit in donor 562 is 6 */
            if (!rb_quest_add_save(bad, 5, &badq)) ok = false;
            badmsg[0] = 0;
            if (ok && rb_game_build(&g, bad, 1, badmsg, sizeof(badmsg))) {
                printf("over-limit spawn count unexpectedly built\n"); ok = false;
            } else if (ok) printf("rejected over-limit count: %s\n", badmsg);

            *bad = *pc4;
            bad->player_count = 2;
            badmsg[0] = 0;
            if (ok && rb_game_build(&g, bad, 1, badmsg, sizeof(badmsg))) {
                printf("invalid player count unexpectedly built\n"); ok = false;
            } else if (ok) printf("rejected invalid player count: %s\n", badmsg);

            *bad = *f;
            snprintf(bad->spawn_points[0], RB_SPAWN_NAME, "BAD ENTRY");
            badmsg[0] = 0;
            if (ok && rb_game_build(&g, bad, 1, badmsg, sizeof(badmsg))) {
                printf("whitespace entry point unexpectedly built\n"); ok = false;
            } else if (ok) printf("rejected entry point name: %s\n", badmsg);
        }
        free(bad);
    }
    for (int l = 0; l < RB_LOCALES; ++l) free(kdata[l]);
    rb_game_close(&g);
    return ok ? 0 : 1;
}
#include "log.h"
#include <stdarg.h>
void log_write(const char *fmt, ...) { (void)fmt; }
void log_warn(const char *fmt, ...) { (void)fmt; }
void log_error(const char *fmt, ...) { (void)fmt; }
void log_debug(const char *fmt, ...) { (void)fmt; }
