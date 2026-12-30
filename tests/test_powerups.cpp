// v1.1.0 intelligent power-up drops: one central eligibility gate decides
// whether a pickup would genuinely benefit the CURRENT player; every spawn
// path (random, forced, weapon-specific, formation wipe, boss defeat) uses
// it, uncollected copies count toward limited-capacity items, and pickups
// are revalidated at collection time (no overflow, no score-only awards).
#include "test_framework.h"

#include "game/Game.h"
#include "game/GameData.h"
#include "game/Simulation.h"
#include "game/Tuning.h"

#include <set>
#include <vector>

using namespace ww;

namespace {

GameData puData(const char* enemiesJson = "[]",
                const char* bossesJson = "[]") {
    const char* powerupsJson = R"([
      { "name": "powerup_p",      "effect": "weapon_up", "sprite": "powerup_p" },
      { "name": "powerup_spread", "effect": "spread",    "sprite": "powerup_spread" },
      { "name": "powerup_cannon", "effect": "cannon",    "sprite": "powerup_cannon" },
      { "name": "powerup_rocket", "effect": "rocket",    "sprite": "powerup_rocket" },
      { "name": "powerup_bomb",   "effect": "bomb",      "sprite": "powerup_bomb" },
      { "name": "powerup_repair", "effect": "repair",    "sprite": "powerup_repair" },
      { "name": "powerup_life",   "effect": "life",      "sprite": "powerup_life" }
    ])";
    GameData data;
    std::string err;
    CHECK(parsePowerupsJson(powerupsJson, data.powerups, err));
    CHECK(parseEnemiesJson(enemiesJson, data.enemies, err));
    if (bossesJson && bossesJson[0] != '\0')
        CHECK(parseBossesJson(bossesJson, data.bosses, err));
    return data;
}

std::vector<PowerupKind> livePowerupKinds(const Simulation& sim,
                                          const GameData& data) {
    std::vector<PowerupKind> out;
    for (const auto& e : sim.entities())
        if (e.alive && e.kind == EKind::Powerup && e.powerupDef >= 0 &&
            e.powerupDef < static_cast<int>(data.powerups.size()))
            out.push_back(data.powerups[static_cast<std::size_t>(e.powerupDef)].kind);
    return out;
}

bool hasKind(const std::vector<PowerupKind>& v, PowerupKind k) {
    for (PowerupKind x : v)
        if (x == k) return true;
    return false;
}

// Stage running helper: kill every live spawn of `enemy` as it appears
// (full player-kill drop path) and collect the power-up kinds that show up.
std::vector<PowerupKind> dropKindsFromKills(Simulation& sim, GameData& data,
                                            const char* enemyName,
                                            int seconds) {
    std::set<PowerupKind> seen;
    const int def = data.findEnemy(enemyName);
    for (int f = 0; f < 60 * seconds; ++f) {
        sim.setPlayerIntent({0, 0}, false, false);
        sim.update();
        for (std::size_t i = 0; i < sim.entities().size(); ++i) {
            const Entity& e = sim.entities()[i];
            if (e.alive && e.kind == EKind::Enemy && e.enemyDef == def) {
                sim.debugKillEnemy(static_cast<int>(i));
                break;  // kill mutates the pool; rescan next frame
            }
        }
        for (PowerupKind k : livePowerupKinds(sim, data)) seen.insert(k);
    }
    return {seen.begin(), seen.end()};
}

void addTimedSpawns(StageDef& stage, const char* enemyName, int count) {
    for (int i = 0; i < count; ++i) {
        SpawnEvent ev;
        ev.trigger = 1.0f + static_cast<float>(i);
        ev.enemy = enemyName;
        ev.count = 1;
        ev.x = 90.0f + static_cast<float>(i) * 20.0f;
        ev.y = 140.0f;
        stage.events.push_back(ev);
    }
}

}  // namespace

