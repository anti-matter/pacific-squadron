// v1.1.0 difficulty ladder: Easy/Normal unchanged, Hard revised (+33%
// firing frequency over the shipped Hard, more hp/speed/projectile speed
// and boss pressure), Ace appended (+33% again over revised Hard). Also
// pins that every modifier is applied EXACTLY ONCE by the simulation,
// that all four tiers are selectable, and that persisted difficulty values
// validate safely.
#include "test_framework.h"

#include "game/Game.h"
#include "game/GameData.h"
#include "game/Simulation.h"

#include <cmath>
#include <vector>

using namespace ww;

namespace {

// One descending shooter with pinned stats + one plain fighter (for the
// sortie measurements), and one tiny weapon for the shot-speed probe.
GameData ladderData(const char* enemiesJson) {
    const char* weaponsJson = R"([
      { "name": "gun_l1", "pattern": "forward", "damage": 1, "fireInterval": 0.14,
        "speed": 520, "count": 2, "lifetime": 1.4 },
      { "name": "e_gun", "pattern": "aimed", "kind": "enemy_bullet",
        "damage": 1, "fireInterval": 1.0, "speed": 100, "count": 1,
        "lifetime": 6.0 }
    ])";
    GameData data;
    std::string err;
    CHECK(parseWeaponsJson(weaponsJson, data.weapons, err));
    CHECK(parseEnemiesJson(enemiesJson, data.enemies, err));
    return data;
}

int liveEnemyOf(const Simulation& sim, const char* name, const GameData& data) {
    const int def = data.findEnemy(name);
    for (const auto& e : sim.entities())
        if (e.alive && e.kind == EKind::Enemy && e.enemyDef == def)
            return e.maxHp;
    return -1;  // none alive
}

const Entity* firstEnemyEntityOf(const Simulation& sim, const char* name,
                                 const GameData& data) {
    const int def = data.findEnemy(name);
    for (const auto& e : sim.entities())
        if (e.alive && e.kind == EKind::Enemy && e.enemyDef == def) return &e;
    return nullptr;
}

const Entity* firstEnemyShot(const Simulation& sim) {
    for (const auto& e : sim.entities())
        if (e.alive && e.kind == EKind::Shot && e.team == Team::Enemy)
            return &e;
    return nullptr;
}

void tapKey(Game& game, void (*setter)(GameInput&, bool)) {
    GameInput on{};
    setter(on, true);
    game.submitInput(on);
    game.update(1.0f / 60.0f);
    GameInput off{};
    setter(off, false);
    game.submitInput(off);
    game.update(1.0f / 60.0f);
}
void setRight(GameInput& g, bool v) { g.right = v; }
void setLeft(GameInput& g, bool v) { g.left = v; }
void setDown(GameInput& g, bool v) { g.down = v; }
void setConfirm(GameInput& g, bool v) { g.confirm = v; }

}  // namespace

