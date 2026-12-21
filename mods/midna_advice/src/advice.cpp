#include "advice.hpp"

#include <charconv>
#include <cstring>
#include <sstream>

namespace advice {
namespace {

struct FlagName {
    const char* name;
    uint16_t value;
};

constexpr FlagName kFlags[] = {
#include "flag_table.inc"
};

constexpr FlagName kItems[] = {
#include "item_table.inc"
};

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
        s.remove_suffix(1);
    }
    return s;
}

bool parse_int(std::string_view s, int& out) {
    int base = 10;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s.remove_prefix(2);
        base = 16;
    }
    bool negative = !s.empty() && s[0] == '-';
    if (negative) {
        s.remove_prefix(1);
    }
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), out, base);
    if (ec != std::errc{} || end != s.data() + s.size()) {
        return false;
    }
    if (negative) {
        out = -out;
    }
    return true;
}

bool parse_condition(std::string_view word, Condition& out) {
    out.negate = word.front() == '!';
    if (out.negate) {
        word.remove_prefix(1);
    }
    if (word.starts_with("sw:")) {
        out.kind = Condition::Kind::Switch;
        return parse_int(word.substr(3), out.value) && out.value >= 0 && out.value < 0xFF;
    }
    if (word.starts_with("flag:")) {
        out.kind = Condition::Kind::Flag;
        const auto name = word.substr(5);
        for (const auto& flag : kFlags) {
            if (name == flag.name) {
                out.value = flag.value;
                return true;
            }
        }
        return parse_int(name, out.value);
    }
    if (word.starts_with("has:") || word.starts_with("got:")) {
        out.kind = word[0] == 'h' ? Condition::Kind::HasItem : Condition::Kind::GotItem;
        const auto name = word.substr(4);
        for (const auto& item : kItems) {
            if (name == item.name) {
                out.value = item.value;
                return true;
            }
        }
        return parse_int(name, out.value) && out.value >= 0 && out.value <= 0xFF;
    }
    if (word == "swarmed" || word == "wolf" || word == "senses") {
        out.kind = word == "swarmed" ? Condition::Kind::Swarmed
            : word == "wolf"         ? Condition::Kind::Wolf
                                     : Condition::Kind::Senses;
        return true;
    }
    if (word == "fairy_missed" || word == "fairy_healed" || word == "fairy_here" || word == "bottle" ||
        word == "empty_bottle") {
        out.kind = word == "fairy_missed" ? Condition::Kind::FairyMissed
            : word == "fairy_healed"      ? Condition::Kind::FairyHealed
            : word == "fairy_here"        ? Condition::Kind::FairyHere
            : word == "bottle"            ? Condition::Kind::Bottle
                                          : Condition::Kind::EmptyBottle;
        return true;
    }
    if (word == "rally_won") {
        out.kind = Condition::Kind::RallyWon;
        return true;
    }
    if (word.starts_with("alive:")) {
        // alive:E_ws, or alive:E_ws@X,Z for only the ones that started near (X, Z)
        out.kind = Condition::Kind::Alive;
        auto name = word.substr(6);
        const size_t at = name.find('@');
        if (at != std::string_view::npos) {
            const auto spot = name.substr(at + 1);
            const size_t comma = spot.find(',');
            if (comma == std::string_view::npos || !parse_int(spot.substr(0, comma), out.x) ||
                !parse_int(spot.substr(comma + 1), out.z)) {
                return false;
            }
            out.near = true;
            name = name.substr(0, at);
        }
        out.name = std::string(name);
        return !name.empty() && name.size() < 8;  // stage-file names are at most 7 characters
    }
    if (word.starts_with("layer:")) {
        out.kind = Condition::Kind::Layer;
        return parse_int(word.substr(6), out.value) && out.value >= 0 && out.value < 16;
    }
    if (word.starts_with("y>") || word.starts_with("y<")) {
        out.kind = word[1] == '>' ? Condition::Kind::YAbove : Condition::Kind::YBelow;
        return !out.negate && parse_int(word.substr(2), out.value);
    }
    return false;
}

}  // namespace