// canBenefitFromPowerup: per-kind rules and the pending-copy capacity
// counting.
void test_powerup_eligibility() {
    GameData data = puData();
    Simulation sim(data, 1);
    sim.startStage(0, {});
    auto can = [&sim](PowerupKind k) { return sim.canBenefitFromPowerup(k); };

    // Wounded, bomb-light, upgrade-hungry player: everything is useful.
    sim.debugSetPlayerState(2, 2, WeaponClass::Gun, 1);
    CHECK(can(PowerupKind::Repair));
    CHECK(can(PowerupKind::Bomb));
    CHECK(can(PowerupKind::WeaponUp));
    CHECK(can(PowerupKind::Spread));
    CHECK(can(PowerupKind::Cannon));
    CHECK(can(PowerupKind::Rocket));
    CHECK(can(PowerupKind::Life));

    // Fully topped-out gun player: repair/bomb/generic-upgrade are dead,
    // but every OTHER weapon class is still a valid switch. Lives are
    // uncapped (shipped behaviour preserved), so 1UPs always count.
    sim.debugSetPlayerState(3, tuning::kBombCap, WeaponClass::Gun, 3);
    CHECK(!can(PowerupKind::Repair));
    CHECK(!can(PowerupKind::Bomb));
    CHECK(!can(PowerupKind::WeaponUp));
    CHECK(can(PowerupKind::Spread));
    CHECK(can(PowerupKind::Cannon));
    CHECK(can(PowerupKind::Rocket));
    CHECK(can(PowerupKind::Life));

    // Equipped class at its max level is dead; the same class one level
    // below max upgrades and is alive. Gun caps at 3, others at 2 (from
    // the central weaponClassMaxLevel, not a copied literal).
    sim.debugSetPlayerState(3, 0, WeaponClass::Gun, 2);
    CHECK(can(PowerupKind::WeaponUp));
    sim.debugSetPlayerState(3, 0, WeaponClass::Gun, 3);
    CHECK(!can(PowerupKind::WeaponUp));
    sim.debugSetPlayerState(3, 0, WeaponClass::Spread, 2);
    CHECK(!can(PowerupKind::Spread));
    CHECK(can(PowerupKind::Cannon));   // different class: switch
    CHECK(can(PowerupKind::Rocket));
    CHECK(!can(PowerupKind::WeaponUp));  // spread already at max 2
    sim.debugSetPlayerState(3, 0, WeaponClass::Cannon, 1);
    CHECK(can(PowerupKind::Cannon));
    sim.debugSetPlayerState(3, 0, WeaponClass::Rocket, 1);
    CHECK(can(PowerupKind::Rocket));

    // Uncollected copies consume the capacity they would fill: one bomb
    // slot left + one bomb on screen -> no second bomb.
    sim.debugSetPlayerState(3, tuning::kBombCap - 1, WeaponClass::Gun, 1);
    CHECK(can(PowerupKind::Bomb));
    sim.debugSpawnPowerup(data.findPowerup("powerup_bomb"), {100, 80});
    CHECK(!can(PowerupKind::Bomb));

    // Repairs: hp 1 of 3 tolerates one pending repair, not two.
    sim.debugSetPlayerState(1, 0, WeaponClass::Gun, 1);
    CHECK(can(PowerupKind::Repair));
    sim.debugSpawnPowerup(data.findPowerup("powerup_repair"), {120, 80});
    CHECK(can(PowerupKind::Repair));
    sim.debugSpawnPowerup(data.findPowerup("powerup_repair"), {140, 80});
    CHECK(!can(PowerupKind::Repair));

    // Generic upgrades vs pending generic upgrades (gun lv2 of max 3).
    sim.debugSetPlayerState(3, 0, WeaponClass::Gun, 2);
    CHECK(can(PowerupKind::WeaponUp));
    sim.debugSpawnPowerup(data.findPowerup("powerup_p"), {160, 80});
    CHECK(!can(PowerupKind::WeaponUp));

    // Equipped class with a pending same-class copy (spread lv1 of max 2).
    // Fresh sim: the pending bomb/repairs/P from the blocks above must not
    // skew this case's counts.
    {
        Simulation sim2(data, 2);
        sim2.startStage(0, {});
        auto can2 = [&sim2](PowerupKind k) {
            return sim2.canBenefitFromPowerup(k);
        };
        sim2.debugSetPlayerState(3, 0, WeaponClass::Spread, 1);
        CHECK(can2(PowerupKind::Spread));
        sim2.debugSpawnPowerup(data.findPowerup("powerup_spread"), {180, 80});
        CHECK(!can2(PowerupKind::Spread));
        CHECK(can2(PowerupKind::Rocket));  // unrelated switch unaffected
    }
}

