#include "game/Simulation.h"

#include "game/Coastline.h"
#include "game/Tuning.h"

#include <algorithm>
#include <cmath>

namespace ww {

TerrainKind terrainAt(const StageDef& stage, float scrollY) {
    if (stage.terrain.empty()) return TerrainKind::Ocean;
    TerrainKind kind = stage.terrain.front().kind;
    for (const auto& seg : stage.terrain) {
        if (scrollY >= seg.fromY) kind = seg.kind;
    }
    return kind;
}

// Shot collider sizes (shared with the debug overlay; declared in Simulation.h).

void shotSize(ShotKind kind, float& w, float& h) {
    switch (kind) {
    case ShotKind::PlayerBullet:  w = 4.0f; h = 8.0f;  break;
    case ShotKind::PlayerCannon:  w = 7.0f; h = 12.0f; break;
    case ShotKind::PlayerRocket:  w = 6.0f; h = 13.0f; break;
    case ShotKind::EnemyBullet:   w = 5.0f; h = 5.0f;  break;
    case ShotKind::EnemyShell:    w = 8.0f; h = 8.0f;  break;
    case ShotKind::EnemyFlak:     w = 7.0f; h = 7.0f;  break;
    }
}

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
namespace {

constexpr float kMargin = 40.0f;

// Does the world row under a screen position offer visually solid ground
// (see Coastline.h)? Mapping matches the terrain renderer exactly.
bool groundHoldsAtScreenY(const LevelDirector& dir, float screenY) {
    const StageDef* sd = dir.stageDef();
    if (!sd || sd->terrain.empty()) return true;
    return groundSurfaceAt(*sd, dir.scrollY() + kPlayH - screenY);
}

// Does the world row under a ship's screen position offer visually open
// water (see Coastline.h)? The bow hangs below the centre on screen.
bool seaHoldsAtScreenY(const LevelDirector& dir, float screenY, float bowDrop) {
    const StageDef* sd = dir.stageDef();
    if (!sd || sd->terrain.empty()) return true;
    return seaSurfaceAt(*sd, dir.scrollY() + kPlayH - (screenY + bowDrop));
}

Vec2 playerAimDir(Vec2 from, Vec2 to) {
    Vec2 d = to - from;
    if (lengthSq(d) < 1e-6f) return {0.0f, -1.0f};
    return normalize(d);
}


std::uint32_t rgba(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    return (static_cast<std::uint32_t>(r) << 24) |
           (static_cast<std::uint32_t>(g) << 16) |
           (static_cast<std::uint32_t>(b) << 8) | a;
}

}  // namespace

Simulation::Simulation(const GameData& data, std::uint64_t seed)
    : data_(data), rng_(seed) {}

// ---------------------------------------------------------------------------
// Pool management
// ---------------------------------------------------------------------------
int Simulation::alloc() {
    poolDirty_ = true;
    if (!freeList_.empty()) {
        const int i = freeList_.back();
        freeList_.pop_back();
        Entity& e = pool_[static_cast<std::size_t>(i)];
        e = Entity{};
        e.alive = true;
        ++liveCount_;
        return i;
    }
    pool_.push_back(Entity{});
    Entity& e = pool_.back();
    e.alive = true;
    ++liveCount_;
    return static_cast<int>(pool_.size()) - 1;
}

void Simulation::kill(int i) {
    Entity& e = pool_[static_cast<std::size_t>(i)];
    if (!e.alive) return;
    e.alive = false;
    if (e.kind == EKind::Shot) --shotCount_;
    --liveCount_;
    // Drop formation membership immediately: the index goes straight to
    // freeList_, and a spawn before the next updateFormations sweep could
    // reuse it, which would leave the stale formation holding a live
    // stranger (hijacked positions, and members never empties so the
    // formation never completes).
    if (e.kind == EKind::Enemy && e.formation >= 0) {
        for (auto& f : formations_) {
            if (f.id != e.formation) continue;
            f.members.erase(std::remove(f.members.begin(), f.members.end(), i),
                            f.members.end());
            f.aliveCount = static_cast<int>(f.members.size());
            break;
        }
    }
    // Boss hull/component slots are PINNED for the whole encounter: bosses_
    // stores raw pool indices (armor gate, death chain). If a dead
    // component's index were recycled by a new shot/enemy, the gate would
    // read it as "component still alive" and make the hull invulnerable
    // (bar stuck at the hull-only fraction). Compaction is likewise paused
    // while a boss is alive (see compactIfNeeded).
    if (e.kind != EKind::BossHull && e.kind != EKind::BossComponent)
        freeList_.push_back(static_cast<std::uint16_t>(i));
}

void Simulation::compactPool() {
    // Rebuild the pool keeping only live entities, remapping every raw
    // entity index still referenced. Formations hold members by pool index:
    // without the remap a compacted formation points at shifted strangers
    // (ships drop out of their controller, stop moving AND stop being held,
    // then slide landward with the terrain while the world scrolls under
    // their frozen screen position — the stage-5/6 beached-ships report).
    std::vector<int> remap(pool_.size(), -1);
    std::vector<Entity> dense;
    dense.reserve(pool_.size());
    for (std::size_t i = 0; i < pool_.size(); ++i)
        if (pool_[i].alive) {
            remap[i] = static_cast<int>(dense.size());
            dense.push_back(pool_[i]);
        }
    pool_ = std::move(dense);
    freeList_.clear();
    for (auto& f : formations_) {
        std::vector<int> kept;
        kept.reserve(f.members.size());
        for (const int old : f.members)
            if (old >= 0 && old < static_cast<int>(remap.size()) &&
                remap[static_cast<std::size_t>(old)] >= 0)
                kept.push_back(remap[static_cast<std::size_t>(old)]);
        f.members = std::move(kept);
        f.aliveCount = static_cast<int>(f.members.size());
    }
    // `rammed` is filled/consumed within one updateEnemies pass and
    // compaction never runs mid-pass, so no other index holders exist:
    // boss slots are guarded by the caller, e.formation is a formation id.
}

void Simulation::compactIfNeeded() {
    // Keep the pool from growing unbounded after heavy fights.
    // Never while a boss is active: bosses_ holds raw entity indices.
    for (const auto& b : bosses_)
        if (b.state < 3) return;
    if (pool_.size() > 256 && freeList_.size() * 2 > pool_.size())
        compactPool();
}

bool Simulation::popEvent(SimEvent& out) {
    if (eventRead_ >= events_.size()) {
        events_.clear();
        eventRead_ = 0;
        return false;
    }
    out = events_[eventRead_++];
    return true;
}

// ---------------------------------------------------------------------------
// Stage lifecycle
// ---------------------------------------------------------------------------
void Simulation::startStage(int stageIndex, DifficultyMods mods) {
    mods_ = mods;
    stageIndex_ = stageIndex;
    for (auto& e : pool_) e.alive = false;
    pool_.clear();
    freeList_.clear();
    liveCount_ = shotCount_ = 0;
    formations_.clear();
    bosses_.clear();
    particles_.clear();
    explosions_.clear();
    spawnQueue_.clear();
    events_.clear();
    eventRead_ = 0;
    score_ = 0;

    player_ = PlayerInternal{};
    if (stageIndex < static_cast<int>(data_.stages.size())) {
        director_.load(data_.stages[static_cast<std::size_t>(stageIndex)]);
        // The difficulty scroll factor belongs to the world clock itself so
        // terrain and ground units can never diverge (see LevelScript.h).
        director_.setScrollMul(mods.speedMul);
    }
}

PlayerStateView Simulation::playerView() const {
    PlayerStateView view;
    view.pos = player_.pos;
    view.vel = player_.vel;
    view.lives = player_.lives;
    view.hp = player_.hp;
    view.maxHp = player_.maxHp;
    view.bombs = player_.bombs;
    view.weapon = player_.weapon;
    view.weaponLevel = player_.weaponLevel;
    view.alive = player_.alive;
    view.invulnerable = player_.invuln > 0.0f;
    view.specialTimer = player_.specialTimer;
    view.respawnTimer = player_.respawnTimer;
    view.bank = player_.bank;
    return view;
}

void Simulation::setPlayerIntent(Vec2 moveDir, bool fire, bool special) {
    moveDir_ = moveDir;
    fireHeld_ = fire;
    specialHeld_ = special;
}

// ---------------------------------------------------------------------------
// Main update
// ---------------------------------------------------------------------------
void Simulation::update() {
    const float dt = kSimDt;

    // Boss arena: once the boss has fully entered the scene (entry done,
    // state >= 1) the world scroll freezes until the fight is over, so the
    // battle takes place over one fixed location — terrain stops translating
    // and ground units stay welded to it (scrollRate is the single source).
    // While the boss is still descending, the world keeps scrolling.
    bool bossEngaged = false;
    for (const auto& b : bosses_)
        if (b.state == 1 || b.state == 2) { bossEngaged = true; break; }
    director_.setScrollFrozen(bossEngaged);

    // Director -> spawn queue -> world.
    director_.update(dt, spawnQueue_);
    const float now = director_.time();
    for (auto it = spawnQueue_.begin(); it != spawnQueue_.end();) {
        if (it->time <= now) {
            if (it->bossRef >= 0) {
                spawnBoss(it->bossRef);
                it = spawnQueue_.erase(it);
            } else if (seaArenaActive() &&
                       data_.enemies[static_cast<std::size_t>(it->enemyRef)].ground) {
                // Open-sea boss arena: the fight is over one fixed location,
                // so terrain-borne escorts (gun emplacements AND ships, which
                // would slide across the frozen ocean like stray turrets) are
                // dropped from the queue while the arena boss is alive.
                it = spawnQueue_.erase(it);
            } else if (groundSpawnMismatch(*it)) {
                // Units welded to terrain must appear on the right surface:
                // land units never on open water, ships never on land. When
                // an event's trigger lands on the wrong surface (stage-data
                // mistiming), land units wait briefly for the correct
                // terrain to scroll in and are dropped if it never does;
                // ships are dropped immediately (waiting would burst whole
                // escorts into a later, unrelated part of the stage).
                const bool ship =
                    data_.enemies[static_cast<std::size_t>(it->enemyRef)].ship;
                if (ship || now - it->time > 10.0f)
                    it = spawnQueue_.erase(it);
                else
                    ++it;
            } else {
                int formationId = -1;
                auto fit = std::find_if(formations_.begin(), formations_.end(),
                                        [&](const FormationInstance& f) {
                                            return f.id == it->formation;
                                        });
                if (it->formation >= 0 && fit == formations_.end()) {
                    // First member of a fresh formation: create the group.
                    FormationInstance f;
                    f.id = it->formation;
                    f.totalCount = 0;
                    // Count all queued members sharing this formation.
                    for (const auto& r : spawnQueue_)
                        if (r.formation == it->formation) ++f.totalCount;
                    f.offsets =
                        formationOffsets(it->shape, f.totalCount, it->spacing);
                    f.anchor = it->pos;
                    f.enemyDefRef = it->enemyRef;
                    const EnemyDef& def =
                        data_.enemies[static_cast<std::size_t>(it->enemyRef)];
                    f.lead = formationLeadState(def, it->shape, it->pos,
                                                it->speedMul * mods_.speedMul);
                    f.scrollsWithTerrain = def.ground;
                    f.holdsAtShore = def.ground && !def.ship;
                    f.holdsAtSea = def.ground && def.ship;
                    f.seaBowDrop =
                        def.ship ? static_cast<float>(def.height) * 0.5f : 0.0f;
                    if (it->pathRef >= 0 &&
                        it->pathRef < static_cast<int>(data_.paths.size())) {
                        f.lead.pathRef = it->pathRef;
                        f.lead.pattern =
                            data_.paths[static_cast<std::size_t>(it->pathRef)]
                                                .points.size() == 4
                                ? MovePattern::Bezier
                                : MovePattern::Waypoints;
                    }
                    formations_.push_back(std::move(f));
                    formationId = it->formation;
                } else if (it->formation >= 0) {
                    formationId = it->formation;
                }
                spawnEnemy(it->enemyRef, it->pos, it->hpMul, it->rateMul,
                           it->speedMul, it->forceDrop, formationId,
                           formationId >= 0 ? -1 : it->pathRef);
                it = spawnQueue_.erase(it);
            }
        } else {
            ++it;
        }
    }

    updatePlayer(dt);
    updateFormations(dt);
    updateEnemies(dt);
    updateShots(dt);
    updatePowerups(dt);
    updateBosses(dt);
    updateEffects(dt);
    buildColliders();
    resolveCollisions();
    compactIfNeeded();
}

// ---------------------------------------------------------------------------
// Player
// ---------------------------------------------------------------------------
namespace {
int weaponClassMaxLevel(WeaponClass c) {
    return c == WeaponClass::Gun ? 3 : 2;
}
}  // namespace

static int playerWeaponRef(const GameData& data, WeaponClass w, int level) {
    static const char* names[] = {"gun", "spread", "cannon", "rocket"};
    level = clamp(level, 1, weaponClassMaxLevel(w));
    const std::string n = std::string(names[static_cast<int>(w)]) +
                          "_l" + std::to_string(level);
    int ref = data.findWeapon(n);
    if (ref < 0) ref = data.findWeapon("gun_l1");
    return ref;
}

void Simulation::updatePlayer(float dt) {
    PlayerInternal& p = player_;

    if (!p.alive) {
        p.respawnTimer -= dt;
        if (p.respawnTimer <= 0.0f && p.lives >= 0) {
            p.alive = true;
            p.pos = {tuning::kRespawnX, tuning::kRespawnY};
            p.hp = p.maxHp;
            p.invuln = tuning::kRespawnInvuln;
            p.weaponLevel = std::max(1, p.weaponLevel - 1);
            p.fireCooldown = tuning::kRespawnGrace;
            p.burstLeft = 0;
        }
        return;
    }

    p.invuln = std::max(0.0f, p.invuln - dt);
    p.specialTimer = std::max(0.0f, p.specialTimer - dt);
    p.fireCooldown = std::max(0.0f, p.fireCooldown - dt);

    // Movement: immediate arcade response, 8 directions.
    const float kSpeed = tuning::kPlayerSpeed;
    Vec2 dir = moveDir_;
    if (lengthSq(dir) > 1.0f) dir = normalize(dir);
    p.vel = dir * kSpeed;  // informational (debug overlay); movement is instant
    p.pos = p.pos + dir * (kSpeed * dt);
    p.pos.x = clamp(p.pos.x, tuning::kPlayerMarginX, kPlayW - tuning::kPlayerMarginX);
    p.pos.y = clamp(p.pos.y, tuning::kPlayerMarginTop,
                kPlayH - tuning::kPlayerMarginBottom);
    p.bank = lerp(p.bank, dir.x, smoothFactor(14.0f, dt));

    // Special / BOMB. Clears every enemy bullet on screen and destroys all
    // enemy aircraft, ships and ground targets within reach; bosses only
    // lose 20% of max hp per part (the hull stays armor-gated like bullets).
    const bool specialPressed = (specialHeld_ || playerBombWanted_) && !prevSpecialHeld_;
    prevSpecialHeld_ = specialHeld_;
    playerBombWanted_ = false;
    if (specialPressed && p.bombs > 0 && p.specialTimer <= 0.0f) {
        --p.bombs;
        p.specialTimer = tuning::kSpecialDuration;
        p.invuln = std::max(p.invuln, tuning::kSpecialInvuln);
        events_.push_back({SimEvent::Type::BombUsed, "bomb", 0, p.pos});
        emitSound("bomb");
        // Clear enemy bullets on screen, converting them to score.
        for (std::size_t i = 0; i < pool_.size(); ++i) {
            Entity& e = pool_[i];
            if (!e.alive || e.kind != EKind::Shot || e.team != Team::Enemy) continue;
            if (e.pos.x < -8 || e.pos.x > kPlayW + 8 || e.pos.y < -8 ||
                e.pos.y > kPlayH + 8)
                continue;
            addScore(5);
            for (int k = 0; k < 3; ++k) {
                particles_.push_back({e.pos,
                                      {rng_.range(-40, 40), rng_.range(-40, 40)},
                                      0.25f, 0.25f, 2.0f,
                                      rgba(255, 220, 120, 255), 3.0f});
            }
            kill(static_cast<int>(i));
        }
        // Sweep the field: every on-screen enemy (air, sea and ground) dies
        // for its full score. Collect indices first — killEnemy can spawn
        // drops, and a growth of pool_ would invalidate held references.
        std::vector<int> blast;
        for (std::size_t i = 0; i < pool_.size(); ++i) {
            const Entity& e = pool_[i];
            if (!e.alive || e.kind != EKind::Enemy) continue;
            if (e.pos.x < -24 || e.pos.x > kPlayW + 24 || e.pos.y < -24 ||
                e.pos.y > kPlayH + 24)
                continue;  // only what the blast can actually reach
            blast.push_back(static_cast<int>(i));
        }
        for (int i : blast) killEnemy(i, true);
        // Bosses: 20% of max hp off every living component, and off the
        // hull only once its armor is stripped (same gate as bullets).
        for (auto& b : bosses_) {
            if (b.state >= 3) continue;
            const BossDef& bdef = data_.bosses[static_cast<std::size_t>(b.defRef)];
            for (std::size_t c = 0; c < b.components.size(); ++c) {
                if (!bdef.components[c].destructibleTarget) continue;
                const int ci = static_cast<int>(b.components[c]);
                Entity& ce = pool_[static_cast<std::size_t>(ci)];
                if (!ce.alive) continue;
                ce.hp -= (ce.maxHp + 4) / 5;
                ce.flashTimer = 0.12f;
                if (ce.hp <= 0) {
                    addScore(bdef.components[c].score);
                    explosions_.push_back({ce.pos, 0.0f, 1, false});
                    events_.push_back({SimEvent::Type::BossComponentDestroyed,
                                       bdef.components[c].name,
                                       bdef.components[c].score, ce.pos});
                    emitSoundAt("explosion_medium", ce.pos);
                    kill(ci);
                }
            }
            if (b.hull >= 0 && b.state == 1) {
                Entity& he = pool_[static_cast<std::size_t>(b.hull)];
                bool compsLeft = false;
                for (std::size_t c = 0; c < b.components.size(); ++c)
                    if (bdef.components[c].destructibleTarget &&
                        pool_[static_cast<std::size_t>(b.components[c])].alive) {
                        compsLeft = true;
                        break;
                    }
                if (he.alive && !compsLeft) {
                    he.hp -= (he.maxHp + 4) / 5;
                    he.flashTimer = 0.12f;
                    if (he.hp <= 0) {
                        b.state = 2;
                        b.stateTimer = 0.0f;
                        b.deathChain = 0.0f;
                        addScore(bdef.hullScore);
                        emitSoundAt("explosion_large", he.pos);
                        emitSoundAt("boss_breakup", b.pos);
                    }
                }
            }
            explosions_.push_back({b.pos, 0.0f, 2, false});
        }
    }

    // Primary fire.
    const int weaponRef = playerWeaponRef(data_, p.weapon, p.weaponLevel);
    if (weaponRef >= 0 && fireHeld_ && p.fireCooldown <= 0.0f) {
        const WeaponDef& w = data_.weapons[static_cast<std::size_t>(weaponRef)];
        p.fireCooldown = w.interval;
        if (w.burstCount > 1) {
            spawnShot(weaponRef, p.pos + w.muzzle,
                      fromAngle(degToRad(w.baseAngleDeg)), Team::Player);
            p.burstLeft = w.burstCount - 1;
            p.burstTimer = w.burstDelay;
        } else {
            spawnVolley(weaponRef, p.pos, Team::Player, false);
        }
        emitSound(w.sound.c_str());
    }
    if (p.burstLeft > 0) {
        p.burstTimer -= dt;
        if (p.burstTimer <= 0.0f && fireHeld_) {
            const WeaponDef& w = data_.weapons[static_cast<std::size_t>(weaponRef)];
            spawnShot(weaponRef, p.pos + w.muzzle,
                      fromAngle(degToRad(w.baseAngleDeg)), Team::Player);
            --p.burstLeft;
            p.burstTimer = w.burstDelay;
        } else if (!fireHeld_) {
            p.burstLeft = 0;
        }
    }
}

// ---------------------------------------------------------------------------
// Spawning
// ---------------------------------------------------------------------------
// defRef: enemy definition; hpMul/rateMul/evSpeedMul: EVENT-level factors
// from the stage script; the difficulty modifiers (mods_) are applied
// exactly once here (hp, fire interval, movement speed) — call sites must
// pass plain event multipliers, never pre-scaled difficulty values.
int Simulation::spawnEnemy(int defRef, Vec2 pos, float hpMul, float rateMul,
                           float evSpeedMul, int forceDrop, int formationId,
                           int pathRef) {
    if (defRef < 0 || defRef >= static_cast<int>(data_.enemies.size())) return -1;
    const EnemyDef& def = data_.enemies[static_cast<std::size_t>(defRef)];
    const int i = alloc();
    Entity& e = pool_[static_cast<std::size_t>(i)];
    e.kind = EKind::Enemy;
    e.team = Team::Enemy;
    e.enemyDef = defRef;
    e.weaponDef = def.weaponRef;
    e.pos = pos;
    e.maxHp = e.hp = std::max(1, static_cast<int>(std::lroundf(
                                    static_cast<float>(def.hp) * hpMul * mods_.hpMul)));
    e.aimAtPlayer = def.aimAtPlayer;
    e.groundUnit = def.ground;
    e.shipUnit = def.ship;
    e.rateMul = rateMul * mods_.rateMul;
    e.forceDrop = forceDrop;
    e.enteredView = false;
    // Movement: event speed x difficulty, applied ONCE (v1.0.x silently
    // ignored the event multiplier here while the formation-leader path
    // used it; no shipped stage event sets speedMul, so honoring it changes
    // nothing but the trap). The sortie launch site passes 1 for the event
    // factor and lets difficulty scale here — never at both places.
    e.move = makeMoveState(def, evSpeedMul * mods_.speedMul, def.pathRef);
    if (pathRef >= 0 && pathRef < static_cast<int>(data_.paths.size())) {
        e.move.pathRef = pathRef;
        e.move.pattern = data_.paths[static_cast<std::size_t>(pathRef)].points.size() == 4
            ? MovePattern::Bezier
            : MovePattern::Waypoints;
    }
    e.move.origin = pos;
    e.move.lastPos = pos;
    e.move.phase = rng_.nextFloat() * (2.0f * kPi);
    e.fireTimer = def.firstFireDelay + rng_.range(0.0f, 0.3f);

    if (formationId >= 0) {
        for (auto& f : formations_) {
            if (f.id == formationId) {
                e.formation = formationId;
                e.formationSlot = static_cast<int>(f.members.size());
                f.members.push_back(i);
                ++f.aliveCount;
                e.move.pattern = MovePattern::Formation;
                break;
            }
        }
    }
    return i;
}

void Simulation::spawnShot(int weaponRef, Vec2 pos, Vec2 dir, Team team) {
    const WeaponDef& w = data_.weapons[static_cast<std::size_t>(weaponRef)];
    const int i = alloc();
    Entity& e = pool_[static_cast<std::size_t>(i)];
    e.kind = EKind::Shot;
    e.team = team;
    e.weaponDef = weaponRef;
    e.pos = pos;
    // Difficulty projectile pressure (v1.1.0): the ONE place enemy shell
    // speed is scaled (Hard 1.10 / Ace 1.20; Easy/Normal stay 1.0). Even
    // at Ace, enemy bullets remain slower than the 230 px/s player so
    // dodging stays intentional, and player shots are untouched.
    const float speed =
        w.speed * (team == Team::Enemy ? mods_.shotSpeedMul : 1.0f);
    e.vel = dir * speed;
    e.angle = angleOf(e.vel);
    e.rotates = w.rotates;
    e.lifeLeft = w.lifetime;
    e.penetration = w.penetration;
    e.hp = 1;
    ++shotCount_;
    if (w.kind == ShotKind::PlayerRocket) {
        particles_.push_back({pos, {0, 30}, 0.3f, 0.3f, 3.0f,
                               rgba(160, 160, 160, 140), 2.0f});
    }
}

void Simulation::spawnVolley(int weaponRef, Vec2 pos, Team team,
                             bool /*aimAtPlayerPos*/) {
    const WeaponDef& w = data_.weapons[static_cast<std::size_t>(weaponRef)];
    auto aimToward = [&](Vec2 from) {
        return team == Team::Player ? Vec2{0.0f, -1.0f}
                                    : playerAimDir(from, player_.pos);
    };

    switch (w.pattern) {
    case ShotPattern::Forward: {
        for (int s = 0; s < w.count; ++s) {
            const float off = (static_cast<float>(s) - static_cast<float>(w.count - 1) * 0.5f) * 12.0f;
            spawnShot(weaponRef, pos + w.muzzle + Vec2{off, 0.0f},
                      fromAngle(degToRad(w.baseAngleDeg)), team);
        }
        break;
    }
    case ShotPattern::Aimed: {
        Vec2 d = aimToward(pos);
        if (w.aimJitterDeg > 0.0f)
            d = fromAngle(angleOf(d) + degToRad(rng_.range(-w.aimJitterDeg,
                                                           w.aimJitterDeg)));
        spawnShot(weaponRef, pos + w.muzzle, d, team);
        break;
    }
    case ShotPattern::AimSpread: {
        const float base = angleOf(aimToward(pos));
        for (int s = 0; s < w.count; ++s) {
            const float t = w.count > 1
                ? (static_cast<float>(s) / static_cast<float>(w.count - 1)) - 0.5f
                : 0.0f;
            spawnShot(weaponRef, pos + w.muzzle,
                      fromAngle(base + t * degToRad(w.spreadDeg)), team);
        }
        break;
    }
    case ShotPattern::Spread: {
        const float base = degToRad(w.baseAngleDeg);
        for (int s = 0; s < w.count; ++s) {
            const float t = w.count > 1
                ? (static_cast<float>(s) / static_cast<float>(w.count - 1)) - 0.5f
                : 0.0f;
            spawnShot(weaponRef, pos + w.muzzle,
                      fromAngle(base + t * degToRad(w.spreadDeg)), team);
        }
        break;
    }
    case ShotPattern::Radial: {
        const float step = 2.0f * kPi / static_cast<float>(w.count);
        const float rot = rng_.nextFloat() * step;
        for (int s = 0; s < w.count; ++s)
            spawnShot(weaponRef, pos + w.muzzle,
                      fromAngle(rot + step * static_cast<float>(s)), team);
        break;
    }
    case ShotPattern::Burst: {
        // Single shot now; remaining shots handled by the shooter's burst
        // counters (set by callers that own an entity).
        Vec2 d = w.aimJitterDeg > 0.0f || w.pattern == ShotPattern::Burst
            ? aimToward(pos)
            : fromAngle(degToRad(w.baseAngleDeg));
        spawnShot(weaponRef, pos + w.muzzle, d, team);
        break;
    }
    }
}

void Simulation::spawnPowerup(int defRef, Vec2 pos) {
    if (defRef < 0 || defRef >= static_cast<int>(data_.powerups.size())) return;
    const int i = alloc();
    Entity& e = pool_[static_cast<std::size_t>(i)];
    e.kind = EKind::Powerup;
    e.team = Team::Player;
    e.powerupDef = defRef;
    e.pos = pos;
    e.vel = {0.0f, data_.powerups[static_cast<std::size_t>(defRef)].fallSpeed};
    e.lifeLeft = 12.0f;
}

// ---------------------------------------------------------------------------
// Power-up eligibility (v1.1.0)
//
// One central gate decides whether a power-up is worth offering to the
// CURRENT player state; every drop path (random, forced, weapon-specific,
// formation, boss defeat) goes through it. Ineligible items are removed
// from the weighted table and the weights are re-normalised over what
// remains — the overall drop TRIGGER probability is unchanged, and no item
// is ever offered purely for its pickup score.
// ---------------------------------------------------------------------------
namespace {
struct DropEntry {
    PowerupKind kind;
    const char* name;
    int weight;  // shipped relative weights
};
// Same relative weights (and order) as the v1.0.x random drop table.
const DropEntry kDropTable[] = {
    {PowerupKind::WeaponUp, "powerup_p", 30},
    {PowerupKind::Spread, "powerup_spread", 12},
    {PowerupKind::Cannon, "powerup_cannon", 10},
    {PowerupKind::Rocket, "powerup_rocket", 12},
    {PowerupKind::Bomb, "powerup_bomb", 16},
    {PowerupKind::Repair, "powerup_repair", 10},
    {PowerupKind::Life, "powerup_life", 5},
};

const char* dropNameForKind(PowerupKind k) {
    for (const auto& d : kDropTable)
        if (d.kind == k) return d.name;
    return "";
}

// Reward-category test: "would a substitute inside the weapon family keep
// this reward's intent?" (weapon upgrade / class switch = yes).
bool isWeaponRewardKind(PowerupKind k) {
    return k == PowerupKind::WeaponUp || k == PowerupKind::Spread ||
           k == PowerupKind::Cannon || k == PowerupKind::Rocket;
}
}  // namespace

bool Simulation::powerupUsefulNow(PowerupKind kind) const {
    const PlayerInternal& p = player_;
    switch (kind) {
    case PowerupKind::WeaponUp:
        return p.weaponLevel < weaponClassMaxLevel(p.weapon);
    case PowerupKind::Spread:
    case PowerupKind::Cannon:
    case PowerupKind::Rocket: {
        const WeaponClass cls = kind == PowerupKind::Spread
                                    ? WeaponClass::Spread
                                : kind == PowerupKind::Cannon
                                    ? WeaponClass::Cannon
                                    : WeaponClass::Rocket;
        // A different weapon is always useful (a switch); the equipped one
        // is useful while it can still level up.
        return p.weapon != cls || p.weaponLevel < weaponClassMaxLevel(cls);
    }
    case PowerupKind::Bomb:
        return p.bombs < tuning::kBombCap;
    case PowerupKind::Life:
        // Lives are uncapped (preserved v1.0.x behaviour), so a 1UP always
        // increases the count -- except on Hard/Ace, where 1UPs are gated
        // out until level 4 and a cumulative 100,000 points. score_ is the
        // run total here: Game carries it across stages via setScore().
        // Gating here (not only in canBenefitFromPowerup) also blocks
        // collection of any 1UP that somehow spawned while gated.
        return stageIndex_ >= mods_.lifeMinStageIndex &&
               score_ >= mods_.lifeMinScore;
    case PowerupKind::Repair:
        return p.hp < p.maxHp;
    }
    return true;
}

int Simulation::countActivePowerups(PowerupKind kind) const {
    int n = 0;
    for (const auto& e : pool_) {
        if (!e.alive || e.kind != EKind::Powerup) continue;
        if (e.powerupDef < 0 ||
            e.powerupDef >= static_cast<int>(data_.powerups.size()))
            continue;
        if (data_.powerups[static_cast<std::size_t>(e.powerupDef)].kind == kind)
            ++n;
    }
    return n;
}

bool Simulation::canBenefitFromPowerup(PowerupKind kind) const {
    // Current-state benefit first (no pending copies counted).
    if (!powerupUsefulNow(kind)) return false;
    // A limited-capacity slot already claimed by an uncollected pickup on
    // screen is not "free" either: two bombs must not overshoot the bomb
    // inventory, two repairs the hull, and stacked upgrades the weapon's
    // max level. Simple deliberate rule, not a reservation system: the
    // pending copies of the SAME (and, for weapon levels, of the generic
    // upgrade that would hit the same weapon) are counted against the cap.
    const PlayerInternal& p = player_;
    switch (kind) {
    case PowerupKind::Bomb:
        return p.bombs + countActivePowerups(PowerupKind::Bomb) <
               tuning::kBombCap;
    case PowerupKind::Repair:
        return p.hp + countActivePowerups(PowerupKind::Repair) < p.maxHp;
    case PowerupKind::WeaponUp:
        return p.weaponLevel + countActivePowerups(PowerupKind::WeaponUp) <
               weaponClassMaxLevel(p.weapon);
    case PowerupKind::Spread:
    case PowerupKind::Cannon:
    case PowerupKind::Rocket: {
        const WeaponClass cls = kind == PowerupKind::Spread
                                    ? WeaponClass::Spread
                                : kind == PowerupKind::Cannon
                                    ? WeaponClass::Cannon
                                    : WeaponClass::Rocket;
        if (p.weapon != cls) return true;  // a switch: pending copies of it
                                           // would only land as upgrades and
                                           // the first one still switches.
        // Equipped: pending same-class pickups AND generic upgrades all
        // feed this weapon's level; require visible headroom above them.
        const int pending = countActivePowerups(kind) +
                            countActivePowerups(PowerupKind::WeaponUp);
        return p.weaponLevel + pending < weaponClassMaxLevel(cls);
    }
    case PowerupKind::Life:
        // No pending-copy capacity for lives; the stage/score gate is
        // already applied via powerupUsefulNow above.
        return true;
    }
    return true;
}

PowerupKind Simulation::powerupKindOf(int defRef) const {
    if (defRef < 0 || defRef >= static_cast<int>(data_.powerups.size()))
        return PowerupKind::WeaponUp;
    return data_.powerups[static_cast<std::size_t>(defRef)].kind;
}

int Simulation::pickEligiblePowerup(std::uint32_t mask) {
    // Extra lives are the only kind whose weight is difficulty-scaled
    // (lifeDropMul: 0.5 on Hard/Ace, 1.0 elsewhere), so the effective
    // weights are fractional -- roll on a float total instead of integers.
    const auto effectiveWeight = [this](PowerupKind kind, int weight) {
        return kind == PowerupKind::Life
                   ? static_cast<float>(weight) *
                         std::max(0.0f, mods_.lifeDropMul)
                   : static_cast<float>(weight);
    };
    float total = 0.0f;
    for (const auto& d : kDropTable)
        if ((mask & kindBit(d.kind)) != 0 && canBenefitFromPowerup(d.kind))
            total += effectiveWeight(d.kind, d.weight);
    if (total <= 0.0f) return -1;  // nothing useful: skip without rolling
    float roll = rng_.range(0.0f, total);
    for (const auto& d : kDropTable) {
        if ((mask & kindBit(d.kind)) == 0) continue;
        if (!canBenefitFromPowerup(d.kind)) continue;
        roll -= effectiveWeight(d.kind, d.weight);
        if (roll < 0.0f) {
            const int ref = data_.findPowerup(d.name);
            if (ref >= 0) return ref;  // data always ships all seven
        }
    }
    return -1;
}

int Simulation::selectRewardPowerup(PowerupKind intended,
                                    bool intendedIsWeapon) {
    // Preserve the intended item when it is still useful...
    if (canBenefitFromPowerup(intended)) {
        const int ref = data_.findPowerup(dropNameForKind(intended));
        if (ref >= 0) return ref;
    }
    // ...else substitute inside the reward category (weapon drops stay
    // weapon drops), then fall back to any eligible reward. Never a
    // blanket extra-life substitution: Life keeps its table rarity.
    if (intendedIsWeapon) {
        const int w = pickEligiblePowerup(kWeaponFamilyMask);
        if (w >= 0) return w;
    }
    return pickEligiblePowerup(kAllPowerupsMask);
}

void Simulation::debugSetPlayerState(int hp, int bombs, WeaponClass weapon,
                                     int weaponLevel) {
    player_.hp = clamp(hp, 0, player_.maxHp);
    player_.bombs = clamp(bombs, 0, tuning::kBombCap);
    player_.weapon = weapon;
    player_.weaponLevel = clamp(weaponLevel, 1,
                                weaponClassMaxLevel(weapon));
}

// ---------------------------------------------------------------------------
// Formations
// ---------------------------------------------------------------------------
void Simulation::updateFormations(float dt) {
    const float scroll = director_.scrollRate();
    for (auto& f : formations_) {
        if (f.done) continue;
        // Remove dead members.
        f.members.erase(std::remove_if(f.members.begin(), f.members.end(),
                                       [&](int idx) {
                                           return !pool_[static_cast<std::size_t>(idx)].alive;
                                       }),
                        f.members.end());
        f.aliveCount = static_cast<int>(f.members.size());

        if (f.members.empty()) {
            if (f.totalCount > 1 && !f.escaped) {
                addScore(300);
                events_.push_back({SimEvent::Type::FormationCleared,
                                   "formation_bonus", 300, f.anchor});
                // Per-type wipe bonus (fighter_light / interceptor /
                // fighter_carrier carry formationBonus > 0 in the data):
                // awarded only when the player destroyed every member, and
                // anchored at the last kill so the award pops up right where
                // the formation went down.
                if (f.lastDeathValid && f.enemyDefRef >= 0 &&
                    f.enemyDefRef < static_cast<int>(data_.enemies.size())) {
                    const EnemyDef& bdef =
                        data_.enemies[static_cast<std::size_t>(f.enemyDefRef)];
                    if (bdef.formationBonus > 0) {
                        addScore(bdef.formationBonus);
                        events_.push_back({SimEvent::Type::FormationBonus,
                                           bdef.name, bdef.formationBonus,
                                           f.lastDeathPos});
                    }
                }
                if (f.anchor.y > 40.0f && f.anchor.y < kPlayH - 80.0f) {
                    // Wipe reward = weapon upgrade OR bomb (v1.1.0:
                    // eligibility-filtered weighted pick over exactly those
                    // two; if both are spent for this player, fall back to
                    // any still-useful reward instead of a dead drop).
                    int drop = pickEligiblePowerup(
                        kindBit(PowerupKind::WeaponUp) |
                        kindBit(PowerupKind::Bomb));
                    if (drop < 0) drop = pickEligiblePowerup(kAllPowerupsMask);
                    if (drop >= 0) spawnPowerup(drop, f.anchor);
                }
            }
            f.done = true;
            continue;
        }

        const PathDef* leadPath = f.lead.pathRef >= 0 &&
                f.lead.pathRef < static_cast<int>(data_.paths.size())
            ? &data_.paths[static_cast<std::size_t>(f.lead.pathRef)]
            : nullptr;
        // Ground/sea anchors are carried by the world scroll (Static =
        // terrain-fixed installations, DriftDown = carried + own way);
        // air groups fly their screen-space paths unscaled.
        const Vec2 prevAnchor = f.anchor;
        f.anchor = advanceMovement(f.lead, f.anchor, player_.pos, leadPath,
                                   f.scrollsWithTerrain ? scroll : 0.0f, dt);
        // Ground groups never wade and ship groups never beach. The check
        // covers the LOWEST formation member (offsets hang below the anchor;
        // for ships the bow hangs below that again); if its world row is not
        // a valid surface, the group is projected back to the nearest valid
        // row. This both refuses drift across the coast (the projection
        // lands on the row it came from, welded to the terrain) and corrects
        // spawn overshoot, where the anchor passed the gate but member
        // offsets hung into the waterline margin.
        if (f.holdsAtShore || f.holdsAtSea) {
            float maxOffY = 0.0f;
            for (const Vec2& o : f.offsets) maxOffY = std::max(maxOffY, o.y);
            const StageDef* sd = director_.stageDef();
            if (sd && !sd->terrain.empty() &&
                !(f.holdsAtSea && seaArenaActive())) {
                const float drop = maxOffY + f.seaBowDrop;
                const float base = director_.scrollY() + kPlayH;
                const float wy = base - (f.anchor.y + drop);
                const auto holds = [sd, &f](float row) {
                    return f.holdsAtShore ? groundSurfaceAt(*sd, row)
                                          : seaSurfaceAt(*sd, row);
                };
                if (!holds(wy)) {
                    const float prevWy = base - (prevAnchor.y + drop);
                    if (holds(prevWy)) {
                        // Refuse the drift: welded to the terrain at the
                        // last valid row.
                        f.anchor = {prevAnchor.x, prevAnchor.y +
                                                      (f.scrollsWithTerrain ? scroll : 0.0f) * dt};
                    } else {
                        // Spawned into the coast margin (anchor passed the
                        // gate, member offsets hung into the water/sand):
                        // walk to the nearest valid row.
                        float best = wy;
                        bool ok = false;
                        for (int i = 1; i <= 40 && !ok; ++i) {
                            const float up = wy + 8.0f * static_cast<float>(i);
                            if (holds(up)) { best = up; ok = true; break; }
                            const float dn = wy - 8.0f * static_cast<float>(i);
                            if (holds(dn)) { best = dn; ok = true; break; }
                        }
                        if (ok)
                            f.anchor = {prevAnchor.x, base - best - drop};
                        else
                            // No valid row within reach: weld to the terrain
                            // at the carried position rather than accepting
                            // landward self-motion (a ship must never sail
                            // onto land, whatever the terrain data says).
                            f.anchor = {prevAnchor.x, prevAnchor.y +
                                                          (f.scrollsWithTerrain ? scroll : 0.0f) * dt};
                    }
                    f.lead.lastPos = f.anchor;  // keep the movement accumulator in sync
                }
            }
        }
        // A formation that leaves the playfield escapes without bonus.
        if (f.anchor.y > kPlayH + 80.0f || f.anchor.y < -220.0f ||
            f.anchor.x < -120.0f || f.anchor.x > kPlayW + 120.0f) {
            if (f.lead.t > 1.0f) f.escaped = true;
        }
        // Keep members on the playfield: wide formations (V, staggered, arc)
        // anchored near a screen edge otherwise drift half off-screen. The
        // placement anchor slides along the edge so the formation shape
        // stays intact. Side-entry waves (SineSide) are exempt: they are
        // designed to come and go beyond the edges.
        Vec2 place = f.anchor;
        if (f.lead.pattern != MovePattern::SineSide && !f.offsets.empty() &&
            f.anchor.x > -60.0f && f.anchor.x < kPlayW + 60.0f) {
            float minOff = f.offsets[0].x, maxOff = f.offsets[0].x;
            for (const Vec2& o : f.offsets) {
                minOff = std::min(minOff, o.x);
                maxOff = std::max(maxOff, o.x);
            }
            const float margin = 18.0f;  // keep sprites fully visible
            const float lo = margin - minOff, hi = kPlayW - margin - maxOff;
            if (lo <= hi)  // formation narrower than the playfield
                place.x = clamp(place.x, lo, hi);
        }
        for (int idx : f.members) {
            Entity& e = pool_[static_cast<std::size_t>(idx)];
            const Vec2& off = f.offsets.empty()
                ? Vec2{0.0f, 0.0f}
                : f.offsets[static_cast<std::size_t>(
                      std::min(e.formationSlot, static_cast<int>(f.offsets.size()) - 1))];
            e.pos = place + off;
        }
    }
}

// ---------------------------------------------------------------------------
// Enemies
// ---------------------------------------------------------------------------
void Simulation::updateEnemies(float dt) {
    // Same clock the terrain is rendered from: guarantees solo ground
    // units stay welded to the terrain at any difficulty.
    const float scroll = director_.scrollRate();
    std::vector<int> rammed;  // ships that sail into an engaged capital ship
    for (std::size_t i = 0; i < pool_.size(); ++i) {
        Entity& e = pool_[i];
        if (!e.alive || e.kind != EKind::Enemy) continue;
        e.age += dt;

        // Ships that run into an engaged capital ship are rammed under and
        // explode: a destroyer sliding beneath the boss hull reads as a
        // rendering bug. The test is "overlaps the hull box but did not
        // start life inside it", which catches escorts sinking in from
        // above and the hull descending onto ships during entry, while
        // boats launched from a boss's own well pass through freely.
        if (data_.enemies[static_cast<std::size_t>(e.enemyDef)].ship) {
            for (const auto& b : bosses_) {
                if (b.state != 1) continue;
                const BossDef& bd =
                    data_.bosses[static_cast<std::size_t>(b.defRef)];
                const float hw2 = static_cast<float>(bd.hullWidth) * 0.5f;
                const float hh2 = static_cast<float>(bd.hullHeight) * 0.5f;
                const bool inNow = std::fabs(e.pos.x - b.pos.x) < hw2 &&
                                   std::fabs(e.pos.y - b.pos.y) < hh2;
                const bool bornInside =
                    std::fabs(e.move.origin.x - b.pos.x) < hw2 &&
                    std::fabs(e.move.origin.y - b.pos.y) < hh2;
                if (inNow && !bornInside) {
                    rammed.push_back(static_cast<int>(i));
                    break;
                }
            }
        }

        const PathDef* path = e.move.pathRef >= 0
            ? &data_.paths[static_cast<std::size_t>(e.move.pathRef)]
            : nullptr;
        if (e.formation < 0) {
            const Vec2 prevPos = e.pos;
            e.pos = advanceMovement(e.move, e.pos, player_.pos, path, scroll, dt);
            // Ground units never wade (see the formation controller): hold
            // the last grounded row instead of drifting into the sea.
            if (e.groundUnit && !e.shipUnit && e.pos.y != prevPos.y &&
                !groundHoldsAtScreenY(director_, e.pos.y)) {
                e.pos.y = prevPos.y + scroll * dt;  // carried, not wading
                e.move.lastPos = e.pos;             // keep the accumulator in sync
            } else if (e.shipUnit && !seaArenaActive() &&
                       e.pos.y != prevPos.y) {
                // Surface vessels never beach: DriftDown carries a ship
                // landward relative to the terrain at its own speed, so
                // refuse self-motion that would drag the bow onto the
                // rendered shore (see Coastline.h). The world scroll carry
                // keeps the hull welded to its open-water row. Skipped
                // while an arenaOcean boss is alive: that arena renders
                // open sea regardless of the stage terrain underneath.
                const float bowDrop = static_cast<float>(
                    data_.enemies[static_cast<std::size_t>(e.enemyDef)].height) * 0.5f;
                const StageDef* sd = director_.stageDef();
                if (sd && !sd->terrain.empty() &&
                    !seaHoldsAtScreenY(director_, e.pos.y, bowDrop)) {
                    if (seaHoldsAtScreenY(director_, prevPos.y, bowDrop)) {
                        e.pos.y = prevPos.y + scroll * dt;  // refuse the drift
                    } else {
                        // Spawned inside the waterline fringe: walk the
                        // whole ship seaward to the nearest open-water row.
                        const float base = director_.scrollY() + kPlayH;
                        const float wy = base - (e.pos.y + bowDrop);
                        float best = wy;
                        bool ok = false;
                        for (int step = 1; step <= 40 && !ok; ++step) {
                            const float up = wy + 8.0f * static_cast<float>(step);
                            if (seaSurfaceAt(*sd, up)) { best = up; ok = true; break; }
                            const float dn = wy - 8.0f * static_cast<float>(step);
                            if (seaSurfaceAt(*sd, dn)) { best = dn; ok = true; break; }
                        }
                        if (ok)
                            e.pos.y = base - best - bowDrop;
                        else
                            // No valid row within reach: weld to the terrain
                            // at the carried position rather than accepting
                            // landward self-motion (a ship must never sail
                            // onto land, whatever the terrain data says).
                            e.pos.y = prevPos.y + scroll * dt;
                    }
                    e.move.lastPos = e.pos;  // keep the accumulator in sync
                }
            }
        } else {
            e.move.lastPos = e.pos;  // position owned by the formation controller
        }

        // Visibility guard: once an enemy has entered the playfield it must
        // never drift fully out of view while alive (data paths could push
        // single enemies past the edge, leaving invisible shooters).
        // Formation members are exempt: the formation controller owns their
        // position, its placement clamp keeps on-screen anchored groups
        // inside the playfield, and side-entry waves must be free to leave.
        if (e.formation < 0) {
            if (!e.enteredView && e.pos.x > 0.0f && e.pos.x < kPlayW &&
                e.pos.y > 0.0f && e.pos.y < kPlayH)
                e.enteredView = true;
            if (e.enteredView)
                e.pos.x = clamp(e.pos.x, -24.0f, kPlayW + 24.0f);
        }

        // Flash & smoke.
        e.flashTimer = std::max(0.0f, e.flashTimer - dt);
        const EnemyDef& def = data_.enemies[static_cast<std::size_t>(e.enemyDef)];
        if (def.smokeWhileDamaged > 0.0f &&
            static_cast<float>(e.hp) < static_cast<float>(def.hp) * def.smokeWhileDamaged &&
            rng_.chance(6.0f * dt)) {
            particles_.push_back({e.pos, {rng_.range(-8, 8), rng_.range(4, 20)},
                                  0.7f, 0.7f, rng_.range(2.0f, 4.0f),
                                  rgba(40, 40, 40, 160), 1.5f});
        }

        // Firing. NOTE: spawnShot/spawnVolley call alloc(), which can grow
        // pool_ and REALLOCATE it — the `e` reference dangles the moment one
        // returns (ASan caught writes to freed memory here). Capture what the
        // spawn needs first, then re-acquire pool_[i] for every write after.
        if (e.weaponDef >= 0 && e.age > def.firstFireDelay &&
            e.pos.y > 4.0f && e.pos.y < kPlayH + 10.0f) {
            e.fireTimer -= dt;
            if (e.fireTimer <= 0.0f) {
                const WeaponDef& w = data_.weapons[static_cast<std::size_t>(e.weaponDef)];
                const bool burstAimed = w.burstCount > 1 && e.aimAtPlayer;
                const int weaponDef = e.weaponDef;
                const Vec2 pos = e.pos;
                if (burstAimed)
                    spawnShot(weaponDef, pos + w.muzzle,
                              playerAimDir(pos, player_.pos), Team::Enemy);
                else
                    spawnVolley(weaponDef, pos, Team::Enemy, e.aimAtPlayer);
                Entity& f = pool_[i];  // fresh reference post-spawn
                if (burstAimed) {
                    f.burstLeft = w.burstCount - 1;
                    f.burstTimer = w.burstDelay;
                }
                f.fireTimer = def.fireInterval * f.rateMul;
                emitSound(w.sound.c_str());
            }
        }
        {
            Entity& f = pool_[i];  // fresh: the fire block above may have grown the pool
            if (f.burstLeft > 0) {
                f.burstTimer -= dt;
                if (f.burstTimer <= 0.0f) {
                    const WeaponDef& w = data_.weapons[static_cast<std::size_t>(f.weaponDef)];
                    const int weaponDef = f.weaponDef;
                    const Vec2 pos = f.pos;
                    spawnShot(weaponDef, pos + w.muzzle,
                              playerAimDir(pos, player_.pos), Team::Enemy);
                    Entity& g = pool_[i];  // fresh reference post-spawn
                    --g.burstLeft;
                    g.burstTimer = w.burstDelay;
                }
            }
        }

        // Despawn when far off-screen. Formation members never advance
        // their own move.t (the controller owns their motion), so gate on
        // age for them; otherwise an escaped member is immortal.
        Entity& f = pool_[i];  // fresh: spawns above may have grown the pool
        const bool spawnedLongAgo =
            f.formation >= 0 ? f.age > 0.5f : f.move.t > 0.5f;
        if (f.pos.y > kPlayH + kMargin * 2 || f.pos.y < -kMargin * 6 ||
            f.pos.x < -kMargin * 3 || f.pos.x > kPlayW + kMargin * 3) {
            if (spawnedLongAgo) {
                // Leaving un-killen voids the whole-formation wipe bonus:
                // the player did not destroy every hull.
                if (f.formation >= 0)
                    for (auto& grp : formations_)
                        if (grp.id == f.formation) { grp.lastDeathValid = false; break; }
                kill(static_cast<int>(i));  // don't kill at spawn
            }
        }
    }

    // Ram kills happen after the pool loop (killEnemy can grow the pool).
    for (int idx : rammed) killEnemy(idx, false);

    // Formation anchor cleanup.
    formations_.erase(std::remove_if(formations_.begin(), formations_.end(),
                                     [](const FormationInstance& f) {
                                         return f.done && f.members.empty();
                                     }),
                     formations_.end());
}

// ---------------------------------------------------------------------------
// Shots & power-ups
// ---------------------------------------------------------------------------
void Simulation::updateShots(float dt) {
    for (std::size_t i = 0; i < pool_.size(); ++i) {
        Entity& e = pool_[i];
        if (!e.alive || e.kind != EKind::Shot) continue;
        const WeaponDef& w = data_.weapons[static_cast<std::size_t>(e.weaponDef)];
        e.vel.y += w.gravity * dt;
        e.pos = e.pos + e.vel * dt;
        e.age += dt;
        e.lifeLeft -= dt;
        if (e.rotates) e.angle = angleOf(e.vel);
        if (e.lifeLeft <= 0.0f || e.pos.x < -16.0f || e.pos.x > kPlayW + 16.0f ||
            e.pos.y < -24.0f || e.pos.y > kPlayH + 24.0f) {
            kill(static_cast<int>(i));
        }
    }
}

void Simulation::updatePowerups(float dt) {
    for (std::size_t i = 0; i < pool_.size(); ++i) {
        Entity& e = pool_[i];
        if (!e.alive || e.kind != EKind::Powerup) continue;
        e.age += dt;
        e.lifeLeft -= dt;
        // Magnet toward the player when close.
        if (player_.alive) {
            const float d2 = distanceSq(e.pos, player_.pos);
            if (d2 < 90.0f * 90.0f) {
                e.vel = e.vel + normalize(player_.pos - e.pos) * (260.0f * dt);
                const float sp = length(e.vel);
                if (sp > 170.0f) e.vel = e.vel * (170.0f / sp);
            }
        }
        e.pos = e.pos + e.vel * dt;
        if (e.lifeLeft <= 0.0f || e.pos.y > kPlayH + 24.0f)
            kill(static_cast<int>(i));
    }
}

// ---------------------------------------------------------------------------
// Bosses
// ---------------------------------------------------------------------------
bool Simulation::seaArenaActive() const {
    for (const auto& b : bosses_) {
        if (b.state >= 3) continue;
        if (data_.bosses[static_cast<std::size_t>(b.defRef)].arenaOcean) return true;
    }
    return false;
}

bool Simulation::groundSpawnMismatch(const SpawnRequest& r) const {
    if (r.enemyRef < 0 || r.enemyRef >= static_cast<int>(data_.enemies.size()))
        return false;
    const EnemyDef& def = data_.enemies[static_cast<std::size_t>(r.enemyRef)];
    if (!def.ground) return false;
    const StageDef* sd = director_.stageDef();
    if (!sd || sd->terrain.empty()) return false;
    // Ground units weld to the terrain the moment they appear; the spawn
    // line maps screen y -> worldY exactly like the renderer does. Land
    // units additionally clear the rendered coastline margin (Coastline.h):
    // the baker draws a curved waterline past the shore band's edge, and
    // spawning inside that fringe would leave tanks standing in the sea.
    const float worldY = director_.scrollY() + kPlayH - r.pos.y;
    // Ships only need their centre on Ocean at the spawn line: hulls whose
    // bow hangs into the waterline fringe are nudged seaward by the
    // containment in updateEnemies/updateFormations (dropping the whole
    // event here would silently delete escort waves that time near a
    // coastline).
    if (def.ship) return terrainAt(*sd, worldY) != TerrainKind::Ocean;
    return !groundSurfaceAt(*sd, worldY);
}
void Simulation::spawnBoss(int defRef) {
    if (defRef < 0 || defRef >= static_cast<int>(data_.bosses.size())) return;
    const BossDef& def = data_.bosses[static_cast<std::size_t>(defRef)];
    BossInstance b;
    b.defRef = defRef;
    b.pos = {192.0f, -90.0f};

    b.hull = alloc();
    {
        Entity& h = pool_[static_cast<std::size_t>(b.hull)];
        h.kind = EKind::BossHull;
        h.team = Team::Enemy;
        h.maxHp = h.hp = std::max(1, static_cast<int>(
                                         static_cast<float>(def.hullHp) * mods_.hpMul));
        h.pos = b.pos;
        h.sprite = def.hullSprite;
        h.bossInstance = static_cast<int>(bosses_.size());
        h.weaponDef = -1;
    }
    for (std::size_t c = 0; c < def.components.size(); ++c) {
        const BossComponentDef& cd = def.components[c];
        const int ci = alloc();
        Entity& e = pool_[static_cast<std::size_t>(ci)];
        e.kind = EKind::BossComponent;
        e.team = Team::Enemy;
        e.maxHp = e.hp = std::max(1, static_cast<int>(
                                         static_cast<float>(cd.hp) * mods_.hpMul));
        e.weaponDef = cd.weapon.empty() ? -1 : data_.findWeapon(cd.weapon);
        e.pos = b.pos + Vec2{static_cast<float>(cd.offsetX),
                             static_cast<float>(cd.offsetY)};
        e.sprite = cd.sprite;
        e.bossInstance = static_cast<int>(bosses_.size());
        e.componentIndex = static_cast<int>(c);
        e.rateMul = mods_.rateMul;
        e.fireTimer = cd.firstFireDelay;
        b.components.push_back(ci);
    }
    // arenaOcean arena: the world becomes open sea while this boss lives,
    // so land installations left over from the approach (AA nests, bunkers,
    // tanks) would visibly slide across the water — sink them. Ships are
    // at home on the sea and stay.
    if (def.arenaOcean) {
        std::vector<int> toSink;
        for (std::size_t i = 0; i < pool_.size(); ++i) {
            const Entity& e = pool_[i];
            if (!e.alive || e.kind != EKind::Enemy) continue;
            const EnemyDef& ed = data_.enemies[static_cast<std::size_t>(e.enemyDef)];
            if (ed.ground && !ed.ship) toSink.push_back(static_cast<int>(i));
        }
        for (int i : toSink) killEnemy(i, false);
    }
    // First air-group sortie lands shortly after the ship settles in
    // (difficulty-scaled like the re-armed intervals below).
    b.sortieTimer = def.sortieInterval > 0.0f
                        ? def.sortieInterval * 0.55f * mods_.bossPressureMul
                        : 0.0f;
    bosses_.push_back(std::move(b));
    events_.push_back({SimEvent::Type::BossSpawned, def.name, defRef, {}});
}

Simulation::BossView Simulation::bossView() const {
    BossView v;
    for (const auto& b : bosses_) {
        if (b.state >= 3) continue;
        const BossDef& def = data_.bosses[static_cast<std::size_t>(b.defRef)];
        v.arenaOcean = def.arenaOcean;
        v.hullSprite = def.hullSprite.c_str();
        v.sailing = b.sailing;
        v.sailDir = b.sailDir;
        int hp = 0, maxHp = def.hullHp;
        if (b.hull >= 0 && pool_[static_cast<std::size_t>(b.hull)].alive)
            hp += pool_[static_cast<std::size_t>(b.hull)].hp;
        for (std::size_t c = 0; c < b.components.size(); ++c) {
            maxHp += def.components[c].hp;
            const Entity& e = pool_[static_cast<std::size_t>(b.components[c])];
            if (e.alive) hp += e.hp;
        }
        v.active = true;
        v.name = def.name;
        v.hpFraction = maxHp > 0 ? static_cast<float>(hp) / static_cast<float>(maxHp) : 0.0f;
        break;  // one boss at a time
    }
    return v;
}

void Simulation::updateBosses(float dt) {
    for (auto& b : bosses_) {
        if (b.state >= 3) continue;
        const BossDef& def = data_.bosses[static_cast<std::size_t>(b.defRef)];
        b.stateTimer += dt;

        if (b.state == 0) {
            // Entry: climb down to entry line.
            b.pos.y += 45.0f * dt;
            if (b.pos.y >= def.entryY) {
                b.pos.y = def.entryY;
                b.state = 1;
                b.stateTimer = 0.0f;
            }
        } else if (b.state == 1) {
            // Undock check (mobile drydock): once the last destructible
            // mount is gone the dock breaks loose and starts maneuvering.
            // Deterministic: the initial heading is always screen-left.
            if (def.sailSpeed > 0.0f && !b.sailing) {
                bool compsLeft = false;
                for (std::size_t c = 0; c < b.components.size(); ++c) {
                    if (def.components[c].destructibleTarget &&
                        pool_[static_cast<std::size_t>(b.components[c])].alive) {
                        compsLeft = true;
                        break;
                    }
                }
                if (!compsLeft) {
                    b.sailing = true;
                    b.sailDir = -1.0f;
                    emitSound("boss_phase");  // the undock alarm
                }
            }
            if (b.sailing) {
                // Sailing replaces the anchored position entirely; bounce
                // off margins that keep the full hull on screen.
                const float half =
                    static_cast<float>(def.hullWidth) * 0.5f + 6.0f;
                const float lo = half, hi = kPlayW - half;
                b.pos.x += def.sailSpeed * b.sailDir * dt;
                if (b.pos.x <= lo && b.sailDir < 0.0f) b.sailDir = 1.0f;
                else if (b.pos.x >= hi && b.sailDir > 0.0f) b.sailDir = -1.0f;
                b.pos.x = clamp(b.pos.x, lo, hi);
                b.pos.y = def.entryY;
            } else if (def.hoverAmp > 0.0f) {
                // Hover sway.
                b.pos.x = 192.0f + def.hoverAmp *
                    std::sin(2.0f * kPi * def.hoverFreq * b.stateTimer);
                b.pos.y = def.entryY + 8.0f * std::sin(2.0f * kPi * 0.07f * b.stateTimer);
            } else {
                // Anchored: an island fortress stands on rock (no sway).
                b.pos.x = 192.0f;
                b.pos.y = def.entryY;
            }
        } else if (b.state == 2) {
            // Death chain: the ship tears itself apart visually while the
            // continuous boss_breakup bed (started when the hull went down)
            // rumbles underneath. Deliberately NO discrete boom sounds here:
            // fixed-interval full-attack booms read as a drum roll.
            b.pos.y += 20.0f * dt;
            b.deathChain -= dt;
            if (b.deathChain <= 0.0f) {
                b.deathChain = 0.14f;
                const Vec2 bp = b.pos + Vec2{rng_.range(-90, 90), rng_.range(-56, 56)};
                explosions_.push_back({bp, 0.0f, rng_.chance(0.4f) ? 2 : 1, false});
                // Blow remaining components as the ship breaks apart.
                for (int ci : b.components) {
                    Entity& e = pool_[static_cast<std::size_t>(ci)];
                    if (e.alive && rng_.chance(0.3f)) {
                        explosions_.push_back({e.pos, 0.0f, 1, false});
                        kill(ci);
                    }
                }
            }
            if (b.stateTimer > 2.6f) {
                b.state = 3;
                // Catastrophic finale: visuals keep the staggered secondary
                // blasts, but audio is a SINGLE 4.4 s catastrophe sample —
                // its internal secondations are placed inside the buffer at
                // irregular times, so nothing drums in sequence.
                explosions_.push_back({b.pos, 0.0f, 4, false});
                explosions_.push_back({b.pos + Vec2{-52, -26}, -0.20f, 3, false});
                explosions_.push_back({b.pos + Vec2{52, 26}, -0.20f, 3, false});
                explosions_.push_back({b.pos + Vec2{-34, 34}, -0.42f, 2, false});
                explosions_.push_back({b.pos + Vec2{38, -34}, -0.42f, 2, false});
                emitSoundAt("explosion_boss", b.pos);
                if (b.hull >= 0) kill(b.hull);
                // Victory reward (v1.1.0): keep the intended category
                // (every shipped boss drops a weapon upgrade), substitute a
                // useful weapon-family reward when that is redundant for
                // this player, and skip cleanly if nothing is useful.
                const PowerupKind intended =
                    powerupKindOf(data_.findPowerup(def.defeatDrop));
                const int drop = selectRewardPowerup(
                    intended, isWeaponRewardKind(intended));
                if (drop >= 0) spawnPowerup(drop, b.pos);
                events_.push_back({SimEvent::Type::BossDefeated, "boss_defeated",
                                   def.hullScore, b.pos});
            }
            continue;  // components frozen during death sequence
        }

        // Move hull & components with the boss body.
        if (b.hull >= 0 && pool_[static_cast<std::size_t>(b.hull)].alive)
            pool_[static_cast<std::size_t>(b.hull)].pos = b.pos;

        // Phase from remaining total hp.
        int hp = 0, max = def.hullHp;
        for (std::size_t c = 0; c < b.components.size(); ++c) {
            max += def.components[c].hp;
            const Entity& e = pool_[static_cast<std::size_t>(b.components[c])];
            if (e.alive) hp += e.hp;
        }
        const float frac = max > 0 ? static_cast<float>(hp) / static_cast<float>(max) : 0.0f;
        int phase = 0;
        for (std::size_t p = 0; p < def.phases.size(); ++p) {
            if (frac <= def.phases[p].hpFraction) phase = static_cast<int>(p) + 1;
        }
        if (phase != b.phase) {
            b.phase = phase;
            emitSound("boss_phase");
        }
        // Multi-stage fortress: doors blow open once the mounts are beaten
        // down to the trigger fraction — the hull sprite swaps to the open
        // variant (exposed bays + extra phase guns sell the last stand).
        if (!def.hullSpriteOpen.empty() && def.openAtFraction < 1.9f &&
            frac <= def.openAtFraction && b.hull >= 0 &&
            pool_[static_cast<std::size_t>(b.hull)].sprite != def.hullSpriteOpen) {
            pool_[static_cast<std::size_t>(b.hull)].sprite = def.hullSpriteOpen;
            emitSound("explosion_small");
        }
        const float phaseRate = phase > 0 && phase <= static_cast<int>(def.phases.size())
            ? def.phases[static_cast<std::size_t>(phase - 1)].rateMul
            : 1.0f;

        // Air-group sorties (carrier bosses): catapult fighters off the deck
        // while the ship fights. Intervals jitter and tighten per phase so
        // launches never settle into a rhythm the player can lean on.
        if (b.state == 1 && def.sortieInterval > 0.0f && !def.sortieEnemy.empty()) {
            b.sortieTimer -= dt;
            if (b.sortieTimer <= 0.0f) {
                const int enemyRef = data_.findEnemy(def.sortieEnemy);
                if (enemyRef >= 0) {
                    for (int k = 0; k < def.sortieCount; ++k) {
                        const Vec2 sp =
                            b.pos + Vec2{rng_.range(-30.0f, 30.0f),
                                         rng_.range(-46.0f, -8.0f)};
                        // Event factors are plain 1.0: spawnEnemy applies
                        // the difficulty hp/rate/speed mods exactly once.
                        // (v1.0.x passed mods_.speedMul into the ignored
                        // parameter here; keeping that with a live
                        // parameter would double-scale sortie movement.)
                        spawnEnemy(enemyRef, sp, 1.0f, 1.0f, 1.0f, -1, -1);
                        // Ship launches (drydock) hit the water with a splash.
                        if (data_.enemies[static_cast<std::size_t>(enemyRef)].ship)
                            emitSoundAt("splash", sp);
                    }
                }
                // Difficulty compresses the sortie cadence (v1.1.0):
                // Hard -25%, Ace -44% interval -> noticeably more
                // reinforcements per boss fight; Easy/Normal unchanged.
                const float pmul = phase == 0 ? 1.0f : (phase == 1 ? 0.78f : 0.58f);
                b.sortieTimer = def.sortieInterval * pmul *
                                mods_.bossPressureMul * rng_.range(0.85f, 1.15f);
            }
        }

        // Component behavior.
        for (std::size_t c = 0; c < b.components.size(); ++c) {
            Entity& e = pool_[static_cast<std::size_t>(b.components[c])];
            if (!e.alive) continue;
            e.pos = b.pos + Vec2{static_cast<float>(def.components[c].offsetX),
                                 static_cast<float>(def.components[c].offsetY)};
            e.flashTimer = std::max(0.0f, e.flashTimer - dt);
            // Predictive turret: track the player with lead for shell
            // flight time (deterministic; barrel-down at angle 0).
            if (def.components[c].aimAtPlayer && player_.alive) {
                const float dist = length(player_.pos - e.pos);
                const float lead = clamp(dist / 300.0f, 0.0f, 0.7f);
                const Vec2 tgt = player_.pos + player_.vel * lead;
                e.angle = std::atan2(-(tgt.x - e.pos.x), tgt.y - e.pos.y);
            }
            if (b.state != 1) continue;
            // spawnShot/spawnVolley may grow pool_ and reallocate it, so the
            // component reference must be re-acquired after every spawn (the
            // enemy-firing loop in updateEnemies documents the same hazard).
            if (e.weaponDef >= 0) {
                e.fireTimer -= dt;
                if (e.fireTimer <= 0.0f) {
                    const WeaponDef& w = data_.weapons[static_cast<std::size_t>(e.weaponDef)];
                    const bool burst = w.burstCount > 1;
                    const int weaponDef = e.weaponDef;
                    const Vec2 pos = e.pos;
                    const float compInterval = def.components[c].fireInterval;
                    if (burst) {
                        spawnShot(weaponDef, pos + w.muzzle,
                                  playerAimDir(pos, player_.pos), Team::Enemy);
                    } else {
                        spawnVolley(weaponDef, pos, Team::Enemy, true);
                    }
                    Entity& f = pool_[static_cast<std::size_t>(b.components[c])];
                    if (burst) {
                        f.burstLeft = w.burstCount - 1;
                        f.burstTimer = w.burstDelay;
                    }
                    f.fireTimer = compInterval * f.rateMul * phaseRate;
                    emitSound(w.sound.c_str());
                }
            }
            {
                Entity& f = pool_[static_cast<std::size_t>(b.components[c])];
                if (f.burstLeft > 0) {
                    f.burstTimer -= dt;
                    if (f.burstTimer <= 0.0f) {
                        const WeaponDef& w =
                            data_.weapons[static_cast<std::size_t>(f.weaponDef)];
                        const int weaponDef = f.weaponDef;
                        const Vec2 pos = f.pos;
                        spawnShot(weaponDef, pos + w.muzzle,
                                  playerAimDir(pos, player_.pos), Team::Enemy);
                        Entity& g = pool_[static_cast<std::size_t>(b.components[c])];
                        --g.burstLeft;
                        g.burstTimer = w.burstDelay;
                    }
                }
            }
        }

        // Extra phase weapon fired by the hull.
        if (b.state == 1 && phase > 0 &&
            phase <= static_cast<int>(def.phases.size())) {
            const BossPhaseDef& pd = def.phases[static_cast<std::size_t>(phase - 1)];
            if (!pd.extraWeapon.empty()) {
                b.extraTimer -= dt;
                if (b.extraTimer <= 0.0f) {
                    // Difficulty also compresses the heavy phase weapon
                    // (v1.1.0 bossPressureMul; 1.0 keeps Easy/Normal).
                    b.extraTimer = pd.extraInterval * mods_.bossPressureMul;
                    spawnVolley(data_.findWeapon(pd.extraWeapon), b.pos,
                                Team::Enemy, true);
                    emitSound("enemy_gun");
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Effects
// ---------------------------------------------------------------------------
void Simulation::updateEffects(float dt) {
    for (auto it = particles_.begin(); it != particles_.end();) {
        it->life -= dt;
        if (it->life <= 0.0f) {
            it = particles_.erase(it);
            continue;
        }
        it->vel = it->vel - it->vel * (it->drag * dt);
        it->pos = it->pos + it->vel * dt;
        ++it;
    }
    for (auto it = explosions_.begin(); it != explosions_.end();) {
        it->t += dt;
        const float dur = it->sizeClass == 0 ? 0.42f
                        : it->sizeClass == 1 ? 0.62f
                        : it->sizeClass == 3 ? 1.10f
                        : it->sizeClass >= 4 ? 1.40f : 0.9f;
        if (it->t >= dur)
            it = explosions_.erase(it);
        else
            ++it;
    }
}

// ---------------------------------------------------------------------------
// Collision
// ---------------------------------------------------------------------------
void Simulation::buildColliders() {
    grid_.clear();
    colliderOwner_.clear();

    auto add = [&](int owner, std::uint32_t cat, Rect r) {
        grid_.insert(owner, cat, r);
        colliderOwner_.push_back(static_cast<std::uint16_t>(owner));
    };

    if (player_.alive && player_.specialTimer <= 0.0f) {
        // Tiny 10x10 hitbox at the cockpit.
        add(-1, kCatPlayer, rectFromCenter(player_.pos, 10.0f, 10.0f));
    }

    for (std::size_t i = 0; i < pool_.size(); ++i) {
        Entity& e = pool_[i];
        if (!e.alive) continue;
        switch (e.kind) {
        case EKind::Shot: {
            const WeaponDef& w = data_.weapons[static_cast<std::size_t>(e.weaponDef)];
            float sw = 5.0f, sh = 5.0f;
            shotSize(w.kind, sw, sh);
            add(static_cast<int>(i),
                e.team == Team::Player ? kCatPlayerProjectile : kCatEnemyProjectile,
                rectFromCenter(e.pos, sw, sh));
            break;
        }
        case EKind::Enemy: {
            const EnemyDef& def = data_.enemies[static_cast<std::size_t>(e.enemyDef)];
            add(static_cast<int>(i),
                def.ground ? kCatEnemyGround : kCatEnemyAir,
                {e.pos.x + static_cast<float>(def.hitX) - static_cast<float>(def.hitW) * 0.5f,
                 e.pos.y + static_cast<float>(def.hitY) - static_cast<float>(def.hitH) * 0.5f,
                 static_cast<float>(def.hitW), static_cast<float>(def.hitH)});
            break;
        }
        case EKind::Powerup:
            add(static_cast<int>(i), kCatPowerup, rectFromCenter(e.pos, 22.0f, 22.0f));
            break;
        case EKind::BossHull: {
            const BossDef& def = data_.bosses[static_cast<std::size_t>(
                bosses_[static_cast<std::size_t>(e.bossInstance)].defRef)];
            add(static_cast<int>(i), kCatBoss,
                rectFromCenter(e.pos, static_cast<float>(def.hullWidth) - 16.0f,
                               static_cast<float>(def.hullHeight) - 12.0f));
            break;
        }
        case EKind::BossComponent: {
            const BossDef& def = data_.bosses[static_cast<std::size_t>(
                bosses_[static_cast<std::size_t>(e.bossInstance)].defRef)];
            const BossComponentDef& cd = def.components[static_cast<std::size_t>(e.componentIndex)];
            add(static_cast<int>(i), kCatBoss,
                rectFromCenter(e.pos, static_cast<float>(cd.width) - 6.0f,
                               static_cast<float>(cd.height) - 6.0f));
            break;
        }
        }
    }
}

void Simulation::resolveCollisions() {
    constexpr std::uint32_t kAll =
        kCatPlayer | kCatPlayerProjectile | kCatEnemyAir | kCatEnemyGround |
        kCatEnemyProjectile | kCatPowerup | kCatBoss;

    struct Pending {
        int shot = -1;
        int target = -1;
        bool hitPlayer = false;
        bool takeShot = false;
        bool hullHit = false;  // boss hull armor: resolved after other hits
    };
    std::vector<Pending> pendings;

    grid_.queryPairs(kAll, kAll, [&](const Collider& a, const Collider& b) {
        const bool aPlayerShot = (a.category & kCatPlayerProjectile) != 0;
        const bool bPlayerShot = (b.category & kCatPlayerProjectile) != 0;
        const bool aEnemyTarget =
            (a.category & (kCatEnemyAir | kCatEnemyGround | kCatBoss)) != 0;
        const bool bEnemyTarget =
            (b.category & (kCatEnemyAir | kCatEnemyGround | kCatBoss)) != 0;
        const bool aEnemyShot = (a.category & kCatEnemyProjectile) != 0;
        const bool bEnemyShot = (b.category & kCatEnemyProjectile) != 0;
        const bool aPowerup = (a.category & kCatPowerup) != 0;
        const bool bPowerup = (b.category & kCatPowerup) != 0;

        // Player shot vs enemy target.
        if (aPlayerShot && bEnemyTarget)
            pendings.push_back({a.entityId, b.entityId, false, true});
        else if (bPlayerShot && aEnemyTarget)
            pendings.push_back({b.entityId, a.entityId, false, true});
        // Enemy shot vs player.
        else if ((aEnemyShot && (b.category & kCatPlayer)) ||
                 (bEnemyShot && (a.category & kCatPlayer))) {
            pendings.push_back({aEnemyShot ? a.entityId : b.entityId,
                                -1, true, true});
        }
        // Player vs enemy body.
        else if ((a.category & kCatPlayer) && bEnemyTarget)
            pendings.push_back({-1, b.entityId, true, false});
        else if ((b.category & kCatPlayer) && aEnemyTarget)
            pendings.push_back({-1, a.entityId, true, false});
        // Player vs power-up.
        else if ((a.category & kCatPlayer) && bPowerup)
            pendings.push_back({-1, b.entityId, false, false});
        else if ((b.category & kCatPlayer) && aPowerup)
            pendings.push_back({-1, a.entityId, false, false});
    });

    // Resolve pending hits. Order-independent thanks to alive checks; boss
    // hulls with living destructible components spark but do not consume
    // shots, letting them reach the component colliders inside the hull.
    for (const auto& p : pendings) {
        if (p.hitPlayer && p.target == -1) {
            // Enemy bullet hits the player.
            if (player_.invuln <= 0.0f && player_.alive) {
                // Kind check: an earlier killEnemy may have recycled this index.
                if (p.shot >= 0 && pool_[static_cast<std::size_t>(p.shot)].alive &&
                    pool_[static_cast<std::size_t>(p.shot)].kind == EKind::Shot)
                    kill(p.shot);
                damagePlayer();
            }
            continue;
        }
        if (p.hitPlayer && p.target >= 0) {
            // Ramming.
            if (player_.invuln <= 0.0f && player_.alive) {
                Entity& t = pool_[static_cast<std::size_t>(p.target)];
                if (t.alive) {
                    if (t.kind == EKind::Enemy &&
                        data_.enemies[static_cast<std::size_t>(t.enemyDef)].deathEffect <= 1 &&
                        !data_.enemies[static_cast<std::size_t>(t.enemyDef)].ground) {
                        killEnemy(p.target, true);
                    }
                    damagePlayer();
                }
            }
            continue;
        }
        if (p.target >= 0 && p.shot == -1) {
            // Power-up pickup.
            Entity& pu = pool_[static_cast<std::size_t>(p.target)];
            if (!pu.alive || pu.kind != EKind::Powerup || !player_.alive) continue;
            const PowerupDef& def = data_.powerups[static_cast<std::size_t>(pu.powerupDef)];
            // Collection-time revalidation (v1.1.0): a pickup that became
            // redundant after spawning (player hit full health / filled the
            // bomb inventory / maxed the weapon while it drifted in) is NOT
            // consumed: no state change, no score-only award, no sound. It
            // keeps drifting and expires on its own — visible power-ups are
            // never silently transformed or deleted mid-flight. (Spawning
            // already avoids such duplicates via the pending-count gate;
            // this is the last-resort overflow guard.)
            if (!powerupUsefulNow(def.kind)) continue;
            switch (def.kind) {
            case PowerupKind::WeaponUp:
                ++player_.weaponLevel;  // revalidated: below max level
                break;
            case PowerupKind::Spread:
                if (player_.weapon != WeaponClass::Spread) player_.weapon = WeaponClass::Spread,
                    player_.weaponLevel = 1;
                else player_.weaponLevel = std::min(
                    player_.weaponLevel + 1, weaponClassMaxLevel(WeaponClass::Spread));
                break;
            case PowerupKind::Cannon:
                if (player_.weapon != WeaponClass::Cannon) player_.weapon = WeaponClass::Cannon,
                    player_.weaponLevel = 1;
                else player_.weaponLevel = std::min(
                    player_.weaponLevel + 1, weaponClassMaxLevel(WeaponClass::Cannon));
                break;
            case PowerupKind::Rocket:
                if (player_.weapon != WeaponClass::Rocket) player_.weapon = WeaponClass::Rocket,
                    player_.weaponLevel = 1;
                else player_.weaponLevel = std::min(
                    player_.weaponLevel + 1, weaponClassMaxLevel(WeaponClass::Rocket));
                break;
            case PowerupKind::Bomb:
                player_.bombs = std::min(player_.bombs + 1, tuning::kBombCap);
                break;
            case PowerupKind::Life:
                ++player_.lives;
                break;
            case PowerupKind::Repair:
                player_.hp = std::min(player_.maxHp, player_.hp + 1);
                break;
            }
            addScore(50);
            events_.push_back({SimEvent::Type::PowerupTaken, def.name,
                               static_cast<int>(def.kind), pu.pos});
            emitSound("powerup");
            kill(p.target);
            continue;
        }

        // Player shot vs enemy target.
        if (p.shot < 0 || p.target < 0) continue;
        Entity& shot = pool_[static_cast<std::size_t>(p.shot)];
        Entity& target = pool_[static_cast<std::size_t>(p.target)];
        if (!shot.alive || !target.alive) continue;
        // killEnemy()/kill() above push indices straight onto the LIFO free
        // list, and a power-up spawned by a later pending kill can reuse an
        // index this pair still names — alive alone does not prove it is the
        // SAME entity. Re-validate kinds/refs before touching payload data
        // (a recycled shot index was crashing on data_.weapons[-1]).
        if (shot.kind != EKind::Shot || shot.weaponDef < 0 ||
            shot.weaponDef >= static_cast<int>(data_.weapons.size())) continue;
        if (target.kind != EKind::Enemy && target.kind != EKind::BossComponent &&
            target.kind != EKind::BossHull) continue;
        const int targetKind = static_cast<int>(target.kind);
        const int bossInst = target.bossInstance;
        const int compIndex = target.componentIndex;
        const bool consumeShot = shot.penetration <= 0;
        const int damage =
            data_.weapons[static_cast<std::size_t>(shot.weaponDef)].damage;

        // Boss hull is armored while destructible components remain.
        if (target.kind == EKind::BossHull) {
            const BossInstance& b = bosses_[static_cast<std::size_t>(target.bossInstance)];
            bool compsLeft = false;
            const BossDef& bdef = data_.bosses[static_cast<std::size_t>(b.defRef)];
            for (std::size_t c = 0; c < b.components.size(); ++c) {
                if (bdef.components[c].destructibleTarget &&
                    pool_[static_cast<std::size_t>(b.components[c])].alive) {
                    compsLeft = true;
                    break;
                }
            }
            if (compsLeft || b.state != 1) {
                // Armor: impact sparks; the shot passes through so it can
                // still hit the component colliders nested inside the hull.
                if (rng_.chance(0.35f))
                    particles_.push_back({shot.pos, {rng_.range(-30, 30), rng_.range(-60, -10)},
                                          0.2f, 0.2f, 2.0f, rgba(255, 240, 180, 255), 2.0f});
                continue;
            }
        }

        auto& tm = pool_[static_cast<std::size_t>(p.target)];
        tm.hp -= damage;
        tm.flashTimer = 0.08f;
        // Impact particles.
        particles_.push_back({shot.pos,
                              {rng_.range(-40, 40), rng_.range(-60, 0)},
                              0.18f, 0.18f, 2.5f, rgba(255, 255, 210, 255), 2.0f});
        if (tm.hp <= 0) {
            if (targetKind == static_cast<int>(EKind::Enemy)) {
                killEnemy(p.target, true);  // may grow pool: use indices below
            } else if (targetKind == static_cast<int>(EKind::BossComponent)) {
                const BossInstance& b = bosses_[static_cast<std::size_t>(bossInst)];
                const BossDef& bdef = data_.bosses[static_cast<std::size_t>(b.defRef)];
                const BossComponentDef& cd =
                    bdef.components[static_cast<std::size_t>(compIndex)];
                addScore(cd.score);
                explosions_.push_back({tm.pos, 0.0f, 1, false});
                events_.push_back({SimEvent::Type::BossComponentDestroyed,
                                   cd.name, cd.score, tm.pos});
                emitSoundAt("explosion_medium", tm.pos);
                kill(p.target);
            } else if (targetKind == static_cast<int>(EKind::BossHull)) {
                BossInstance& b = bosses_[static_cast<std::size_t>(bossInst)];
                const BossDef& bdef = data_.bosses[static_cast<std::size_t>(b.defRef)];
                b.state = 2;
                b.stateTimer = 0.0f;
                b.deathChain = 0.0f;
                addScore(bdef.hullScore);
                emitSoundAt("explosion_large", tm.pos);
                // Continuous rumble+crackle bed across the 2.6 s breakup
                // (replaces the old fixed-interval chain of full boom hits).
                emitSoundAt("boss_breakup", b.pos);
            }
        }
        // Consume the shot — but only if the index still names a live shot:
        // a killEnemy above may have recycled it (see re-validation above).
        Entity& sh = pool_[static_cast<std::size_t>(p.shot)];
        if (sh.alive && sh.kind == EKind::Shot) {
            if (consumeShot) kill(p.shot);
            else --sh.penetration;
        }
    }
}

// ---------------------------------------------------------------------------
// Damage & scoring
// ---------------------------------------------------------------------------
void Simulation::debugKillBosses() {
    for (auto& b : bosses_) {
        if (b.state != 1) continue;
        for (int ci : b.components) {
            Entity& e = pool_[static_cast<std::size_t>(ci)];
            if (!e.alive) continue;
            explosions_.push_back({e.pos, 0.0f, 1, false});
            kill(ci);
        }
        b.state = 2;
        b.stateTimer = 0.0f;
        b.deathChain = 0.0f;
        if (b.hull >= 0 && pool_[static_cast<std::size_t>(b.hull)].alive) {
            emitSoundAt("explosion_large", pool_[static_cast<std::size_t>(b.hull)].pos);
            emitSoundAt("boss_breakup", b.pos);
        }
    }
}

void Simulation::damagePlayer() {
    PlayerInternal& p = player_;
    if (!p.alive || p.invuln > 0.0f || godMode_) return;
    --p.hp;
    p.invuln = 2.0f;
    events_.push_back({SimEvent::Type::PlayerHit, "player_damage", p.hp, p.pos});
    emitSound("player_damage");
    explosions_.push_back({p.pos, 0.0f, 0, false});
    if (p.hp <= 0) {
        p.alive = false;
        --p.lives;
        p.respawnTimer = tuning::kRespawnDelay;
        explosions_.push_back({p.pos, 0.0f, 2, false});
        emitSoundAt("explosion_medium", p.pos);
        for (int k = 0; k < 24; ++k) {
            const Vec2 v = fromAngle(rng_.nextFloat() * 2.0f * kPi, rng_.range(30, 160));
            particles_.push_back({p.pos, v, rng_.range(0.4f, 0.9f), 0.9f,
                                  rng_.range(2.0f, 4.0f),
                                  rng_.chance(0.5f) ? rgba(255, 180, 60, 255)
                                                    : rgba(90, 90, 90, 200),
                                  1.2f});
        }
        events_.push_back({SimEvent::Type::PlayerDied, "", p.lives, p.pos});
    }
}

void Simulation::killEnemy(int i, bool byPlayer) {
    Entity& e = pool_[static_cast<std::size_t>(i)];
    if (!e.alive || e.kind != EKind::Enemy) return;
    const EnemyDef& def = data_.enemies[static_cast<std::size_t>(e.enemyDef)];
    // spawnPowerup() below can grow pool_ and REALLOCATE it, dangling `e`.
    // Capture everything still needed after the drops.
    const Vec2 pos = e.pos;
    const int forceDrop = e.forceDrop;
    const int formation = e.formation;
    if (byPlayer) {
        addScore(def.score);
        events_.push_back({SimEvent::Type::EnemyKilled, def.name, def.score, pos});
    }
    const bool overWater = !def.ground;  // simple effect placement heuristic
    explosions_.push_back({pos, 0.0f, def.deathEffect, overWater && def.deathEffect > 0});
    emitSoundAt(def.deathSound.c_str(), pos);

    // Debris/spark particles.
    const int puffs = 6 + def.deathEffect * 6;
    for (int k = 0; k < puffs; ++k) {
        const Vec2 v = fromAngle(rng_.nextFloat() * 2.0f * kPi,
                                  rng_.range(20.0f, 40.0f + static_cast<float>(def.deathEffect) * 50.0f));
        particles_.push_back({pos, v, rng_.range(0.3f, 0.8f), 0.8f,
                              rng_.range(1.5f, 3.5f),
                              rng_.chance(0.6f) ? rgba(255, 200, 80, 255)
                                                : rgba(120, 120, 120, 180),
                              1.5f});
    }

    // Drops (v1.1.0): every path runs the central eligibility gate. The
    // drop TRIGGER chance below is unchanged — only the CONTENTS of the
    // weighted table adapt to what would actually help the player.
    if (forceDrop >= 0) {
        // Scripted/guaranteed reward: intended item, else same-category
        // substitute, else any eligible reward; skip only if none.
        const PowerupKind intended = powerupKindOf(forceDrop);
        const int drop = selectRewardPowerup(intended,
                                             isWeaponRewardKind(intended));
        if (drop >= 0) spawnPowerup(drop, pos);
    } else if (def.dropChance > 0.0f && rng_.chance(def.dropChance)) {
        if (def.dropKind == DropKind::WeaponSpecific) {
            const int drop = selectRewardPowerup(
                powerupKindOf(data_.findPowerup(def.dropWeapon)), true);
            if (drop >= 0) spawnPowerup(drop, pos);
        } else {
            // Weighted random drop table (weights in kDropTable), filtered
            // to eligible candidates and re-normalised.
            const int drop = pickEligiblePowerup(kAllPowerupsMask);
            if (drop >= 0) spawnPowerup(drop, pos);
        }
    }

    // Formation bookkeeping. Also record the kill for the whole-formation
    // wipe bonus: position = where the last hull went down (popup anchor).
    // Non-player kills (rammed under a boss hull) void the wipe.
    if (formation >= 0) {
        for (auto& f : formations_) {
            if (f.id != formation) continue;
            --f.aliveCount;
            f.lastDeathPos = pos;
            f.lastDeathValid = byPlayer;
            break;
        }
    }
    kill(i);
}

}  // namespace ww