// The tuning table itself: pinned values, the 33% interval steps, and
// strict monotonic pressure Easy -> Normal -> Hard -> Ace.
void test_difficulty_ladder() {
    CHECK(static_cast<int>(Difficulty::Easy) == 0);
    CHECK(static_cast<int>(Difficulty::Normal) == 1);
    CHECK(static_cast<int>(Difficulty::Hard) == 2);
    CHECK(static_cast<int>(Difficulty::Ace) == 3);
    CHECK(kDifficultyCount == 4);

    const DifficultyMods e = Game::modsFor(Difficulty::Easy);
    const DifficultyMods n = Game::modsFor(Difficulty::Normal);
    const DifficultyMods h = Game::modsFor(Difficulty::Hard);
    const DifficultyMods a = Game::modsFor(Difficulty::Ace);

    // Easy and Normal are bit-identical to the shipped v1.0.x tuning, with
    // the new v1.1.0 fields neutral (1.0).
    CHECK(e.hpMul == 0.8f && e.rateMul == 1.35f && e.speedMul == 0.9f);
    CHECK(e.shotSpeedMul == 1.0f && e.bossPressureMul == 1.0f);
    CHECK(e.lifeDropMul == 1.0f);
    CHECK(e.lifeMinStageIndex == 0 && e.lifeMinScore == 0);
    CHECK(n.hpMul == 1.0f && n.rateMul == 1.0f && n.speedMul == 1.0f);
    CHECK(n.shotSpeedMul == 1.0f && n.bossPressureMul == 1.0f);
    CHECK(n.lifeDropMul == 1.0f);
    CHECK(n.lifeMinStageIndex == 0 && n.lifeMinScore == 0);

    // Revised Hard pins.
    CHECK(h.hpMul == 1.4f);
    CHECK(h.speedMul == 1.2f);
    CHECK(h.shotSpeedMul == 1.1f);
    CHECK(h.bossPressureMul == 0.75f);
    // Extra-life drops are halved on the harder tiers (1UPs were far too
    // frequent there); Easy/Normal keep the shipped weight.
    CHECK(h.lifeDropMul == 0.5f);
    // ...and gated out entirely until level 4 (stage index 3) and a
    // cumulative 100,000 points.
    CHECK(h.lifeMinStageIndex == 3 && h.lifeMinScore == 100000);
    // Ace pins.
    CHECK(a.hpMul == 1.55f);
    CHECK(a.speedMul == 1.3f);
    CHECK(a.shotSpeedMul == 1.2f);
    CHECK(a.lifeDropMul == 0.5f);
    CHECK(a.lifeMinStageIndex == 3 && a.lifeMinScore == 100000);

    // Firing INTERVAL steps: the shipped Hard interval (0.72) divided by
    // 1.33 per tier -> +33% enemy firing frequency at each step, ~77%
    // cumulative for Ace over the ORIGINAL hard.
    const float oldHard = 0.72f;
    CHECK_NEAR(h.rateMul, 0.54135f, 2e-5f);
    CHECK_NEAR(a.rateMul, 0.40703f, 2e-5f);
    CHECK_NEAR(oldHard / h.rateMul, 1.33f, 1e-3f);
    CHECK_NEAR(h.rateMul / a.rateMul, 1.33f, 1e-3f);
    CHECK_NEAR(oldHard / a.rateMul, 1.33f * 1.33f, 3e-3f);
    CHECK_NEAR(a.bossPressureMul / h.bossPressureMul, 1.0f / 1.33f, 1e-3f);

    // Strictly more pressure toward Ace: shorter firing interval, more
    // hp / movement / projectile speed, tighter boss cadence.
    CHECK(e.rateMul > n.rateMul);
    CHECK(n.rateMul > h.rateMul);
    CHECK(h.rateMul > a.rateMul);
    CHECK(e.hpMul < n.hpMul && n.hpMul < h.hpMul && h.hpMul < a.hpMul);
    CHECK(e.speedMul < n.speedMul && n.speedMul < h.speedMul &&
          h.speedMul < a.speedMul);
    CHECK(h.shotSpeedMul < a.shotSpeedMul);
    CHECK(a.bossPressureMul < h.bossPressureMul);
    CHECK(h.hpMul > 1.25f && h.speedMul > 1.1f);  // vs the shipped Hard
}