// Weighted selection: ineligible kinds never appear, relative weights of
// the eligible ones survive, the choice is deterministic per seed, and an
// empty candidate set returns "no drop" instead of a doomed spawn.
void test_powerup_weighted_selection() {
    GameData data = puData();
    Simulation sim(data, 4242);
    sim.startStage(0, {});

    // Maxed-out gun player: only weapon SWITCHES and 1UPs stay eligible.
    sim.debugSetPlayerState(3, tuning::kBombCap, WeaponClass::Gun, 3);
    std::set<int> seen;
    int lifeCount = 0, weaponCount = 0;
    for (int i = 0; i < 400; ++i) {
        const int ref = sim.pickEligiblePowerup(Simulation::kAllPowerupsMask);
        CHECK(ref >= 0);
        if (ref < 0) break;
        const PowerupKind k = data.powerups[static_cast<std::size_t>(ref)].kind;
        seen.insert(static_cast<int>(k));
        if (k == PowerupKind::Life) ++lifeCount;
        else ++weaponCount;
    }
    // Never a redundant item.
    CHECK(seen.find(static_cast<int>(PowerupKind::Bomb)) == seen.end());
    CHECK(seen.find(static_cast<int>(PowerupKind::Repair)) == seen.end());
    CHECK(seen.find(static_cast<int>(PowerupKind::WeaponUp)) == seen.end());
    // All four eligible kinds actually occur...
    CHECK(seen.count(static_cast<int>(PowerupKind::Spread)) == 1);
    CHECK(seen.count(static_cast<int>(PowerupKind::Cannon)) == 1);
    CHECK(seen.count(static_cast<int>(PowerupKind::Rocket)) == 1);
    CHECK(seen.count(static_cast<int>(PowerupKind::Life)) == 1);
    // ...and 1UPs keep their table rarity (5 of 39) against the 34 points
    // of weapon switches.
    CHECK(lifeCount > 0);
    CHECK(lifeCount * 3 < weaponCount);

    // Determinism: same seed + same calls -> same pick sequence.
    bool same = true;
    Simulation simC(data, 4242);
    simC.startStage(0, {});
    simC.debugSetPlayerState(3, tuning::kBombCap, WeaponClass::Gun, 3);
    Simulation simD(data, 4242);
    simD.startStage(0, {});
    simD.debugSetPlayerState(3, tuning::kBombCap, WeaponClass::Gun, 3);
    for (int i = 0; i < 100; ++i)
        same = same && (simC.pickEligiblePowerup(Simulation::kAllPowerupsMask) ==
                        simD.pickEligiblePowerup(Simulation::kAllPowerupsMask));
    CHECK(same);

    // Masks with no eligible candidate return -1 WITHOUT spawning.
    CHECK(sim.pickEligiblePowerup(Simulation::kindBit(PowerupKind::Bomb)) == -1);
    CHECK(sim.pickEligiblePowerup(Simulation::kindBit(PowerupKind::Repair)) == -1);
    CHECK(sim.pickEligiblePowerup(Simulation::kindBit(PowerupKind::WeaponUp) |
                                  Simulation::kindBit(PowerupKind::Bomb)) == -1);
    // A mask that does contain an eligible kind resolves to it.
    const int only = sim.pickEligiblePowerup(
        Simulation::kindBit(PowerupKind::Bomb) |
        Simulation::kindBit(PowerupKind::Life));
    CHECK(only == data.findPowerup("powerup_life"));

    // Weapon-family mask ignores life even when life is eligible.
    const int fam = sim.pickEligiblePowerup(Simulation::kWeaponFamilyMask);
    CHECK(fam >= 0);
    if (fam >= 0) {
        const PowerupKind k = data.powerups[static_cast<std::size_t>(fam)].kind;
        CHECK(k == PowerupKind::Spread || k == PowerupKind::Cannon ||
              k == PowerupKind::Rocket);
    }
}