void parse(std::string_view text, const std::string& file, std::vector<Block>& out,
    std::vector<std::string>& errors) {
    Block* block = nullptr;
    std::string paragraph;
    int lineNo = 0;

    auto flushParagraph = [&] {
        if (block != nullptr && !paragraph.empty()) {
            block->levels.back().push_back(paragraph);
        }
        paragraph.clear();
    };

    while (!text.empty()) {
        const size_t eol = text.find('\n');
        std::string_view line = trim(text.substr(0, eol));
        text = eol == std::string_view::npos ? std::string_view{} : text.substr(eol + 1);
        ++lineNo;
        const std::string where = file + ":" + std::to_string(lineNo);

        if (line.starts_with('#')) {
            continue;
        }
        if (line.starts_with('[')) {
            flushParagraph();
            if (!line.ends_with(']')) {
                errors.push_back(where + ": header must end with ]");
                block = nullptr;
                continue;
            }
            std::istringstream words{std::string(line.substr(1, line.size() - 2))};
            Block next;
            next.source = where;
            next.levels.emplace_back();
            std::string room;
            if (!(words >> next.stage >> room)) {
                errors.push_back(where + ": header needs a stage and a room");
                block = nullptr;
                continue;
            }
            if (room != "*" && !parse_int(room, next.room)) {
                errors.push_back(where + ": bad room '" + room + "'");
                block = nullptr;
                continue;
            }
            bool ok = true;
            for (std::string word; words >> word;) {
                if (word == "loop") {
                    next.loop = true;
                    continue;
                }
                Condition condition{};
                if (!parse_condition(word, condition)) {
                    errors.push_back(where + ": unknown condition '" + word + "'");
                    ok = false;
                }
                next.conditions.push_back(condition);
            }
            if (!ok) {
                block = nullptr;
                continue;
            }
            out.push_back(std::move(next));
            block = &out.back();
            continue;
        }
        if (block == nullptr) {
            if (!line.empty() && out.empty()) {  // after a bad header its text is skipped quietly
                errors.push_back(where + ": text outside a [block]");
            }
            continue;
        }
        if (line == "---") {
            flushParagraph();
            block->levels.emplace_back();
            continue;
        }
        if (line.empty()) {
            flushParagraph();
            continue;
        }
        if (!paragraph.empty()) {
            paragraph += ' ';
        }
        paragraph += line;
    }
    flushParagraph();

    for (const auto& b : out) {
        for (const auto& level : b.levels) {
            if (level.empty()) {
                errors.push_back(b.source + ": block has an empty hint level");
                break;
            }
        }
    }
}

const Block* match(const std::vector<Block>& blocks, const GameState& state) {
    for (const auto& block : blocks) {
        if (block.stage != "*" && block.stage != state.stage) {
            continue;
        }
        if (block.room != -1 && block.room != state.room) {
            continue;
        }
        bool ok = true;
        for (const auto& c : block.conditions) {
            bool result = false;
            switch (c.kind) {
            case Condition::Kind::Switch:
                result = state.is_switch && state.is_switch(c.value);
                break;
            case Condition::Kind::Flag:
                result = state.is_flag && state.is_flag(static_cast<uint16_t>(c.value));
                break;
            case Condition::Kind::HasItem:
                result = state.has_item && state.has_item(static_cast<uint8_t>(c.value));
                break;
            case Condition::Kind::GotItem:
                result = state.got_item && state.got_item(static_cast<uint8_t>(c.value));
                break;
            case Condition::Kind::YAbove:
                result = state.y > static_cast<float>(c.value);
                break;
            case Condition::Kind::YBelow:
                result = state.y < static_cast<float>(c.value);
                break;
            case Condition::Kind::Swarmed:
                result = state.swarmed;
                break;
            case Condition::Kind::Wolf:
                result = state.wolf;
                break;
            case Condition::Kind::Senses:
                result = state.senses;
                break;
            case Condition::Kind::FairyMissed:
                result = state.fairy_missed;
                break;
            case Condition::Kind::FairyHealed:
                result = state.fairy_healed;
                break;
            case Condition::Kind::FairyHere:
                result = state.fairy_here;
                break;
            case Condition::Kind::Bottle:
                result = state.bottle;
                break;
            case Condition::Kind::EmptyBottle:
                result = state.empty_bottle;
                break;
            case Condition::Kind::Layer:
                result = state.layer == c.value;
                break;
            case Condition::Kind::RallyWon:
                result = state.rally_won;
                break;
            case Condition::Kind::Alive:
                result = state.alive && state.alive(c);
                break;
            }
            if (result == c.negate) {
                ok = false;
                break;
            }
        }
        if (ok) {
            return &block;
        }
    }
    return nullptr;
}

std::vector<std::string> paginate(
    const std::vector<std::string>& paragraphs, size_t width, size_t lines) {
    constexpr std::string_view kPlayer = "{PLAYER}";
    auto visibleLength = [&](std::string_view word) {
        size_t length = word.size();
        for (size_t at = word.find(kPlayer); at != std::string_view::npos;
             at = word.find(kPlayer, at + kPlayer.size()))
        {
            length = length - kPlayer.size() + 8;
        }
        return length;
    };

    std::vector<std::string> pages;
    for (const auto& paragraph : paragraphs) {
        std::string page;
        std::string line;
        size_t lineLength = 0;
        size_t lineCount = 0;

        auto endLine = [&] {
            if (!page.empty()) {
                page += '\n';
            }
            page += line;
            line.clear();
            lineLength = 0;
            if (++lineCount == lines) {
                pages.push_back(page);
                page.clear();
                lineCount = 0;
            }
        };

        std::istringstream words{paragraph};
        for (std::string word; words >> word;) {
            const size_t length = visibleLength(word);
            if (lineLength > 0 && lineLength + 1 + length > width) {
                endLine();
            }
            if (lineLength > 0) {
                line += ' ';
                ++lineLength;
            }
            line += word;
            lineLength += length;
        }
        if (lineLength > 0) {
            endLine();
        }
        if (!page.empty()) {
            pages.push_back(page);
        }
    }
    return pages;
}

const char* flag_name(uint16_t value) {
    for (const auto& flag : kFlags) {
        if (flag.value == value) {
            return flag.name;
        }
    }
    return nullptr;
}

const char* item_name(uint8_t value) {
    for (const auto& item : kItems) {
        if (item.value == value) {
            return item.name;
        }
    }
    return nullptr;
}

}  // namespace advice