namespace {

// Runs a shooter-descends-the-screen stage under `mods` and reports the
// spawned enemy's pinned fields plus the first enemy shot's speed.
struct ApplyProbe {
    int hp = 0;
    double moveSpeed = -1.0;
    double rateMul = -1.0;
    double shotSpeed = -1.0;
};

ApplyProbe runApplyProbe(const GameData& base, DifficultyMods mods) {
    GameData data = base;
    StageDef stage;
    stage.name = "apply";
    stage.scrollSpeed = 60.0f;
    stage.duration = 300.0f;
    stage.bossTime = 1e9f;
    SpawnEvent ev;
    ev.trigger = 0.5f;
    ev.enemy = "probe_shooter";
    ev.count = 1;
    ev.x = 192.0f;
    ev.y = 60.0f;
    stage.events.push_back(ev);
    data.stages.push_back(stage);
    std::string err;
    CHECK(data.linkReferences(err));

    Simulation sim(data, 99);
    sim.startStage(0, mods);
    sim.setGodMode(true);
    ApplyProbe p;
    for (int f = 0; f < 60 * 3; ++f) {
        sim.setPlayerIntent({0, 0}, false, false);
        sim.update();
        if (p.hp == 0) {
            const Entity* e = firstEnemyEntityOf(sim, "probe_shooter", data);
            if (e) {
                p.hp = e->maxHp;
                p.moveSpeed = static_cast<double>(e->move.speed);
                p.rateMul = static_cast<double>(e->rateMul);
            }
        }
        if (p.shotSpeed < 0.0) {
            const Entity* s = firstEnemyShot(sim);
            if (s) {
                const double vx = static_cast<double>(s->vel.x);
                const double vy = static_cast<double>(s->vel.y);
                p.shotSpeed = std::sqrt(vx * vx + vy * vy);
            }
        }
        if (p.hp != 0 && p.shotSpeed > 0.0) break;
    }
    return p;
}

}  // namespace

// The sim applies each modifier exactly once: enemy hp/move-speed/fire
// interval/shot speed under Hard match def x mod, never def x mod^2. The
// probe enemy fires an aimed 100 px/s bullet and has hp 10 / speed 50.
void test_difficulty_application() {
    const char* enemiesJson = R"([
      { "name": "probe_shooter", "hp": 10, "score": 100, "speed": 50,
        "path": "straight", "angleDeg": 90, "weapon": "e_gun",
        "fireInterval": 1.0, "firstFireDelay": 0.2, "aimAtPlayer": true }
    ])";
    GameData base = ladderData(enemiesJson);

    const ApplyProbe n = runApplyProbe(base, Game::modsFor(Difficulty::Normal));
    CHECK(n.hp == 10);
    CHECK_NEAR(n.moveSpeed, 50.0, 1e-2);
    CHECK_NEAR(n.rateMul, 1.0, 1e-5);
    CHECK_NEAR(n.shotSpeed, 100.0, 1e-1);

    const DifficultyMods h = Game::modsFor(Difficulty::Hard);
    const ApplyProbe hp_ = runApplyProbe(base, h);
    CHECK(hp_.hp == 14);                        // round(10 * 1.4)
    CHECK_NEAR(hp_.moveSpeed, 50.0 * static_cast<double>(h.speedMul), 1e-2);
    CHECK_NEAR(hp_.rateMul, h.rateMul, 1e-5);
    CHECK_NEAR(hp_.shotSpeed,
               100.0 * static_cast<double>(h.shotSpeedMul), 1e-1);  // 110

    const DifficultyMods a = Game::modsFor(Difficulty::Ace);
    const ApplyProbe ap = runApplyProbe(base, a);
    // round(10 * hpMul) via the SAME formula the sim uses (15.5 sits on a
    // float rounding knife edge; the pin that matters is "once, not twice"
    // - a double-scaled spawn would read 24).
    CHECK(ap.hp == std::max(1, static_cast<int>(
                                   std::lroundf(10.0f * a.hpMul))));
    CHECK(ap.hp > n.hp);
    CHECK_NEAR(ap.moveSpeed, 50.0 * static_cast<double>(a.speedMul), 1e-2);
    CHECK_NEAR(ap.rateMul, a.rateMul, 1e-5);
    CHECK_NEAR(ap.shotSpeed,
               100.0 * static_cast<double>(a.shotSpeedMul), 1e-1);  // 120

    // Player bullets are NEVER touched by shotSpeedMul: fire the player gun
    // under Ace and pin the bullet speed at the weapon def value.
    {
        GameData data = base;
        StageDef stage;
        stage.name = "player shots";
        stage.scrollSpeed = 60.0f;
        stage.duration = 300.0f;
        stage.bossTime = 1e9f;
        data.stages.push_back(stage);
        std::string err;
        CHECK(data.linkReferences(err));
        Simulation sim(data, 5);
        sim.startStage(0, Game::modsFor(Difficulty::Ace));
        for (int f = 0; f < 120; ++f) {
            sim.setPlayerIntent({0, 0}, true, false);
            sim.update();
        }
        double sp = -1.0;
        for (const auto& e : sim.entities()) {
            if (e.alive && e.kind == EKind::Shot && e.team == Team::Player) {
                const double vx = static_cast<double>(e.vel.x);
                const double vy = static_cast<double>(e.vel.y);
                sp = std::sqrt(vx * vx + vy * vy);
                break;
            }
        }
        CHECK_NEAR(sp, 520.0, 1e-1);  // gun_l1 speed, unscaled
    }
}