// Extra-life (1UP) drops are halved on Hard/Ace (lifeDropMul 0.5) and
// unchanged on Easy/Normal. Measured over the same maxed-gun state that
// leaves only weapon switches + 1UPs eligible (switches 34 weight points,
// 1UP 5 normally, 2.5 on Hard/Ace): the 1UP share must drop well below
// Normal's, but 1UPs must still occur. Runs at level 4 with 100,000
// points so the Hard/Ace 1UP gate (see test_powerup_life_gate_hard_ace)
// is satisfied and only the weight halving is measured.
void test_powerup_life_drop_halved_on_hard_ace() {
    GameData data = puData();
    auto lifeCountFor = [&](Difficulty d) {
        Simulation sim(data, 4242);
        sim.startStage(3, Game::modsFor(d));
        sim.setScore(100000);
        sim.debugSetPlayerState(3, tuning::kBombCap, WeaponClass::Gun, 3);
        int lives = 0;
        for (int i = 0; i < 2000; ++i) {
            const int ref = sim.pickEligiblePowerup(Simulation::kAllPowerupsMask);
            CHECK(ref >= 0);
            if (ref >= 0 &&
                data.powerups[static_cast<std::size_t>(ref)].kind ==
                    PowerupKind::Life)
                ++lives;
        }
        return lives;
    };
    const int normal = lifeCountFor(Difficulty::Normal);
    const int easy = lifeCountFor(Difficulty::Easy);
    const int hard = lifeCountFor(Difficulty::Hard);
    const int ace = lifeCountFor(Difficulty::Ace);
    CHECK(normal > 0);
    CHECK(easy > 0);  // Easy keeps the shipped 1UP weight
    CHECK(hard > 0);  // halved, not removed
    CHECK(ace > 0);
    // Halved weight -> roughly half the 1UP share (expected ratio ~0.53);
    // require a clear drop (< 3/4 of Normal) with margin both ways.
    CHECK(hard * 4 < normal * 3);
    CHECK(ace * 4 < normal * 3);
    CHECK(hard < normal);
    CHECK(ace < normal);
}

