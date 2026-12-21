// Offline check for Midna's Advice files: parse errors, pages per hint level, paragraphs too long for one text
// box, and blocks that an earlier block always wins over. Build and run from the repo root inside vcvars64:
//   cl /nologo /std:c++20 /EHsc /O2 /Fe:build\check_advice.exe /Fo:build\ tools\check_advice.cpp mods\midna_advice\src\advice.cpp
//   build\check_advice.exe
// Pass advice files as arguments to check others; the default is the load order of kAdviceFiles in mod.cpp.

#include "../mods/midna_advice/src/advice.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>

namespace {

constexpr size_t kMaxPages = 8;  // kPageMessages in mod.cpp

const char* const kDefaultFiles[] = {
    "mods/midna_advice/res/advice/common.txt",
    "mods/midna_advice/res/advice/arbiters_grounds.txt",
    "mods/midna_advice/res/advice/castle_town_sewers.txt",
    "mods/midna_advice/res/advice/city_in_the_sky.txt",
    "mods/midna_advice/res/advice/forest_temple.txt",
    "mods/midna_advice/res/advice/goron_mines.txt",
    "mods/midna_advice/res/advice/hyrule_castle.txt",
    "mods/midna_advice/res/advice/lakebed_temple.txt",
    "mods/midna_advice/res/advice/palace_of_twilight.txt",
    "mods/midna_advice/res/advice/snowpeak_ruins.txt",
    "mods/midna_advice/res/advice/temple_of_time.txt",
    "mods/midna_advice/res/advice/fallback.txt",
};

bool same(const advice::Condition& a, const advice::Condition& b) {
    return a.kind == b.kind && a.negate == b.negate && a.value == b.value && a.name == b.name && a.near == b.near &&
        a.x == b.x && a.z == b.z;
}

// True if `earlier` matches whenever `later` does, so `later` can never be picked.
bool covers(const advice::Block& earlier, const advice::Block& later) {
    if (earlier.stage != "*" && earlier.stage != later.stage) return false;
    if (earlier.room != -1 && earlier.room != later.room) return false;
    for (const auto& c : earlier.conditions) {
        bool found = false;
        for (const auto& d : later.conditions) found = found || same(c, d);
        if (!found) return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) files.emplace_back(argv[i]);
    if (files.empty()) files.assign(std::begin(kDefaultFiles), std::end(kDefaultFiles));

    std::vector<advice::Block> blocks;
    std::vector<std::string> errors;
    for (const auto& path : files) {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            errors.push_back(path + ": cannot open");
            continue;
        }
        std::stringstream text;
        text << in.rdbuf();
        advice::parse(text.str(), path, blocks, errors);
    }

    int problems = static_cast<int>(errors.size());
    for (const auto& e : errors) std::printf("error: %s\n", e.c_str());

    size_t mostPages = 0;
    for (size_t j = 0; j < blocks.size(); ++j) {
        const auto& block = blocks[j];
        for (size_t level = 0; level < block.levels.size(); ++level) {
            const size_t pages = advice::paginate(block.levels[level]).size();
            mostPages = std::max(mostPages, pages);
            if (pages > kMaxPages) {
                std::printf("too long: %s level %zu has %zu pages (max %zu)\n", block.source.c_str(), level + 1,
                    pages, kMaxPages);
                ++problems;
            }
            // One paragraph, one text box: a paragraph that runs over gets split at a sentence by hand instead.
            for (const auto& paragraph : block.levels[level]) {
                if (advice::paginate({paragraph}).size() > 1) {
                    std::printf("box overflow: %s level %zu, a paragraph needs two boxes: \"%.40s...\"\n",
                        block.source.c_str(), level + 1, paragraph.c_str());
                    ++problems;
                }
            }
        }
        for (size_t i = 0; i < j; ++i) {
            if (covers(blocks[i], block)) {
                std::printf("unreachable: %s is always beaten by %s\n", block.source.c_str(),
                    blocks[i].source.c_str());
                ++problems;
                break;
            }
        }
    }

    std::printf("%zu files, %zu blocks, longest level %zu pages, %d problems\n", files.size(), blocks.size(),
        mostPages, problems);
    return problems == 0 ? 0 : 1;
}
