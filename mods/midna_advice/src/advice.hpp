#pragma once

// Advice files: parsing, matching against the game state, and splitting text into message pages.
// No game headers here, so this part can be tested on its own. Format: see res/advice/*.txt.

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace advice {

struct Condition {
    enum class Kind { Switch, Flag, YAbove, YBelow, HasItem, GotItem, Swarmed, Wolf, Senses, FairyMissed, FairyHealed, FairyHere, Bottle,
        EmptyBottle, Layer, RallyWon, Alive };
    Kind kind;
    bool negate = false;
    int value = 0;  // switch number, flag value (save bit), height, item number, or room layer
    // Alive: the actor's stage-file name (e.g. "E_ws"), and optionally the spot it started from
    std::string name;
    bool near = false;
    int x = 0;
    int z = 0;
};

struct Block {
    std::string stage;  // "*" = any stage
    int room = -1;      // -1 = any room
    bool loop = false;  // asking past the last level goes back to level 1 (otherwise the last level repeats)
    std::vector<Condition> conditions;
    // levels[level][paragraph]: asking again in the same block moves to the next level
    std::vector<std::vector<std::string>> levels;
    std::string source;  // "file:line", for logs
};

struct GameState {
    std::string stage;
    int room = -1;
    float y = 0.0f;
    std::function<bool(int)> is_switch;
    std::function<bool(uint16_t)> is_flag;
    std::function<bool(uint8_t)> has_item;  // owns it now
    std::function<bool(uint8_t)> got_item;  // has ever obtained it
    bool swarmed = false;  // ghost rats were clinging to Link a moment ago
    bool wolf = false;     // Link is a wolf
    bool senses = false;   // the wolf's senses are on
    bool fairy_missed = false;  // a fairy got away without being bottled a moment ago
    bool fairy_healed = false;  // a fairy healed Link (instead of being bottled) a moment ago
    bool fairy_here = false;    // a fairy is flying around in this room right now
    bool bottle = false;        // Link has at least one bottle
    bool empty_bottle = false;  // ... and at least one is empty
    int layer = -1;             // the room layer the game loaded (dComIfG_play_c::getLayerNo)
    bool rally_won = false;     // puppet Zelda took a returned ball this fight, and Midna hasn't remarked on it yet
    std::function<bool(const Condition&)> alive;  // an actor matching an Alive condition is in Link's room
};

// How close (in game units, along the ground) an actor's starting spot must be to an alive:NAME@X,Z position.
constexpr float kNearRadius = 1500.0f;

// Parses one advice file and appends its blocks. Problems are appended to `errors` as "file:line: message".
void parse(std::string_view text, const std::string& file, std::vector<Block>& out,
    std::vector<std::string>& errors);

// First block whose stage, room and conditions all match, or nullptr.
const Block* match(const std::vector<Block>& blocks, const GameState& state);

// Splits paragraphs into pages of at most `lines` lines of `width` characters.
// Each paragraph starts a new page. "{PLAYER}" is kept as is and counted as 8 characters.
std::vector<std::string> paginate(
    const std::vector<std::string>& paragraphs, size_t width = 34, size_t lines = 4);

// Names for logs: the label an advice file would use for this story flag or item, or nullptr.
const char* flag_name(uint16_t value);
const char* item_name(uint8_t value);

}  // namespace advice