// Hard/Ace 1UP gate: no extra life in the first 3 levels, and none until
// the cumulative run score reaches 100,000 (reported: a 1UP at 8,000
// points on level 1 under Ace). Easy/Normal are ungated.
void test_powerup_life_gate_hard_ace() {
    GameData data = puData();
    auto canLife = [&](Difficulty d, int stage, int score) {
        Simulation sim(data, 1);
        sim.startStage(stage, Game::modsFor(d));
        sim.setScore(score);
        return sim.canBenefitFromPowerup(PowerupKind::Life);
    };
    // Stage gate: first 3 levels (indices 0-2) blocked, however rich.
    CHECK(!canLife(Difficulty::Hard, 0, 0));
    CHECK(!canLife(Difficulty::Hard, 0, 200000));
    CHECK(!canLife(Difficulty::Hard, 2, 200000));
    CHECK(!canLife(Difficulty::Ace, 1, 500000));
    // Score gate: below 100,000 blocked even from level 4 on.
    CHECK(!canLife(Difficulty::Hard, 3, 0));
    CHECK(!canLife(Difficulty::Hard, 3, 99999));
    CHECK(!canLife(Difficulty::Ace, 9, 99999));
    // Both gates satisfied (boundaries inclusive): allowed.
    CHECK(canLife(Difficulty::Hard, 3, 100000));
    CHECK(canLife(Difficulty::Ace, 3, 100000));
    CHECK(canLife(Difficulty::Hard, 9, 100001));
    // Easy/Normal keep the ungated behaviour.
    CHECK(canLife(Difficulty::Easy, 0, 0));
    CHECK(canLife(Difficulty::Normal, 0, 0));
    CHECK(canLife(Difficulty::Normal, 2, 8000));
    // The gate only touches Life: other drops stay eligible on Hard.
    {
        Simulation sim(data, 1);
        sim.startStage(0, Game::modsFor(Difficulty::Hard));
        sim.debugSetPlayerState(2, 2, WeaponClass::Gun, 1);
        CHECK(sim.canBenefitFromPowerup(PowerupKind::Bomb));
        CHECK(sim.canBenefitFromPowerup(PowerupKind::Repair));
        CHECK(sim.canBenefitFromPowerup(PowerupKind::WeaponUp));
    }
    // Weighted picks never yield a 1UP while gated (Life-only mask -> -1).
    {
        Simulation sim(data, 4242);
        sim.startStage(0, Game::modsFor(Difficulty::Ace));
        sim.setScore(8000);  // the reported repro state
        sim.debugSetPlayerState(3, tuning::kBombCap, WeaponClass::Gun, 3);
        CHECK(sim.pickEligiblePowerup(Simulation::kindBit(PowerupKind::Life)) ==
              -1);
        for (int i = 0; i < 200; ++i) {
            const int ref = sim.pickEligiblePowerup(Simulation::kAllPowerupsMask);
            CHECK(ref >= 0);
            if (ref >= 0)
                CHECK(data.powerups[static_cast<std::size_t>(ref)].kind !=
                      PowerupKind::Life);
        }
    }
    // Collection revalidation: a (debug-spawned) 1UP parked on the player
    // is not consumed while gated, and is consumed once ungated.
    const Vec2 playerPos = {192.0f, 430.0f};
    {
        Simulation sim(data, 11);
        sim.startStage(0, Game::modsFor(Difficulty::Ace));
        sim.setScore(8000);
        const int livesBefore = sim.lives();
        const int scoreBefore = sim.score();
        sim.debugSpawnPowerup(data.findPowerup("powerup_life"), playerPos);
        for (int f = 0; f < 30; ++f) {
            sim.setPlayerIntent({0, 0}, false, false);
            sim.update();
        }
        CHECK(sim.lives() == livesBefore);
        CHECK(sim.score() == scoreBefore);  // no pickup award either
    }
    {
        Simulation sim(data, 11);
        sim.startStage(3, Game::modsFor(Difficulty::Ace));
        sim.setScore(100000);
        const int livesBefore = sim.lives();
        sim.debugSpawnPowerup(data.findPowerup("powerup_life"), playerPos);
        for (int f = 0; f < 30; ++f) {
            sim.setPlayerIntent({0, 0}, false, false);
            sim.update();
        }
        CHECK(sim.lives() == livesBefore + 1);
    }
}

