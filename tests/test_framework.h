#pragma once

#include <cmath>
#include <cstdio>
#include <string>

inline int g_checks = 0;
inline int g_failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(cond)) {                                                     \
            ++g_failures;                                                  \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);    \
        }                                                                  \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                              \
    do {                                                                   \
        ++g_checks;                                                        \
        const double _va = static_cast<double>(a), _vb = static_cast<double>(b); \
        if (std::fabs(_va - _vb) > (double)(eps)) {                        \
            ++g_failures;                                                  \
            std::printf("FAIL %s:%d  %s ~= %s (%f vs %f)\n", __FILE__,     \
                        __LINE__, #a, #b, _va, _vb);                       \
        }                                                                  \
    } while (0)

void test_movement();
void test_collision();
void test_weapons();
void test_formation();
void test_scoring();
void test_formation_bonus();
void test_levelscript();
void test_boss();
void test_boss_natural_spawn();
void test_bomb_sweep_and_boss_20pct();
void test_drydock_undocks_and_sails();
void test_yamato_turrets_track_player();
void test_ships_are_rammed_by_capital_ships();
void test_fortress_opens_its_bomb_bays();
void test_boss_slot_pinning();
void test_formation_edge_despawn();
void test_ground_scroll_anchor();
void test_sea_surface_fringe();
void test_pool_compaction_remaps_formations();
void test_sfx_explosions();
void test_menu_quit();
void test_menu_move_sfx();
void test_menu_confirm_sfx();
void test_shipped_data();
void test_input_gamepad_axes();
void test_input_special_both_sides();
void test_difficulty_ladder();
void test_difficulty_application();
void test_difficulty_boss_pressure();
void test_difficulty_selection();
void test_powerup_eligibility();
void test_powerup_weighted_selection();
void test_powerup_life_drop_halved_on_hard_ace();
void test_powerup_life_gate_hard_ace();
void test_powerup_enemy_drops();
void test_powerup_guaranteed_rewards();
void test_powerup_pickup_revalidation();
