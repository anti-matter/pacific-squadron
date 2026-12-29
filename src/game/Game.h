#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "game/GameData.h"
#include "game/Simulation.h"

namespace ww {

// All game-state transitions live here (title/menu/playing/...). Classes
// outside Game never trigger state changes themselves; they raise SimEvents
// and Game reacts.
enum class GameState : std::uint8_t {
    Title,
    Options,
    HighScores,
    Help,
    EnterInitials,
    StageIntro,
    Playing,
    Paused,
    StageComplete,
    GameOver,
    Victory,
};

struct GameInput {
    // Movement axis from the input layer, -1..1.
    float moveX = 0.0f;
    float moveY = 0.0f;
    bool fire = false;
    bool special = false;
    // Menu / system actions (edge-detected inside Game).
    bool up = false;
    bool down = false;
    bool left = false;
    bool right = false;
    bool confirm = false;
    bool back = false;
    bool pause = false;
    bool debugToggle = false;
};

struct GameEvent {
    enum class Type : std::uint8_t {
        Sound,           // presentation sound by name
        ScorePopup,      // floating score award at pos (value = points)
        SaveHighScores,  // persist the table now
        SaveSettings,
        Quit,            // leave the application (main menu QUIT)
    };
    Type type;
    std::string name;
    Vec2 pos{};  // world origin of the event (Sound events pan by x)
    int value = 0;
};

// Difficulty tiers. The numeric values are persisted in settings.json and
// must never be renumbered; Ace was appended in v1.1.0.
enum class Difficulty : std::uint8_t { Easy = 0, Normal = 1, Hard = 2, Ace = 3 };

// Number of difficulty tiers (settings values outside [0, kDifficultyCount)
// are invalid).
inline constexpr int kDifficultyCount = 4;

// Convert a persisted/entered integer to a Difficulty. Anything outside the
// defined range (corrupt settings file, newer save read by an older build)
// falls back to Normal instead of indexing out of bounds.
Difficulty difficultyFromInt(int v);

// Display name for a tier (upper-case, ASCII-only for the stroke font).
const char* difficultyName(Difficulty d);

// One high-score row: classic 3-letter arcade initials.
struct HighScoreEntry {
    std::string initials = "---";
    int score = 0;
};

struct Settings {
    float masterVolume = 0.8f;
    float musicVolume = 0.6f;
    float sfxVolume = 0.9f;
    bool fullscreen = false;
    Difficulty difficulty = Difficulty::Normal;
};

class Game {
public:
    explicit Game(const GameData& data);

    void update(float dt);
    void submitInput(const GameInput& in);

    GameState state() const { return state_; }
    Simulation& sim() { return sim_; }
    const Simulation& sim() const { return sim_; }
    const GameData& data() const { return data_; }

    int score() const { return score_; }
    int highScore() const;
    const std::vector<HighScoreEntry>& highScores() const { return highScores_; }
    void loadHighScores(std::vector<HighScoreEntry> scores);
    // Insert a finished run into the table (sorted, top 8) and request a
    // save. Used by the initials-entry flow.
    void submitHighScore(const std::string& initials, int score);
    // True if `score` would enter the table.
    bool scoreQualifies(int score) const;

    // EnterInitials state: text-entry of 3 letters (fed by the app layer).
    void onTextInput(char c);            // 'A'..'Z' fills next slot
    void onInitialsBackspace();          // delete last letter
    std::string initialsEntry() const;   // current entry, padded with A
    int initialsLength() const { return initialsLen_; }
    int pendingScore() const { return pendingScore_; }

    Settings& settings() { return settings_; }
    void loadSettings(Settings s) { settings_ = s; }

    bool debugOverlay = false;

    int menuSelection() const { return menuSel_; }
    // HELP screen paging: page 0 is the original help page; pages 1+
    // catalog the sprites. Left/right arrows move between pages.
    int helpPage() const { return helpPage_; }
    static constexpr int kHelpPages = 6;
    int stageIndex() const { return stageIndex_; }
    std::string stageName() const;
    float stateTimer() const { return stateTimer_; }

    bool popEvent(GameEvent& out);

    // Headless smoke-testing hook (used with WWII_SMOKE env).
    void debugStart() { startGame(); }
    // Start a normal playthrough at the given stage (0-based, clamped).
    // Test hook for WWII_START_STAGE.
    void debugStartAtStage(int idx);
    // Headless smoke capture: jump straight to a UI screen.
    void debugSetState(GameState s) { state_ = s; }
    // Smoke-harness paging into a specific HELP catalog page.
    void debugSetHelpPage(int p) { helpPage_ = p; }

    // Difficulty -> simulation modifiers. Public so tests can pin the
    // tuning ladder; the values are the single source of truth.
    static DifficultyMods modsFor(Difficulty d);

private:
    void enterState(GameState s);
    void startGame();
    void startStage();
    void finishStage();
    void gameOver();
    void processSimEvents();
    bool pressed(bool now, bool& prev);

    const GameData& data_;
    Simulation sim_;
    GameState state_ = GameState::Title;
    float stateTimer_ = 0.0f;
    int menuSel_ = 0;
    int helpPage_ = 0;
    int stageIndex_ = 0;
    int score_ = 0;
    std::vector<HighScoreEntry> highScores_;
    // EnterInitials bookkeeping.
    int pendingScore_ = 0;
    bool pendingWasVictory_ = false;
    char initials_[3] = {'A', 'A', 'A'};
    int initialsLen_ = 0;
    Settings settings_;

    GameInput input_{};
    GameInput prevInput_{};
    std::vector<GameEvent> events_;

    // Playing-state bookkeeping.
    float gameOverDelay_ = 0.0f;
    float stageCompleteDelay_ = 0.0f;
    bool bossDefeated_ = false;
};

}  // namespace ww