// Every enemy-death drop path respects eligibility: random table, forced
// (scripted) drops and weapon-specific drops all substitute or skip, and
// never spawn a dead pickup.
void test_powerup_enemy_drops() {
    // 1) Random drop table: fully-topped player -> only weapon switches /
    //    1UPs may drop, never bomb/repair/generic upgrade.
    {
        GameData data = puData(R"([
          { "name": "dropper", "hp": 1, "score": 10, "speed": 0,
            "path": "static", "drop": "random", "dropChance": 1.0 }
        ])");
        GameData run = data;
        StageDef stage;
        stage.name = "drops";
        stage.scrollSpeed = 60.0f;
        stage.duration = 300.0f;
        stage.bossTime = 1e9f;
        addTimedSpawns(stage, "dropper", 4);
        run.stages.push_back(stage);
        std::string err;
        CHECK(run.linkReferences(err));
        Simulation sim(run, 777);
        sim.startStage(0, {});
        sim.debugSetPlayerState(3, tuning::kBombCap, WeaponClass::Gun, 3);
        const auto kinds = dropKindsFromKills(sim, run, "dropper", 8);
        CHECK(!kinds.empty());
        for (PowerupKind k : kinds) {
            CHECK(k == PowerupKind::Spread || k == PowerupKind::Cannon ||
                  k == PowerupKind::Rocket || k == PowerupKind::Life);
        }
    }

    // 2) Forced (scripted) bomb drop for a full-inventory player: the bomb
    //    is substituted, exactly one useful reward appears instead.
    {
        GameData data = puData(R"([
          { "name": "forcer", "hp": 1, "score": 10, "speed": 0,
            "path": "static" }
        ])");
        GameData run = data;
        StageDef stage;
        stage.name = "forced";
        stage.scrollSpeed = 60.0f;
        stage.duration = 300.0f;
        stage.bossTime = 1e9f;
        SpawnEvent ev;
        ev.trigger = 1.0f;
        ev.enemy = "forcer";
        ev.count = 1;
        ev.x = 150.0f;
        ev.y = 140.0f;
        ev.forceDrop = data.findPowerup("powerup_bomb");
        stage.events.push_back(ev);
        run.stages.push_back(stage);
        std::string err;
        CHECK(run.linkReferences(err));
        Simulation sim(run, 31337);
        sim.startStage(0, {});
        sim.debugSetPlayerState(3, tuning::kBombCap, WeaponClass::Gun, 3);
        const int def = run.findEnemy("forcer");
        for (int f = 0; f < 60 * 4; ++f) {
            sim.setPlayerIntent({0, 0}, false, false);
            sim.update();
            for (std::size_t i = 0; i < sim.entities().size(); ++i) {
                const Entity& e = sim.entities()[i];
                if (e.alive && e.kind == EKind::Enemy && e.enemyDef == def) {
                    sim.debugKillEnemy(static_cast<int>(i));
                    break;
                }
            }
        }
        const auto kinds = livePowerupKinds(sim, run);
        CHECK(kinds.size() == 1);
        CHECK(!hasKind(kinds, PowerupKind::Bomb));  // substituted
        CHECK(!kinds.empty());
    }

    // 3) Weapon-specific drop (rocket) for a rocket-maxed player: the
    //    substitution stays inside the weapon family (never a 1UP here).
    {
        GameData data = puData(R"([
          { "name": "wepdrop", "hp": 1, "score": 10, "speed": 0,
            "path": "static", "drop": "powerup_rocket", "dropChance": 1.0 }
        ])");
        GameData run = data;
        StageDef stage;
        stage.name = "wep";
        stage.scrollSpeed = 60.0f;
        stage.duration = 300.0f;
        stage.bossTime = 1e9f;
        SpawnEvent ev;
        ev.trigger = 1.0f;
        ev.enemy = "wepdrop";
        ev.count = 1;
        ev.x = 150.0f;
        ev.y = 140.0f;
        stage.events.push_back(ev);
        run.stages.push_back(stage);
        std::string err;
        CHECK(run.linkReferences(err));
        Simulation sim(run, 999);
        sim.startStage(0, {});
        sim.debugSetPlayerState(3, tuning::kBombCap, WeaponClass::Rocket, 2);
        const int def = run.findEnemy("wepdrop");
        for (int f = 0; f < 60 * 4; ++f) {
            sim.setPlayerIntent({0, 0}, false, false);
            sim.update();
            for (std::size_t i = 0; i < sim.entities().size(); ++i) {
                const Entity& e = sim.entities()[i];
                if (e.alive && e.kind == EKind::Enemy && e.enemyDef == def) {
                    sim.debugKillEnemy(static_cast<int>(i));
                    break;
                }
            }
        }
        const auto kinds = livePowerupKinds(sim, run);
        CHECK(kinds.size() == 1);
        CHECK(!hasKind(kinds, PowerupKind::Rocket));
        CHECK(!hasKind(kinds, PowerupKind::Life));  // category preserved
        if (!kinds.empty()) {
            const PowerupKind k = kinds[0];
            CHECK(k == PowerupKind::Spread || k == PowerupKind::Cannon);
        }
    }
}

