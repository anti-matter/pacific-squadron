# AGENTS.md — Pacific Squadron

Guidance for AI agents (and new contributors) working on this repository.
Supersedes the original `2D vertical-scrolling.md` brief, which is deleted;
its still-valid principles are distilled here. See `README.md` for the
player-facing docs (controls, env-var table, tuning).

**Maintenance: update this file whenever a substantial and/or relevant
change lands** — new systems or conventions, content/level milestones,
changed workflows, new gotchas, or roadmap progress. Keep it current rather
than letting it drift; stale guidance is worse than none.

## What this is

An **original** WWII 2D vertical-scrolling arcade shooter (1942-style) in
modern **C++20** with **SDL3** and **CMake**. Every sprite, sound and music
track is generated procedurally and cached; gameplay content (weapons,
enemies, formations, paths, power-ups, bosses, stages) is plain JSON under
`assets/`. The game must remain **original art** — never copy names, sprites,
music or level layouts from copyrighted games; WWII *history* is fine, other
games' IP is not.

Key invariants:

- **Deterministic 60 Hz fixed-step simulation** (`src/game/Simulation.*`),
  fully decoupled from SDL. The `gamecore` static lib builds without SDL;
  only `src/app/`, `Renderer`, `Audio`, `Input` touch SDL. Never introduce
  wall-clock or RNG nondeterminism into the simulation (presentation-only
  code, like the ocean glint drift, may use `SDL_GetTicks`).
- **Data-driven**: new content is JSON + a procedural sprite, not code.
- **Portability**: Linux primary, Windows/macOS targets. No platform APIs
  outside SDL. RAII/value semantics; avoid deep inheritance.
- Logical resolution **384×512**, integer-scaled.

## Build & verify

```sh
cmake -S . -B build && cmake --build build -j8     # must stay warning-clean
ctest --test-dir build                              # must stay green
```

macOS: `brew install sdl3` first (only to *build* — the `.app` embeds its own
SDL3 copy, see Gotchas). The `PACIFIC_SQUADRON_MAC_BUNDLE` option is ON
by default, so the binary lands at
`./build/pacific-squadron.app/Contents/MacOS/pacific-squadron` (assets are copied
beside it) — the smoke-harness commands below need that path, or configure with
`-DPACIFIC_SQUADRON_MAC_BUNDLE=OFF` to keep the plain `./build/pacific-squadron`
path the docs assume.