// Boss pressure: the carrier's first air sortie lands 25% earlier under
// Hard (bossPressureMul) for the same seed, i.e. the same rng draw; the
// sortie-launched fighters themselves receive the difficulty mods exactly
// once (hp x hpMul, move speed x speedMul - the v1.0.x double-scaling
// trap).
void test_difficulty_boss_pressure() {
    const char* enemiesJson = R"([
      { "name": "probe_shooter", "hp": 10, "score": 100, "speed": 50,
        "path": "straight", "angleDeg": 90, "weapon": "e_gun",
        "fireInterval": 1.0, "firstFireDelay": 0.2, "aimAtPlayer": true },
      { "name": "sortie_fighter", "hp": 2, "score": 100, "speed": 60,
        "path": "straight", "angleDeg": 100 }
    ])";
    const char* bossesJson = R"([
      { "name": "SORTIE BOSS", "hullSprite": "boss_carrier_hull",
        "hullWidth": 150, "hullHeight": 90, "hullHp": 5000, "hullScore": 100,
        "entryY": 110, "hoverAmp": 0, "components": [],
        "sortieEnemy": "sortie_fighter", "sortieInterval": 10.0,
        "sortieCount": 1 }
    ])";

    auto firstSortie = [&](DifficultyMods mods) -> double {
        GameData data = ladderData(enemiesJson);
        std::string err;
        CHECK(parseBossesJson(bossesJson, data.bosses, err));
        StageDef stage;
        stage.name = "sortie";
        stage.scrollSpeed = 60.0f;
        stage.duration = 300.0f;
        stage.bossTime = 1e9f;
        data.stages.push_back(stage);
        CHECK(data.linkReferences(err));

        Simulation sim(data, 2024);
        sim.startStage(0, mods);
        sim.setGodMode(true);
        sim.debugSpawnBoss(0);
        for (int f = 0; f < 60 * 40; ++f) {
            sim.setPlayerIntent({0, 0}, false, false);
            sim.update();
            if (firstEnemyEntityOf(sim, "sortie_fighter", data) != nullptr)
                return static_cast<double>(sim.director().time());
        }
        return -1.0;
    };

    const double tN = firstSortie(Game::modsFor(Difficulty::Normal));
    const double tH = firstSortie(Game::modsFor(Difficulty::Hard));
    const double tA = firstSortie(Game::modsFor(Difficulty::Ace));
    CHECK(tN > 0.0 && tH > 0.0 && tA > 0.0);
    CHECK(tA < tH && tH < tN);
    // Same seed => same rng draw, so the entry delay cancels and the
    // sortie-delay ratio mirrors bossPressureMul within one frame.
    const DifficultyMods h = Game::modsFor(Difficulty::Hard);
    const DifficultyMods a = Game::modsFor(Difficulty::Ace);
    const double entry = 200.0 / 45.0;  // boss descent -90 -> 110 px at 45/s
    const double base = 10.0 * 0.55;    // first-sortie timer
    CHECK_NEAR((tN - entry) / base, 1.0, 0.02);  // Normal: unscaled timer
    CHECK_NEAR((tN - entry) / (tH - entry),
               1.0 / static_cast<double>(h.bossPressureMul), 0.05);
    CHECK_NEAR((tH - entry) / (tA - entry),
               static_cast<double>(h.bossPressureMul) /
                   static_cast<double>(a.bossPressureMul),
               0.05);

    // Sortie fighters carry the difficulty mods once: hp = round(2*1.4),
    // move speed = 60 * speedMul (a double-scaled spawn would read 60*1.2
    // *1.2 = 86.4).
    {
        GameData data = ladderData(enemiesJson);
        std::string err;
        CHECK(parseBossesJson(bossesJson, data.bosses, err));
        StageDef stage;
        stage.name = "sortie";
        stage.scrollSpeed = 60.0f;
        stage.duration = 300.0f;
        stage.bossTime = 1e9f;
        data.stages.push_back(stage);
        CHECK(data.linkReferences(err));
        Simulation sim(data, 2024);
        sim.startStage(0, h);
        sim.setGodMode(true);
        sim.debugSpawnBoss(0);
        const Entity* fighter = nullptr;
        for (int f = 0; f < 60 * 20 && !fighter; ++f) {
            sim.setPlayerIntent({0, 0}, false, false);
            sim.update();
            fighter = firstEnemyEntityOf(sim, "sortie_fighter", data);
        }
        CHECK(fighter != nullptr);
        if (fighter) {
            CHECK(liveEnemyOf(sim, "sortie_fighter", data) ==
                  std::max(1, static_cast<int>(std::lroundf(2.0f * h.hpMul))));
            CHECK_NEAR(fighter->move.speed,
                       60.0 * static_cast<double>(h.speedMul), 1e-2);
            CHECK_NEAR(fighter->rateMul, h.rateMul, 1e-5);
        }
    }

    // Boss hull + component hp scale with hpMul once (probe: hull 100 -> 140
    // on Hard, component 20 -> 28), and boss components keep rateMul =
    // mods.rateMul.
    {
        const char* armedBoss = R"([
          { "name": "ARMED BOSS", "hullSprite": "boss_battleship_hull",
            "hullWidth": 120, "hullHeight": 80, "hullHp": 100,
            "hullScore": 100, "entryY": 110, "hoverAmp": 0,
            "components": [
              { "name": "turret", "sprite": "boss_turret", "offsetX": -30,
                "offsetY": 0, "width": 24, "height": 24, "hp": 20,
                "score": 100, "weapon": "e_gun", "fireInterval": 2.0 }
            ] }
        ])";
        GameData data = ladderData(enemiesJson);
        std::string err;
        CHECK(parseBossesJson(armedBoss, data.bosses, err));
        StageDef stage;
        stage.name = "armed";
        stage.scrollSpeed = 60.0f;
        stage.duration = 300.0f;
        stage.bossTime = 1e9f;
        data.stages.push_back(stage);
        CHECK(data.linkReferences(err));
        Simulation sim(data, 7);
        sim.startStage(0, h);
        sim.setGodMode(true);
        sim.debugSpawnBoss(0);
        int hullHp = 0, compHp = 0;
        double compRate = -1.0;
        for (const auto& e : sim.entities()) {
            if (!e.alive) continue;
            if (e.kind == EKind::BossHull) hullHp = e.maxHp;
            if (e.kind == EKind::BossComponent) {
                compHp = e.maxHp;
                compRate = static_cast<double>(e.rateMul);
            }
        }
        CHECK(hullHp == 140);   // 100 * 1.4
        CHECK(compHp == 28);    // 20 * 1.4
        CHECK_NEAR(compRate, h.rateMul, 1e-5);
    }
}