// Formation-wipe reward and boss-defeat reward run through the same gate:
// when the scripted item would be dead, a useful reward takes its place.
void test_powerup_guaranteed_rewards() {
    // Formation wipe: scripted pick is weapon-up OR bomb; fully-loaded
    // player must instead receive a weapon switch / 1UP.
    {
        GameData data = puData(R"([
          { "name": "bfighter", "hp": 1, "score": 10, "speed": 40,
            "path": "straight", "angleDeg": 90 }
        ])");
        GameData run = data;
        StageDef stage;
        stage.name = "formation";
        stage.scrollSpeed = 60.0f;
        stage.duration = 300.0f;
        stage.bossTime = 1e9f;
        SpawnEvent ev;
        ev.trigger = 0.5f;
        ev.enemy = "bfighter";
        ev.formation = "h_line";
        ev.count = 3;
        ev.x = 192.0f;
        ev.y = 120.0f;
        ev.spacing = 50.0f;
        stage.events.push_back(ev);
        run.stages.push_back(stage);
        std::string err;
        CHECK(run.linkReferences(err));
        Simulation sim(run, 5150);
        sim.startStage(0, {});
        sim.debugSetPlayerState(3, tuning::kBombCap, WeaponClass::Gun, 3);
        for (int f = 0; f < 70; ++f) sim.update();
        std::vector<int> members;
        const int def = run.findEnemy("bfighter");
        for (std::size_t i = 0; i < sim.entities().size(); ++i)
            if (sim.entities()[i].alive && sim.entities()[i].kind == EKind::Enemy &&
                sim.entities()[i].enemyDef == def)
                members.push_back(static_cast<int>(i));
        CHECK(members.size() == 3);
        for (int m : members) sim.debugKillEnemy(m);
        sim.update();  // formation controller sees the wipe, drops the reward
        const auto kinds = livePowerupKinds(sim, run);
        CHECK(kinds.size() == 1);
        if (!kinds.empty()) {
            const PowerupKind k = kinds[0];
            CHECK(k == PowerupKind::Spread || k == PowerupKind::Cannon ||
                  k == PowerupKind::Rocket || k == PowerupKind::Life);
        }
    }

    // Boss defeat: all shipped bosses drop a generic weapon upgrade; a
    // gun-maxed player must not get the dead P -- the drop substitutes
    // inside the weapon family (or is skipped when nothing is useful).
    {
        const char* bossesJson = R"([
          { "name": "DROP BOSS", "hullSprite": "boss_battleship_hull",
            "hullWidth": 120, "hullHeight": 80, "hullHp": 40, "hullScore": 100,
            "entryY": 110, "hoverAmp": 0, "components": [],
            "defeatDrop": "powerup_p" }
        ])";
        GameData run = puData("[]", bossesJson);
        StageDef stage;
        stage.name = "bossdrop";
        stage.scrollSpeed = 60.0f;
        stage.duration = 300.0f;
        stage.bossTime = 1e9f;
        run.stages.push_back(stage);
        std::string err;
        CHECK(run.linkReferences(err));

        auto defeatWith = [&](int gunLevel) {
            Simulation sim(run, 1234);
            sim.startStage(0, {});
            sim.debugSetPlayerState(gunLevel == 3 ? 3 : 1,
                                    tuning::kBombCap, WeaponClass::Gun,
                                    gunLevel);
            sim.debugSpawnBoss(0);
            for (int f = 0; f < 60 * 6; ++f) sim.update();  // boss enters
            sim.debugKillBosses();
            for (int f = 0; f < 60 * 5; ++f) sim.update();  // death chain ends
            return livePowerupKinds(sim, run);
        };

        const auto maxed = defeatWith(3);
        CHECK(!hasKind(maxed, PowerupKind::WeaponUp));  // substituted
        // Same boss, player still hungry for upgrades: the intended P
        // itself lands (no gratuitous substitution).
        const auto hungry = defeatWith(1);
        CHECK(hasKind(hungry, PowerupKind::WeaponUp));
    }
}