**Windows (verified with Scoop)**: `scoop install cmake mingw ninja` gives the
toolchain (GCC, `windres` for the `.rc` icon, Ninja). SDL3 has no Scoop
package — download the official `SDL3-devel-<ver>-mingw.zip` from the
libsdl-org GitHub releases, unzip it, and configure with
`cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<unzip>/x86_64-w64-mingw32`.
The build copies `SDL3.dll` beside both executables (Windows has no rpath;
see the WIN32 block in `CMakeLists.txt`), so the game and tests run straight
out of the build tree as long as the MinGW runtime DLLs are on PATH (the
Scoop `mingw` package ensures that). Two compiler-warning gotchas fixed for
GCC ≥ 13 on Windows: the LRU-evict `unordered_map::erase` in
`EnvironmentBaker::get` carries a scoped `-Wnull-dereference` pragma (IPA
false positive inside inlined libstdc++ internals), and
`handleTerminateSignal` in `Application.cpp` is `#ifndef _WIN32`-guarded
(sigaction-only; SDL's console-ctrl handler drives quit on Windows).

**Windows release artifacts** come from CPack on a Release build:
`cpack --config build/CPackConfig.cmake` produces
`Pacific-Squadron-<ver>-windows-x64.zip` (extract + double-click
`bin\pacific-squadron.exe`) and the matching NSIS installer (Start Menu /
desktop shortcuts, Add/Remove-Programs entry, uninstaller; NSIS via
`scoop bucket add extras && scoop install nsis`). **Publishing a GitHub
release also triggers `.github/workflows/windows-release.yml`**, which
builds on `windows-latest` (image CMake/Ninja + MSYS2 UCRT MinGW + Chocolatey
NSIS — the windows-2025 image ships neither Scoop nor NSIS; local workstation
builds still use Scoop, same UCRT runtime family) with the official SDL3
mingw-devel zip pinned via its `SDL_VERSION` env (bump it together with the
local dependency) and attaches both artifacts, mirroring the macOS workflow. The game exe links the
MinGW runtime with plain `-static` — scoped `-Wl,-Bstatic -lwinpthread`
does NOT work because mingw-w64's g++ spec appends its own `-lwinpthread`
after the explicit flags — so the packages need no runtime DLLs beside the
bundled `SDL3.dll`, and "double-click just works" is verified by running
the extracted exe with PATH reduced to `C:\Windows\system32` (if that ever
regresses, `objdump -p build\pacific-squadron.exe | grep "DLL Name"` must
show SDL3.dll + system api-ms/KERNEL32 only). Gotchas: the NSIS MUI icon
path must stay in forward slashes (`TO_NATIVE_PATH` writes bare backslashes
into `CPackConfig.cmake`, whose parse then dies on `\U`), and the
uninstall registry entry lands under `WOW6432Node` because the Scoop NSIS
runtime is 32-bit (normal NSIS behavior — Windows' app list shows it fine).

**macOS release assets come from CI** (`.github/workflows/macos-release.yml`):
publishing a GitHub release triggers a `macos-latest` (arm64) build that zips
the `.app` with `ditto -c -k --keepParent` and `gh release upload`s
`Pacific-Squadron-<ver>-macos-arm64.zip`. SDL3 embedding needs no CI-specific
handling — it is the POST_BUILD bundler. Re-run manually (workflow_dispatch,
tag input) to re-attach after a broken build. The Windows and Linux release
workflows (`.github/workflows/windows-release.yml`,
`.github/workflows/linux-release.yml`, same trigger/dispatch pattern) attach
the zip + NSIS installer and the four Linux artifacts respectively; together
the three are the only CI.

**Linux release assets come from CI too**
(`.github/workflows/linux-release.yml`): publishing a GitHub release triggers
an `ubuntu-24.04` build (22.04 runners are deprecated; 24.04's glibc 2.39 is
still older than every mainstream distro's) that builds SDL3 3.4.18 from the
official source release (no prebuilt Linux SDL3 exists — the version pin is
kept in lockstep with the Windows workflow; bump both together), runs ctest,
audits the ISA pin with `readelf -n` (fails on any v3/v4 ISA requirement),
packages via cpack + the appimage target, smoke-runs all three artifact forms
headlessly (`WWII_SMOKE` + dummy video, incl. the extracted zip and the
AppImage via `APPIMAGE_EXTRACT_AND_RUN=1`), and `gh release upload`s
`pacific-squadron-<ver>-linux-x86_64.{zip,tar.gz}` +
`Pacific-Squadron-<ver>-x86_64.AppImage{,.zsync}`. Local packing (below) is
still the dev loop; CI is what publishes.

**Release artifacts (Linux)** come from the same staged install tree:
`cpack --config build/CPackConfig.cmake -G "TGZ;ZIP"` (run from the repo
root; bare `cd build && cpack` also works — `cpack -B` only redirects output,
it does not locate the config file) produces the zip/tarball with bundled
SDL3, generated README + `install.sh`, hicolor icons; `cmake --build build
--target appimage` builds the single-file AppImage (needs `appimagetool` on
PATH or `-DAPPIMAGETOOL=` — from the maintained `AppImage/appimagetool`
repo, never the archived AppImageKit one: only the
maintained tool embeds the static
[`type2-runtime`](https://github.com/AppImage/type2-runtime), which needs no
libfuse on the user's system; `-DAPPIMAGE_RUNTIME=` pins it for offline
builds). See README "Linux distributions".
`PACIFIC_SQUADRON_BUNDLE_SDL` now covers Linux too (ON by default):
`cmake/BundleSDLUnix.cmake` copies libSDL3 under its SONAME to
`<prefix>/lib/pacific-squadron` and the install rpath is
`$ORIGIN/../lib/pacific-squadron`.
- **Linux executables are ISA-pinned to x86-64-v2**
  (`-Wl,-z,x86-64-v2` on the `pacific-squadron` target). The v1.0.1 release
  AppImage shipped `x86 ISA needed: v2,v3,v4` — stamped by that build
  machine's toolchain, apparently merged from the bundled SDL3's used-note
  list — and glibc's loader then refused to start it on CPUs without AVX
  ("CPU ISA level is lower than required"). The pin keeps the note at
  baseline/v2 regardless of build machine; verify with
  `readelf -n build/pacific-squadron` after any release build (the
  linux-release.yml workflow audits this and fails the run on v3/v4). (The
  `x86-64-baseline` flag is NOT usable: binutils 2.47 crashes in
  `_bfd_x86_elf_merge_gnu_properties` when given it.)

**Version**: `major.minor.bugfix` lives only in `project(wwii_fighter VERSION
…)` at the top of `CMakeLists.txt`. Bump that one line, re-run `cmake -S . -B
build`; `cmake/version.h.in` generates `build/generated/version.h`
(`WW_VERSION_STRING`) for the splash line, and the same value feeds the macOS
plist. Configure fails if the version is not three numbers.

Headless screenshot + autopilot harness (run **from the repo root**, use
`./build/pacific-squadron` — an installed copy in `~/.local/bin` may be
stale):

```sh
WWII_START_STAGE=5 WWII_BOSS_NOW=3 WWII_SMOKE=30 WWII_SMOKE_GOD=1 \
WWII_SMOKE_NOAUTO=1 WWII_SMOKE_SHOT=/tmp/opencode/x.png WWII_SMOKE_SHOT_AT=20 \
SDL_VIDEODRIVER=dummy ./build/pacific-squadron
```

- `WWII_SMOKE_NOAUTO=1` = idle player (keeps targets on screen).
- `WWII_SMOKE_KILL_BOSS_AT=10` = force every engaged boss into its death
  chain at that **sim** time — drives the StageComplete→StageIntro
  transition headlessly without grinding the boss down.
- `WWII_SMOKE_STATE=StageIntro` = jump straight to a state from the title
  (Options/Help/HelpN/HighScores/StageIntro).
- `WWII_SMOKE_POP=1` = inject six score popups anchored far off every edge
  once gameplay starts — verifies the bonus-award on-screen clamp (screenshot
  ~1 s after the stage intro ends, before the 2 s hold expires).
- `WWII_SMOKE_BOMB_AT=8,9.5` = press the BOMB special at those **sim** times
  (comma-separated) — headless verification of bomb effects.
- `WWII_DIFFICULTY=2` = force the difficulty tier (0..3 = Easy/Normal/Hard/
  Ace, invalid -> Normal) regardless of the settings file; smoke logs print
  `[smoke] difficulty=` and one `[smoke] t=.. state=.. stage=..` line per
  state/stage change (campaign-chain verification without a display).
- `WWII_SMOKE_TURBO=1` = burn the sim clock in a batched loop (no
  present/pacing) — full-campaign smokes finish in seconds. Never combine
  with `WWII_SMOKE_SHOT` (screenshots disable turbo automatically); FPS-
  dependent presentation is meaningless in this mode.
- `WWII_SMOKE_SHOT_AT` is **real elapsed time**, not stage time (~2–3 s
  offset; the splash gate + intro eat a few seconds).
- `WWII_BOSS_NOW` skips to the current stage's boss. Note it spawns the boss
  *early*, i.e. before the stage's arena terrain has scrolled in — to verify
  an arena's real look, run the full scripted timing instead
  (e.g. `WWII_SMOKE=134 WWII_SMOKE_SHOT_AT=128` for a `bossTime` of 120).

## Layout

- `src/game/` — simulation, data loading (`GameData.*`), stage script
  (`LevelScript.*`), tuning constants (`Tuning.h`).
- `src/graphics/ProceduralArt.cpp` — entity/boss/HUD sprite generation.
- `src/graphics/EnvironmentArt.cpp` — scenery sprite generation (`env_*`:
  trees, buildings, rocks, pond) consumed by the terrain baker.
- `src/graphics/Environment.cpp` — `EnvironmentBaker`: bakes full-width
  64 px land "chunks" (farmland, roads, set pieces, trees) into pooled
  `env_chunk_N` textures; falls back to the legacy 32 px filler tiles.
- `src/graphics/SpriteKit.h` — shared `kit::` raster toolkit (`Hi`,
  `shade`, `mix24`, `mixPacked`, `outlineSilhouette`, `softBlendEllipse`).
- `src/app/Application.cpp` — rendering, menus/help, smoke harness.
- `assets/data/{weapons,enemies,bosses,stages,anims,...}/*.json`.
- `tests/test_data.cpp` — data pins (see below); `tests/test_difficulty.cpp`
  and `tests/test_powerups.cpp` — the v1.1.0 ladder/eligibility pins.

## Sprite system rules

- Sprites are generated in `ProceduralArt.cpp` and registered with `add()`
  in the registration block. **An unknown sprite name renders the entity
  invisible** — grep registrations before debugging "missing" enemies.
- **Bump `kArtCacheVersion` whenever generated art changes**, or every
  existing install keeps loading stale cached pixels.
- Boss hulls auto-swap variants at HP thresholds when registered:
  `_light` (<85%), `_dmg` (<70%), `_wreck` (<35%), plus `_flash`
  (`toFlashSilhouette`) for hit feedback. Register all for a new boss.
- `WWII_DUMP_SPRITES=/tmp/opencode/sprites` (Debug build) dumps every
  registered sprite as PNG — but only when the art cache is missing:
  `rm ~/.local/share/pacific-squadron/pacific-squadron/art_cache.bin` first.
- Shared look helpers: `softDisc` (AA'd discs), `outlineSilhouette` (crisp
  contour), `mix`/`shadeBy`, deterministic `hash`/`frand`.
- **`kit::mix24` takes raw `0xRRGGBB`; `col()`-packed `0xRRGGBBAA` values
  need `kit::mixPacked`** — passing packed operands into `mix24` double-
  shifts the channels (the famous purple-sprite bug).
- **Terrain chunks** (`Environment.cpp`): land rows in `Island`/`Jungle`
  segments render as baked 384×64 `env_chunk_N` textures instead of 32 px
  tiles. Everything in a bake is keyed to **absolute world coordinates**
  (candidate grids, hash keys, structure cells) so neighbouring padded
  canvases make identical decisions — any per-chunk-relative keying shows
  up as a visible band every 64 px. Verify seams with
  `WWII_DUMP_CHUNKS=/tmp/dir` (Debug; dumps canvas PPMs; compare chunk N
  canvas row 32 vs chunk N+1 row 95 — seam diff should be in the same
  range as adjacent interior rows, ~5–10).
- **Composed-land coastlines are baked, not tiled**: each span's bake extends
  through its adjacent shore band to the real waterline (`Coast`/`CoastEdge`
  in Environment.cpp). The land/water edge is a curved waterline
  (`coastEdgeY`, coherent noise keyed to world X — identical in every canvas),
  with a curved sand→grass coverage ramp in the LandMask (features only stamp
  at full coverage, so the tree line follows the curve), an alpha fade of a few
  px at the water edge, and a baked soft broken-cream foam fringe (never a
  solid white line). Where the neighbour beyond the shore band is land
  (fortress/airfield), the edge is a dry `joint` blend instead. In
  `Application::renderTerrain`, shore bands adjacent to composed land draw
  **plain sea filler** (the chunk paints beach/land/foam over them) and a
  filler tile is skipped only when its full 32 px range lies inside a span
  (`composedTileCovered`); centre-based skipping leaves clear-colour
  (`0x06101C`) stripes at every coastline.
- **Bake budget only counts real bakes** (`EnvironmentBaker::get`): open-water
  cells never find a span and never cache, so incrementing `frameBakes_` on
  them starves the next land chunk until it has scrolled past (symptom: the
  far shore of a wide ocean gap renders as open water with baked-looking
  ground units parked on it). Keep the increment after the span search.
- **The chunk cache is stage-scoped** (`EnvironmentBaker::cacheStage_`): cache
  keys are ABSOLUTE world cells, but every stage's scroll starts at Y 0, so the
  rows collide across stages (stage 2 jungle 3740..5200 vs stage 3 ocean
  4080+). `get()` drops the whole cache when the rendered `StageDef` changes.
  Without this, stage N+1 renders stage N's baked land as ghost terrain —
  ships that the sim correctly placed on open water appear on jungle (the
  stage-3 destroyer report; only fires across a stage transition, so direct
  `WWII_START_STAGE` launches look clean). Never key a bake by (cx,cy) alone.
- **Ground units never wade** (`src/game/Coastline.h` is the shared contract
  between baker and sim): `groundSurfaceAt()` = non-Ocean terrain, with shore
  bands only past their sea-facing margin (`coast::kGroundMargin` 48 px —
  clears the waterline wobble `coast::kWobbleMajor/Minor`, which
  `coastEdgeY` now derives from the same constants). The spawn gate uses it,
  and both movement paths (formation controller + solo `DriftDown`) refuse
  self-motion that would leave the grounded surface while keeping the world
  scroll carry. The formation check tests the LOWEST member (offsets hang
  below the anchor) and projects spawn overshoot landward.
- **Ships never beach** (mirror of the above, same file): `seaSurfaceAt()` =
  Ocean rows clear of `coast::kShipMargin` (waterline wobble + foam) at any
  shore band's sea-facing edge. The spawn gate keeps a ship's CENTRE on raw
  Ocean (fringe hulls are kept, not dropped); the formation controller
  (`holdsAtSea` + `seaBowDrop` = half hull height) and the solo ship branch in
  `updateEnemies` then refuse `DriftDown` self-motion that would drag the bow
  into the rendered shore and nudge spawn-fringe hulls seaward, always keeping
  the scroll carry. Both ship holds are skipped while an `arenaOcean` boss is
  alive (that arena renders open sea regardless of the stage terrain under it;
  sortie ships must not be held by the raw segment kinds). Pre-fix, ships
  spawned over ocean sailed landward at their own speed and grounded on the
  beach (visible in stage 6's exit-coast escort wave). A second leak of the
  same symptom: the fringe tests must be BOUNDED to the outside of the band
  edge (`fromY - m < y < fromY` / `topEdge <= y < topEdge + m`) — an
  unbounded `y < edge + m` rejects the entire ocean on one side of every
  shore band, so the hold never latched anywhere, the rescue walk found
  nothing, and ships again sailed landward (stage 5 destroyer report).
  `test_sea_surface_fringe` pins the semantics; if a rescue walk fails, the
  holds now weld the ship to the terrain carry instead of accepting the
  landward step.
- **Pool compaction must remap every raw entity index holder** (`Simulation`):
  `FormationInstance::members` stores raw pool indices, so `compactPool()` rebuilds
  `pool_` *and* rewrites the member lists through an old→new remap; `kill()` removes
  formation membership immediately (the index goes straight to `freeList_` and could be
  reused before the next `updateFormations` sweep). A compaction without the remap leaves
  formations steering shifted strangers while their real members orphan: formation members
  get no solo motion, so frozen hulls sit at a fixed screen Y while the world scroll walks
  them landward — "ships on land" mid-stage, immune to off-screen despawn (stage 5/6 report;
  only fires when compaction runs while a ship formation is alive, which no headless smoke
  run hit). `test_pool_compaction_remaps_formations` forces `debugCompact()` with dead
  indices below the ships and pins center-on-ocean + never-frozen + never-immortal. Boss
  slots stay safe the old way: `compactIfNeeded()` never runs during an engaged boss.
- **Never hold an `Entity&` across a spawn** (`Simulation`): `alloc()` may
  `pool_.push_back` and REALLOCATE the whole pool, so any reference taken
  before `spawnEnemy`/`spawnShot`/`spawnVolley`/`spawnPowerup` dangles
  (ASan: heap-use-after-free writes in the enemy/boss firing paths and in
  `killEnemy`). Capture what you need into locals, then re-acquire `pool_[i]`
  for every write after the spawn. Related: `resolveCollisions` pending pairs
  store RAW indices, and `killEnemy` frees + immediately recycles them (LIFO
  `freeList_`), so a later pair can name a DIFFERENT live entity — re-validate
  `kind`/`weaponDef` range, not just `alive` (a recycled shot index crashed on
  `data_.weapons[-1]` in stage 8 under sustained fire).
- **`env_*` sprites are PNG-overridable** from `assets/sprites/<name>.png`
  like all other sprites; the baker reads them through the Renderer's env
  pixel store, so authored art and procedural fallbacks both bake.

## Data conventions

- **Stages are auto-discovered** from `assets/data/stages/*.json`, ordered by
  the first number in the filename (`stage2` before `stage10`); the game
  reaches Victory after the last one. `WWII_START_STAGE` is 1-based.
- **New bosses go at the END of `bosses.json`** — tests reference indices.
- **Kill-difficulty budget**: each boss's total HP (hull + components) is
  ~1.31–1.37× the previous boss's total, and `test_data.cpp` pins the exact
  number plus the band. Chain so far: destroyer 194 → carrier 252 →
  fortress 338 → cruiser 448 → airfield 596 → drydock 800 → battleship 1080
  → sky fortress 1450.
- **`EnemyDef.formationBonus`** (enemies.json `"formationBonus"`): extra score
  for wiping out a WHOLE formation of that enemy type (0 = none). Shipped
  values: fighter_light 50, interceptor 100, fighter_carrier 150. The sim pays
  it in `updateFormations` when the last member dies, on top of the generic
  +300 FormationCleared bonus, and only if the player destroyed every member
  (a despawning/escaping member clears `FormationInstance::lastDeathValid`;
  boss-ram kills also void it). The `SimEvent::Type::FormationBonus` event
  carries the kill position, which `Game` forwards as
  `GameEvent::Type::ScorePopup`; `Application::scorePops_` renders "+N"
  (scale 1.125) in gold (native-res text overlay, so it is crisp at any window
  scale) at the last-kill spot, holding 2 s then fading over 0.5 s on the wall
  clock.
- `test_data.cpp` pins per-stage boss identity/composition/HP/phases. Any
  data change must update the pins deliberately, never by accident.
- Boss JSON: `arenaOcean: true` = boss carries its own ground and the world
  renders open sea during the fight (fortress/airfield style set pieces).
  `sailSpeed > 0` = mobile boss (drydock): anchored until its last
  destructible mount dies, then it maneuvers sideways at that speed,
  bouncing inside `hullWidth/2 + 6` margins (`BossView.sailing/sailDir`
  drive the wake). Ship sorties (`sortieEnemy` is a `ship: true` enemy)
  splash on launch.
  Top-level `boss` + `bossTime` select the stage boss; event-level `"boss"`
  is broken, top-level stage `hpMul` is ignored.
  `hullSpriteOpen` + `openAtFraction` = multi-stage hull (sky fortress):
  once remaining **mount** hp falls to that fraction of the boss total the
  hull entity's `sprite` swaps to the open variant for good — the renderer
  resolves `_dmg/_wreck/_flash` against the new base automatically. Register
  the full variant set for the open name. Note phase `hpFraction` and
  `openAtFraction` both key on mount hp / (hull + mounts), hull hp excluded.
  Component `"aimAtPlayer": true` = predictive turret: its `Entity.angle`
  tracks the player (with lead for shell flight time, deterministic) and the
  renderer rotates the sprite about its centre — barrel points **screen-down**
  at angle 0, so draw such turret art symmetric around that pose.
- Component `"weapon": ""` = destructible structure that never fires
  (hangars). Weapons resolved by name: unknown name ⇒ never fires.
- Terrain segments are keyed by **world Y** (`worldY ≈ t × scrollSpeed`);
  the arena terrain must cover the scroll depth at `bossTime` (use
  `toY: 99999` for the arena tail). Boss x is 192: airfield runway lanes are
  tile columns 5–6 = screen x 160..224; align hull-sprite runways to that.
- **A shore band that touches Ocean must have Island/Jungle on its land
  side.** The EnvironmentBaker only composes those two kinds, so only they
  get the baked curved waterline + foam; a band bordering Fortress/Airfield
  falls back to the legacy 32 px `tile_shore_in`/`tile_sand` rows in
  `renderTerrain` — a hard straight line with a visible tile lattice (the
  old stage-2/3/4 coasts). Keep a beachhead strip of jungle/island between
  the shore band and fortress/airfield ground (stage 2 jungle 1340..1560,
  stage 3 jungle 3600..3940, stage 4 jungle 2600..2950). The exit wedges
  were placed so the coast's seaward edge also lands mistimed coastal
  events that the spawn gate used to discard (stage 3's 3-gun AA battery
  at t=60..62, stage 4's tank/bunker at t=38/41): spawn-line worldY is
  `scrollSpeed*t + 542`, and the sea-facing beach margin is `kGroundMargin`
  (48 px) — size the band so event rows sit inside both.
- Remaining known mistimed events (silently dropped by the spawn gate,
  follow-up data pass): stage 3 boat_patrol t=15 / destroyer t=35 /
  boat_patrol t=48 over land, bunker+tank t=76/77 over sea; stage 4
  boat_patrol t=15 / destroyer t=30 over land, aa_turrets t=52..54 and
  tank/aa t=95/98 over sea.
- Stage JSON may carry `"landmarks": [{ "kind", "x", "y" }]` — intentional
  scenery set pieces (`farmstead` | `hamlet` | `depot`) baked by the
  environment baker at fixed world Y (same coords as terrain segments).
  They are stamped before the random set-piece scatter, which is suppressed
  within 88 px of any landmark; purely decorative, silently skipped when the
  spot is not on composed land.
- **Airfield structures are silent shootable ground targets**: `parked_plane`
  (44×40, hp 2), `hangar` (56×34, hp 12) and `control_tower` (36×38, hp 16)
  at the END of `enemies.json` (indices 11-13; tests reference earlier
  indices). `weapon: ""` => never fires. They are placed by stage events
  inside each airfield segment (stage2 5200..5900, stage4 1770..2600,
  stage7 5980+): a trigger t puts the spawn line at worldY `scrollSpeed*t+542`
  (or `+552` for y:-40 events), and side lanes x≈90/290 keep the apron clear
  of the runway columns 5-6.
- Scroll freezes while a boss is engaged (`setScrollFrozen`). Ground units
  are held/dropped when they'd spawn on the wrong surface
  (`groundSpawnMismatch`), and all terrain-borne spawns are dropped during
  an `arenaOcean` fight (`seaArenaActive`). Enemy **ships that overlap an
  engaged boss's hull box are rammed under** (killed, no score) unless they
  spawned inside it (a boss's own well-boats pass through) — escorts should
  spawn in side lanes clear of the hull box (see stage 9's edge columns).
  Post-`bossTime` events DO fire
  during the boss window — use them for in-fight bomber/elite waves.

## Difficulty scaling (v1.1.0)

Four tiers — `Difficulty::Easy/Normal/Hard/Ace` (numeric values persist in
`settings.json`; NEVER renumber, only append). The modifier table lives in
`Game::modsFor()` (src/game/Game.cpp) and is pinned value-for-value by
`tests/test_difficulty.cpp`: Easy/Normal keep the shipped tuning; Hard took
a +33% firing-frequency step (`rateMul 0.72/1.33`), Ace a second one
(`0.72/1.33²`) plus hp 1.40/1.55, movement 1.20/1.30 and the NEW
`DifficultyMods` fields: `shotSpeedMul` (enemy projectile speed, applied
once in `spawnShot`, team-gated), `bossPressureMul` (boss sortie and
phase-extra-weapon intervals; sortie launches scale with it) and
`lifeDropMul` (extra-life drop weight in `pickEligiblePowerup`; 0.5 on
Hard/Ace, halving the far-too-frequent 1UPs there), plus the 1UP gate
`lifeMinStageIndex` / `lifeMinScore` (Hard/Ace: no 1UPs until stage index
3 / level 4 and a cumulative 100,000 points — `score_` is the run total
because `Game::finishStage` carries it via `setScore()`; Easy/Normal
0/0 = ungated). Easy/Normal stay 1.0 on all three so those tiers are
bit-identical to v1.0.x.

- **Apply every modifier exactly once.** `spawnEnemy`'s hpMul/rateMul/
  evSpeedMul parameters are EVENT-level (stage-script) factors; the
  difficulty mods are folded in inside `spawnEnemy` itself. Call sites pass
  plain event values (the boss sortie launch passes 1.0 — v1.0.x passed
  `mods_.speedMul` into a parameter that was silently ignored; making it
  live without fixing the call would double-scale sortie movement).
  `formationLeadState` gets the same event×difficulty product for anchors.
- `speedMul` also scales the world scroll (`director_.setScrollMul`) —
  that is the ONE scroll clock (terrain and ground units can never diverge;
  test_ground_scroll now pins all four tiers of the real ladder).
- Settings: `difficultyFromInt()` (src/game/Game.cpp) validates persisted
  ints (invalid -> Normal); the Options menu clamps with `kDifficultyCount`.
  Headless runs force a tier with `WWII_DIFFICULTY=<0..3>` (app layer,
  applied after loadSettings; the `[smoke] difficulty=` log line confirms,
  and `[smoke] t=.. state=.. stage=..` lines trace every state transition
  for campaign validation).
- The old `addScore(200)` maxed-weapon-upgrade bonus is GONE (see below) —
  do not resurrect score-only pickups.

## Power-up eligibility (v1.1.0)

One gate decides whether a pickup may spawn:
`Simulation::canBenefitFromPowerup(kind)` (spawn-time: counts uncollected
copies of the same limited item on screen against the cap) and the private
`powerupUsefulNow` (collection revalidation, ignores pending copies).
Rules: bomb < `tuning::kBombCap` (pending bombs included); repair < maxHp
(pending repairs); generic upgrade < `weaponClassMaxLevel(equipped)`
(pending upgrades AND pending copies of the equipped class count); class
pickups (spread/cannon/rocket) are eligible as a switch, upgrade the
equipped class while below its cap, never beyond; 1UPs are always eligible
(lives stay uncapped — do NOT add a cap here) except the Hard/Ace
stage/score gate in `powerupUsefulNow` (see "Difficulty scaling"). Weights stay in
`kDropTable` (Simulation.cpp) — the shipped relative weights, re-normalised
over eligible candidates by `pickEligiblePowerup(mask)` (which rolls the
RNG once, and not at all when nothing is eligible). The 1UP weight alone
is difficulty-scaled by `mods_.lifeDropMul` (0.5 on Hard/Ace — see
"Difficulty scaling"), so `pickEligiblePowerup` rolls on a float total. Every spawn path runs
the gate: random table, `forceDrop`, `dropKind WeaponSpecific`, formation
wipes (weapon-or-bomb mask first, then the general table), boss `defeatDrop`
(`selectRewardPowerup` preserves the reward category first — never a
blanket 1UP substitution). A pickup that went redundant mid-flight is
skipped at collection (no kill, no +50 score, no event): it drifts on and
expires; do NOT transform or delete visible pickups. Test hooks:
`debugSetPlayerState` / `debugSpawnPowerup`.

## Help screen

`renderHelp()` / `renderHelpCatalog()` in `Application.cpp`; pages defined
by `kHelpPages` (sprite catalog rows: icon fit-box + one-line description),
page count by `Game::kHelpPages`. **Add new bosses/sprites to the catalog
pages when you create them.** Page order: 1 aircraft, 2 sea/ground,
3 airfield targets, 4+ flagship catalogs. Flagship catalogs hold at most
5 rows per page (56×56 icons, 56 px rows); descriptions start at the page's
`textX` — keep them ≤ 36 chars at the boss pages' textX 88. The stroke font
is ASCII-only (no `&`, no em-dashes); at scale 1 budget ≈7 px/char and test
screenshots for overflow.

## Art direction

Top-down / slight 3/4 arcade perspective. Target is a **polished modern 2D
shooter** look — explicitly NOT chunky retro pixel art, and never fix visual
problems with blur or generic smoothing filters. Concretely:

- Smooth curves and clean silhouettes; soft anti-aliased edges (`softDisc`)
  instead of hard blocky grids; richer multi-tone shading and clear material
  separation (vegetation vs sand vs wet sand vs rock vs concrete vs metal vs
  wood vs water), with one consistent light direction (sun from the
  **top-left**; shadows cast to the bottom-right).
- Genuinely higher-fidelity shapes and detail — do not upscale or blur the
  low-res sprites, and do not preserve blockiness for nostalgia.
- Stylized, not photorealistic; **gameplay readability is absolute**:
  turrets, guns, bullets, weak points and navigable space must stay obvious.
  Boss threats are bright metal on bright pads; scenery stays low-contrast
  and must never grow over gun pads or emplacements (see `nearPad`,
  `inVegBand`).
- Natural forms for environments: organic (harmonically warped, but
  deterministic and baked) coastlines, irregular vegetation clusters with
  several species/sizes instead of uniform rings/checkerboards, layered
  shoreline transitions (deep water → reef shallows → foam → wet sand →
  beach → vegetation).
- Reduce visible repetition via multiple variants and deterministic hash
  masks (never simulation-affecting randomness).
- Everything bakes into the existing sprites — no per-frame decorative
  entities or transparent overlay stacks.

## Content roadmap

**All ten levels shipped.** Stage 10 THE SKY FORTRESS closes the design
sheet with SKY FORTRESS OMEGA: a multi-stage flying fortress whose bomb-bay
doors blow open at 30% mount hp (hull sprite swap to `boss_fortress2_open`,
bombs raining via `b_bombs`) and which grinds through four escalating
phases; five predictive turrets, four AA gondolas, a command spire and
two destructible (silent) bay doors. Continuous escort waves through the
boss window; Victory follows the last stage. Level 9 TRUK LAGOON (SUPER
BATTLESHIP, Yamato-class at anchor) is documented in `test_data.cpp` pins.
The boss-index-1 "SKY FORTRESS GX-7" remains as an early-stage set piece;
the finale is a distinct boss (index 9).

**v1.1.0 — difficulty & power-up release**: Hard re-balanced (+33% enemy
firing frequency and harder still), the new ACE tier appended (+33% again,
≈ +77% over the original Hard), and every power-up drop routed through the
central eligibility gate. Tuning lives in `Game::modsFor()` /
`kDropTable`; rules in "Difficulty scaling" and "Power-up eligibility"
above. Human playtest pass on the new tiers still pending (automated
validation pins the numbers, not the feel).

## Gotchas

- **Linux packaging traps** (all cost a debug cycle; the scripts encode the
  fixes): inside `install(SCRIPT)`, CMake **auto-prefixes `ENV{DESTDIR}` onto
  `file(INSTALL)` destinations** — prepend it yourself and you get a doubled
  tree (the reason `BundleSDLUnix.cmake` just uses `CMAKE_INSTALL_PREFIX`);
  CPack's TGZ/ZIP generators **already wrap** the archive in
  `CPACK_PACKAGE_FILE_NAME`, so `CPACK_PACKAGING_INSTALL_PREFIX` must stay
  `/` (or you get `name/name/bin/...`); TGZ/ZIP **ignore
  `CPACK_RESOURCE_FILE_README/LICENSE`** (installer-only), which is why the
  archive-root README + SDL license travel via a staged `pkgroot/` dir in
  `CPACK_INSTALLED_DIRECTORIES`; and `cmake --install` has no `--destdir`
  flag — pass `DESTDIR=` in the environment. Never hand it that way with
  `execute_process(... ENVIRONMENT ...)`: that keyword only exists since
  CMake **4.4**, and older versions pass it through to the child as a literal
  argument (the first Linux CI run died exactly there — noble ships 3.28).
  Use `cmake -E env VAR=... cmd` for every environment handoff in scripts
  that must run on the supported 3.20+ range (what `MakeAppImage.cmake`
  does). Also: script mode (`cmake -P`) does not read the build cache, so
  the `appimage` target forwards `-DAPPIMAGETOOL=` explicitly.

- **AppImage packaging metadata**: the install tree carries AppStream
  metainfo (`packaging/io.github.anti_matter.pacific_squadron.appdata.xml.in`,
  configured from `PROJECT_VERSION` — the component id is reverse-DNS and the
  file must keep the `<id>.appdata.xml` naming) plus a root `LICENSE` (MIT,
  installed to `share/licenses/`). `MakeAppImage.cmake` validates the
  metainfo with `appstreamcli validate --no-net` itself and passes `-n` to
  appimagetool: the tool's own check probes the repo URLs ONLINE and treats
  warnings as fatal, so an unpublished repo or sandboxed CI would otherwise
  fail the pack. The `VERSION` env makes appimagetool stamp
  `X-AppImage-Version` into the root desktop file; update info
  (`-DAPPIMAGE_UPDATE_INFO`, default `gh-releases-zsync` against this repo —
  empty disables) is embedded in the runtime's `.upd_info` ELF section (not
  `.updinfo`) and yields a `.zsync` beside the AppImage when `zsyncmake`
  exists — upload both together for updates to work.
- **Never verify text/splash visuals with `SDL_VIDEODRIVER=dummy`.** The
  native-resolution stroke font is baked at `scale × window-scale` pixels; the
  dummy driver settles on a ~1.08 canvas scale, where the ~1 px pen strokes
  merge and every glyph reads as a solid blob (pre-existing, not a regression).
  Use `SDL_VIDEODRIVER=cocoa` for macOS screenshots — at Retina 3x the glyphs
  are crisp. `WWII_SMOKE_SPLASH_SHOT=<path>` grabs the finished splash (prompt
  visible); the procedural fallback splash needs `splash.png` absent from the
  resolved `assets/` dir, so copy the `.app` to a temp dir and delete it there
  (a cwd `assets/` shadows the bundle's).
- **`Renderer::text`/`textWidth` take a `float` scale** — fractional sizes
  (the splash version line uses 0.8) rasterize crisply because the atlas is
  baked per physical pixel size; never "fix" small text by pre-scaling a
  bitmap.
- **macOS asset resolution**: inside a `.app`, `SDL_GetBasePath()` is
  `Contents/Resources/`, *not* `Contents/MacOS/`, and a Finder/`open` launch
  starts with cwd `/` — so `cwd/assets` never hits. `Application::init()`
  probes `Resources/assets` (where `cmake/CopyAssets.cmake` puts them) plus
  the legacy `MacOS/assets` and the installed `share/` layout. If you move the
  asset copy, update both. `CopyAssets.cmake` exists because
  `cmake -E copy_directory` cannot exclude the multi-MB dev-only artwork in
  `assets/` (icon master, reference sheets); it copies only `data/`, `icons/`,
  optional `sprites/`+`tiles/` overrides and `splash.png`.
- **Empty asset tree used to boot silently**: `GameData::loadAll` reports
  success when it finds zero files, which produced a playable-looking game
  with no enemies, no firing and no splash art. `Application::init()` now
  aborts (log + message box, skipped for `WWII_SMOKE`/dummy-video) if stages,
  enemies or weapons come back empty.
- **The `.app` is self-contained (SDL3 embedded)**:
  `cmake/BundleSDL.cmake` copies the SDL3 dylib into `Contents/Frameworks`,
  rewrites the install name and the executable's reference to `@rpath`, deletes
  the absolute Homebrew rpath CMake leaves behind (otherwise a broken bundle
  silently resolves SDL on the build machine and only fails on other Macs),
  copies SDL's zlib license to `Resources/LICENSE.SDL3.txt`, and re-signs
  inside-out ad-hoc — arm64 refuses to load a binary whose load commands were
  edited after signing. Runs on any POST_BUILD (idempotent) and handles both a
  bare `libSDL3*.dylib` and `SDL3.framework`. The license it ships comes from
  the vendored `licenses/LICENSE.SDL3.txt` — do *not* grab the `LICENSE.txt`
  next to a Homebrew SDL3, that is Homebrew's own BSD-2 formula license. Opt out
  with `-DPACIFIC_SQUADRON_BUNDLE_SDL=OFF`. Two traps:
  `$<TARGET_FILE:SDL3::SDL3>` is a *symlink* under Homebrew and `file(COPY)`
  preserves symlinks, so resolve with `REALPATH` first; and signing is ad-hoc,
  so Gatekeeper still blocks a downloaded copy (distributing would need a
  Developer ID and notarization). Verify self-containment with
  `DYLD_PRINT_LIBRARIES=1 <exe> 2>&1 | grep libSDL3` — it must print a path
  inside the bundle.

- **Boss-ship wakes animate at runtime**: the seagoing boss hulls
  (battleship/yamato/cruiser/destroyer/carrier) bake only foam hugging the
  plating; the bow-wave V and stern trail are drawn per-frame by
  `Application::renderShipWake()` (presentation-only, wall-clock time like
  the glint), using the small `wake_dot` sprite. Geometry (bow/stern offsets
  from the sprite centre, half-beam) is hard-coded per ship family there —
  update it if a hull canvas resizes.
- The **BOMB** special (Shift/Ctrl, `p.bombs` charges) wipes on-screen enemies
  and enemy fire and takes 20% of max HP off every living boss part (hull only
  once armor is stripped — same gate as bullets). During the AIRFIELD COMMAND
  fight each detonation also leaves a persistent crater decal (`bomb_crater`,
  presentation-only in `Application.cpp`, driven by the charge-count watcher).

- `Hi::bake()` treats sub-pixel alpha as **coverage** (any nonzero fill
  counts solid, near-solid snaps to 255) — never encode translucency in
  `Hi` fills; generate soft/translucent sprites straight into `PixelBuf`.
- Git: commit to `main` and push only after the user approves that change.
- The stage clock resets per level; anything time-based in presentation must
  handle that (the glint drift uses the wall clock for exactly this reason).
  Same for the screen-flash decay (`flashT_`/`armorFlashT_` in `renderWorld`):
  the sim clock **freezes entirely** during StageComplete/StageIntro, so
  sim-clock decay froze the boss's last detonation flash as a gray veil over
  the next stage's intro — decay them on `SDL_GetTicks` instead.
- `fillRect`/`hline`/`vline` are integer; `softDisc`/`fillEllipse` float.
- Keep both GCC and Clang warning-free (warnings are treated as work).