// All four tiers are selectable from the Options menu (keyboard edges
// already feed the same GameInput left/right the gamepad uses), clamped at
// the ends, and each change requests a settings save. Selecting Ace must
// also drive the simulation's scroll rate (modsFor wiring through
// startStage).
void test_difficulty_selection() {
    GameData data;
    StageDef stage;
    stage.name = "wire";
    stage.scrollSpeed = 60.0f;
    stage.duration = 300.0f;
    stage.bossTime = 1e9f;
    data.stages.push_back(stage);
    std::string err;
    CHECK(data.linkReferences(err));

    Game game(data);
    CHECK(game.settings().difficulty == Difficulty::Normal);

    // Title: walk down to OPTIONS (index 3) and enter.
    for (int i = 0; i < 3; ++i) tapKey(game, setDown);
    tapKey(game, setConfirm);
    CHECK(game.state() == GameState::Options);
    CHECK(game.menuSelection() == 0);  // difficulty row is first

    auto saves = [&game] {
        int n = 0;
        GameEvent ev;
        while (game.popEvent(ev))
            if (ev.type == GameEvent::Type::SaveSettings) ++n;
        return n;
    };

    // NORMAL -> HARD -> ACE, clamped at ACE.
    tapKey(game, setRight);
    CHECK(game.settings().difficulty == Difficulty::Hard);
    tapKey(game, setRight);
    CHECK(game.settings().difficulty == Difficulty::Ace);
    tapKey(game, setRight);
    CHECK(game.settings().difficulty == Difficulty::Ace);
    // The value row emits SaveSettings on every press (pre-existing v1.0.x
    // behaviour, clamped presses included); only the VALUE is guarded.
    CHECK(saves() == 3);

    // ACE -> ... -> EASY, clamped at EASY.
    for (int i = 0; i < 3; ++i) tapKey(game, setLeft);
    CHECK(game.settings().difficulty == Difficulty::Easy);
    tapKey(game, setLeft);
    CHECK(game.settings().difficulty == Difficulty::Easy);

    // Persisted int round-trip (settings.json stores static_cast<int>).
    game.settings().difficulty = Difficulty::Ace;
    CHECK(static_cast<int>(game.settings().difficulty) == 3);
    CHECK(difficultyFromInt(static_cast<int>(game.settings().difficulty)) ==
          Difficulty::Ace);

    // Corrupt / out-of-range persisted values fall back to NORMAL, never
    // index out of bounds.
    CHECK(difficultyFromInt(-1) == Difficulty::Normal);
    CHECK(difficultyFromInt(kDifficultyCount) == Difficulty::Normal);
    CHECK(difficultyFromInt(255) == Difficulty::Normal);
    CHECK(difficultyFromInt(0) == Difficulty::Easy);
    CHECK(difficultyFromInt(1) == Difficulty::Normal);
    CHECK(difficultyFromInt(2) == Difficulty::Hard);
    CHECK(difficultyFromInt(3) == Difficulty::Ace);

    // Names for all four tiers.
    CHECK(std::string(difficultyName(Difficulty::Easy)) == "EASY");
    CHECK(std::string(difficultyName(Difficulty::Normal)) == "NORMAL");
    CHECK(std::string(difficultyName(Difficulty::Hard)) == "HARD");
    CHECK(std::string(difficultyName(Difficulty::Ace)) == "ACE");

    // The selected tier reaches the sim: Ace scrollMul 1.3 on a 60 px/s
    // stage -> 78 px/s world scroll.
    Game game2(data);
    game2.settings().difficulty = Difficulty::Ace;
    game2.debugStartAtStage(0);
    CHECK_NEAR(game2.sim().director().scrollRate(),
               60.0f * Game::modsFor(Difficulty::Ace).speedMul, 1e-3);
    Game game3(data);
    game3.settings().difficulty = Difficulty::Hard;
    game3.debugStartAtStage(0);
    CHECK_NEAR(game3.sim().director().scrollRate(),
               60.0f * Game::modsFor(Difficulty::Hard).speedMul, 1e-3);
}