// Collection-time revalidation: redundant pickups are not consumed, cannot
// overflow the inventory, and never award score-only bonuses.
void test_powerup_pickup_revalidation() {
    GameData data = puData();
    const Vec2 playerPos = {192.0f, 430.0f};  // PlayerInternal default

    // Two bombs land on a player with one slot left: exactly one is
    // consumed; the redundant one keeps drifting uncollected.
    {
        Simulation sim(data, 8);
        sim.startStage(0, {});
        sim.debugSetPlayerState(3, tuning::kBombCap - 1, WeaponClass::Gun, 1);
        sim.debugSpawnPowerup(data.findPowerup("powerup_bomb"), playerPos);
        sim.debugSpawnPowerup(data.findPowerup("powerup_bomb"),
                              playerPos + Vec2{4.0f, 0.0f});
        const int scoreBefore = sim.score();
        for (int f = 0; f < 90; ++f) {
            sim.setPlayerIntent({0, 0}, false, false);
            sim.update();
        }
        CHECK(sim.player().bombs == tuning::kBombCap);  // never overflows
        int taken = 0;
        SimEvent ev;
        while (sim.popEvent(ev))
            if (ev.type == SimEvent::Type::PowerupTaken) ++taken;
        CHECK(taken == 1);
        // One pickup's worth of score (the +50 award), not two.
        CHECK(sim.score() - scoreBefore == 50);
        // The redundant bomb was NOT consumed (still on screen).
        int liveBombs = 0;
        for (const auto& e : sim.entities())
            if (e.alive && e.kind == EKind::Powerup) ++liveBombs;
        CHECK(liveBombs == 1);
    }

    // Maxed player + generic upgrade parked on the ship: never collected,
    // no score, no PowerupTaken.
    {
        Simulation sim(data, 9);
        sim.startStage(0, {});
        sim.debugSetPlayerState(3, 0, WeaponClass::Gun, 3);
        const int scoreBefore = sim.score();
        sim.debugSpawnPowerup(data.findPowerup("powerup_p"), playerPos);
        for (int f = 0; f < 120; ++f) {  // 2 s hovering on the player
            sim.setPlayerIntent({0, 0}, false, false);
            sim.update();
        }
        CHECK(sim.score() == scoreBefore);  // NO score-only bonus
        bool taken = false;
        SimEvent ev;
        while (sim.popEvent(ev))
            if (ev.type == SimEvent::Type::PowerupTaken) taken = true;
        CHECK(!taken);
        CHECK(sim.player().weaponLevel == 3);
    }

    // Repair at full hull: same pass-through behaviour.
    {
        Simulation sim(data, 10);
        sim.startStage(0, {});
        sim.debugSetPlayerState(3, 0, WeaponClass::Gun, 1);
        const int scoreBefore = sim.score();
        sim.debugSpawnPowerup(data.findPowerup("powerup_repair"), playerPos);
        for (int f = 0; f < 120; ++f) {
            sim.setPlayerIntent({0, 0}, false, false);
            sim.update();
        }
        CHECK(sim.score() == scoreBefore);
        CHECK(sim.player().hp == sim.player().maxHp);
    }

    // 1UP: lives are uncapped -> always collectible (preserved behaviour).
    {
        Simulation sim(data, 11);
        sim.startStage(0, {});
        const int livesBefore = sim.lives();
        sim.debugSpawnPowerup(data.findPowerup("powerup_life"), playerPos);
        for (int f = 0; f < 30; ++f) {
            sim.setPlayerIntent({0, 0}, false, false);
            sim.update();
        }
        CHECK(sim.lives() == livesBefore + 1);
    }

    // A useful bomb still awards its +50 exactly once at the cap boundary.
    {
        Simulation sim(data, 12);
        sim.startStage(0, {});
        sim.debugSetPlayerState(3, 0, WeaponClass::Gun, 1);
        const int scoreBefore = sim.score();
        sim.debugSpawnPowerup(data.findPowerup("powerup_bomb"), playerPos);
        for (int f = 0; f < 30; ++f) {
            sim.setPlayerIntent({0, 0}, false, false);
            sim.update();
        }
        CHECK(sim.player().bombs == 1);
        CHECK(sim.score() - scoreBefore == 50);
    }
}
