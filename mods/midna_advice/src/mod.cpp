// Midna's Advice: adds "Ask for advice" to Midna's menu. The advice comes from res/advice/*.txt and is picked by
// stage, room, switches, story flags and Link's height (see advice.hpp). Asking again in the same spot gives the
// next, more detailed hint level.
//
// With kDebugLog on it also logs every switch change and room change, the actors in each room (spawned, hit, gone),
// story flags and items obtained, to help find the switches for new advice.

#include <chrono>  // before the game headers, which break it

#include "mods/service.hpp"
#include "mods/svc/flow.hpp"
#include "mods/svc/log.hpp"
#include "mods/svc/resource.h"

// d_a_e_nz.h relies on these being included first
#include "m_Do/m_Do_ext.h"
#include "Z2AudioLib/Z2Creature.h"
#include "d/actor/d_a_e_nz.h"
#include "d/actor/d_a_player.h"
#include "d/d_com_inf_game.h"
#include "d/d_item.h"
#include "d/d_stage.h"

#include "advice.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

DEFINE_MOD();
IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(FlowService, svc_flow);
IMPORT_SERVICE(MessageService, svc_message);
IMPORT_SERVICE(ResourceService, svc_resource);

namespace {

// Advice files in res/, checked in this order. Add new dungeons here; fallback.txt must stay last.
constexpr std::array kAdviceFiles{
    "advice/common.txt",
    "advice/arbiters_grounds.txt",
    "advice/castle_town_sewers.txt",
    "advice/city_in_the_sky.txt",
    "advice/forest_temple.txt",
    "advice/goron_mines.txt",
    "advice/hyrule_castle.txt",
    "advice/lakebed_temple.txt",
    "advice/palace_of_twilight.txt",
    "advice/snowpeak_ruins.txt",
    "advice/temple_of_time.txt",
    "advice/fallback.txt",
};

// Development logging: every switch, room, actor, story flag and item change. Off in releases.
constexpr bool kDebugLog = false;

// Midna's menu flows live in message group 0.
constexpr uint16_t kGroup = 0;
constexpr uint16_t kMidnaSpeaker = 21;

// "Talk to Midna" choice edges in every version of Midna's menu (human/wolf, with/without Warp, before/after she
// can transform you): selection branches whose result jumps to the room's Midna flow.
constexpr std::array<uint16_t, 10> kTalkEdges{3, 17, 275, 281, 296, 303, 321, 326, 341, 348};
// Edges that skip the menu and jump straight to the room's Midna flow, because she has nothing else to offer yet
// (no warp, no transforming): 24 before the first portal warp (the prison), 33/26 human/wolf until Midna's Desperate
// Hour (the Forest Temple, Goron Mines and Lakebed), 9/8 the same after it until the Shadow Crystal, 37 swimming.
// Left alone: riding (11, 35, 300, 345) and 31, Midna dying during her Desperate Hour.
constexpr std::array<uint16_t, 6> kDirectTalkEdges{8, 9, 24, 26, 33, 37};
// A vanilla node that jumps to the room's Midna flow (event 9, param 0): "Talk" continues here.
constexpr uint16_t kTalkNode = 1;

// Advice pages are shown with vanilla Midna messages whose text we override while advice is playing.
// MessageService only lets mods override vanilla message IDs, not their own registered messages.
// These are Midna-styled group-0 messages no group-0 flow uses: {INF1 entry index, message ID} on the USA disc
// Outside advice the override passes through, so their vanilla text is untouched.
struct PageMessage {
    uint16_t entryIndex;
    uint16_t messageId;
};
constexpr std::array<PageMessage, 8> kPageMessages{{
    {1505, 2006}, {2318, 2116}, {2356, 2117}, {2464, 2139},
    {2586, 2020}, {2656, 2160}, {2855, 2211}, {2856, 2212},
}};
// Longest advice, in message pages.
constexpr size_t kMaxPages = kPageMessages.size();

constexpr std::array kAllLanguages{
    MESSAGE_LANGUAGE_ENGLISH, MESSAGE_LANGUAGE_GERMAN,  MESSAGE_LANGUAGE_FRENCH,
    MESSAGE_LANGUAGE_SPANISH, MESSAGE_LANGUAGE_ITALIAN, MESSAGE_LANGUAGE_JAPANESE,
};

constexpr mods::flow::MessageStyle kResponseStyle =
    mods::flow::MessageStyle{}.speaker(kMidnaSpeaker).box_kind(MESSAGE_BOX_MIDNA);
constexpr mods::flow::MessageStyle kPromptStyle =
    kResponseStyle.draw_type(MESSAGE_DRAW_INSTANT).talk_anim(31).face_anim(31);

std::vector<advice::Block> g_blocks;
size_t g_fallbackStart = 0;              // g_blocks from here on come from fallback.txt
std::vector<std::string> g_adviceStages;  // stages some advice file covers: only there is "Ask for advice" offered
const advice::Block* g_lastBlock = nullptr;
size_t g_level = 0;
std::vector<std::vector<uint8_t>> g_pageText;  // encoded text of the advice being shown
bool g_adviceActive = false;                    // page overrides only apply while this is set

mods::flow::Query g_moreQuery;
mods::flow::Query g_menuQuery;
mods::flow::Event g_prepareEvent;
mods::flow::Graph g_graph;
std::vector<mods::flow::RegisteredMessage> g_messages;
std::vector<mods::flow::MessageOverride> g_overrides;

// Switch watcher state
std::string g_watchStage;
int g_watchRoom = -1;

// Ghost rat watcher. A rat clinging to Link is in action 3 (ACTION_STICK, an enum local to d_a_e_nz.cpp).
// Midna's panic flag is cleared every frame by her own update, so counting the rats is the reliable signal.
constexpr s16 kRatStick = 3;
constexpr auto kSwarmMemory = std::chrono::seconds(10);  // "swarmed" stays true this long after the last rat
std::chrono::steady_clock::time_point g_lastSwarm{};
bool g_swarmSeen = false;
int g_stuckRats = 0;
std::array<bool, 0xF0> g_watchSwitches{};

// Fairy watcher. A fairy (Obj_Yousei) deletes itself when it's caught in a bottle, when its timer runs out, or after
// healing Link (it only heals when he isn't at full health). One that vanished in the room Link is in without a bottle
// gaining a fairy within kFairyCatchWindow "healed" him if his life went up around then, otherwise it was "missed".
// Fairies let out of a bottle (the count of bottled fairies drops) are ignored for a while.
constexpr auto kFairyCatchWindow = std::chrono::seconds(3);
constexpr auto kFairyMissMemory = std::chrono::seconds(60);  // "fairy_missed" stays true this long, or until used
constexpr auto kFairyReleaseIgnore = std::chrono::seconds(30);
std::string g_fairyStage;
int g_fairyRoom = -1;
int g_fairyCount = 0;
int g_fairyBottles = 0;
bool g_fairyPending = false;
std::chrono::steady_clock::time_point g_fairyGoneAt{};
std::chrono::steady_clock::time_point g_fairyReleasedAt{};
bool g_fairyReleased = false;
bool g_fairyMissSeen = false;
std::chrono::steady_clock::time_point g_lastFairyMiss{};
bool g_fairyHealSeen = false;
std::chrono::steady_clock::time_point g_lastFairyHeal{};
u16 g_life = 0;
bool g_lifeRose = false;
std::chrono::steady_clock::time_point g_lifeRoseAt{};
constexpr auto kFairyHealWindow = std::chrono::seconds(8);  // life went up this recently = the fairy healed him

// Puppet Zelda watcher (E_HZELDA, Hyrule Castle throne room layer 0). She starts with health 3, and the only thing that
// lowers it is a ball Link batted back reaching her (d_a_e_hzelda.cpp, e_hzelda_attack_c). So health below 3 means he
// won a rally. Midna remarks on it once per fight: a fresh fight (health 3 again, or no puppet) resets the remark.
constexpr s16 kPuppetFullHealth = 3;
s16 g_puppetHealth = -1;  // -1 = no puppet Zelda loaded
bool g_rallyRemarked = false;

// Actor watcher: the actors in Link's room, for alive:NAME. With kDebugLog it waits for the room to finish
// loading, logs what's there, then logs each actor that appears, gets hurt or goes away.
constexpr auto kCensusDelay = std::chrono::seconds(2);
struct SeenActor {
    fpc_ProcID id;
    s16 proc;
    s8 argument;
    u8 group;
    s16 health;
    cXyz home;
    cXyz pos;
};
std::vector<SeenActor> g_actors;
std::string g_actorStage;
int g_actorRoom = -1;
bool g_censusDone = false;
std::chrono::steady_clock::time_point g_actorRoomAt{};

// Story flag and item watchers. Loading a save changes many at once: then only the count is logged.
constexpr int kBulkChanges = 16;
std::array<u8, 256> g_eventBits{};
bool g_eventsKnown = false;
std::array<bool, 256> g_firstItems{};
bool g_itemsKnown = false;

// ------------------------------------------------------------------------------------------------ game state

bool in_game() {
    return daPy_getPlayerActorClass() != nullptr && dComIfGp_roomControl_getStayNo() >= 0;
}

advice::GameState current_state() {
    advice::GameState state;
    state.stage = dComIfGp_getStartStageName();
    state.room = dComIfGp_roomControl_getStayNo();
    state.layer = dComIfG_play_c::getLayerNo(0);
    if (auto* player = daPy_getPlayerActorClass()) {
        state.y = player->current.pos.y;
    }
    const int room = state.room;
    state.is_switch = [room](int n) { return dComIfGs_isSwitch(n, room) != FALSE; };
    state.is_flag = [](uint16_t flag) { return dComIfGs_isEventBit(flag) != FALSE; };
    state.has_item = [](uint8_t item) { return checkItemGet(item, 0) != 0; };
    state.got_item = [](uint8_t item) { return dComIfGs_isItemFirstBit(item) != 0; };
    state.swarmed = g_swarmSeen && std::chrono::steady_clock::now() - g_lastSwarm < kSwarmMemory;
    state.wolf = daPy_py_c::checkNowWolf() != 0;
    state.senses = state.wolf && daPy_py_c::checkNowWolfEyeUp() != 0;
    state.fairy_missed = g_fairyMissSeen && std::chrono::steady_clock::now() - g_lastFairyMiss < kFairyMissMemory;
    state.fairy_healed = g_fairyHealSeen && std::chrono::steady_clock::now() - g_lastFairyHeal < kFairyMissMemory;
    state.fairy_here = g_fairyStage == state.stage && g_fairyRoom == state.room && g_fairyCount > 0;
    state.rally_won = g_puppetHealth >= 0 && g_puppetHealth < kPuppetFullHealth && !g_rallyRemarked;
    // g_actors is the watcher's list from the last frame: only Link's room, so it's stale only right after a move.
    const bool actorsHere = g_actorStage == state.stage && g_actorRoom == state.room;
    state.alive = [actorsHere](const advice::Condition& c) {
        const dStage_objectNameInf* info = dStage_searchName(c.name.c_str());
        if (!actorsHere || info == nullptr) {
            return false;
        }
        return std::any_of(g_actors.begin(), g_actors.end(), [&](const SeenActor& a) {
            if (a.proc != info->procname || (a.group == fopAc_ENEMY_e && a.health <= 0)) {
                return false;
            }
            const float dx = a.home.x - static_cast<float>(c.x);
            const float dz = a.home.z - static_cast<float>(c.z);
            return !c.near || dx * dx + dz * dz <= advice::kNearRadius * advice::kNearRadius;
        });
    };
    for (int slot = SLOT_11; slot <= SLOT_14; ++slot) {
        const u8 item = dComIfGs_getItem(slot, false);
        state.bottle = state.bottle || item != dItemNo_NONE_e;
        state.empty_bottle = state.empty_bottle || item == dItemNo_EMPTY_BOTTLE_e;
    }
    return state;
}

// ------------------------------------------------------------------------------------------------ advice

void load_advice() {
    g_blocks.clear();
    for (const char* path : kAdviceFiles) {
        if (std::string_view{path} == kAdviceFiles.back()) {
            g_fallbackStart = g_blocks.size();
        }
        ResourceBuffer buffer = RESOURCE_BUFFER_INIT;
        if (svc_resource->load(mod_ctx, path, &buffer) != MOD_OK) {
            mods::log::warn("advice file {} not found", path);
            continue;
        }
        std::vector<std::string> errors;
        const std::string_view text{static_cast<const char*>(buffer.data), buffer.size};
        advice::parse(text, path, g_blocks, errors);
        svc_resource->free(mod_ctx, &buffer);
        for (const auto& error : errors) {
            mods::log::warn("{}", error);
        }
    }
    for (const auto& block : g_blocks) {
        for (const auto& c : block.conditions) {
            if (c.kind == advice::Condition::Kind::Alive && dStage_searchName(c.name.c_str()) == nullptr) {
                mods::log::warn("{}: no actor is called '{}'", block.source, c.name);
            }
        }
    }
    g_adviceStages.clear();
    for (const auto& block : g_blocks) {
        if (block.stage != "*" && std::find(g_adviceStages.begin(), g_adviceStages.end(), block.stage) ==
                                      g_adviceStages.end()) {
            g_adviceStages.push_back(block.stage);
        }
    }
    mods::log::info("loaded {} advice blocks for {} stages", g_blocks.size(), g_adviceStages.size());
}

// Advice is offered in the stages an advice file covers, and anywhere a situation block (common.txt, e.g. the ghost
// rats) matches right now. Everywhere else "Talk to Midna" works as in the vanilla game.
bool advice_available() {
    if (!in_game()) {
        return false;
    }
    const auto state = current_state();
    if (std::find(g_adviceStages.begin(), g_adviceStages.end(), state.stage) != g_adviceStages.end()) {
        return true;
    }
    const advice::Block* block = advice::match(g_blocks, state);
    return block != nullptr && block < g_blocks.data() + g_fallbackStart;
}

// Button icons Midna uses in her own lines: MSGTAG_ABTN.. in d_msg_class.h (group 0).
constexpr std::array<std::pair<std::string_view, uint16_t>, 7> kButtonTags{{
    {"[A]", 10}, {"[B]", 11}, {"[L]", 13}, {"[R]", 14}, {"[X]", 15}, {"[Y]", 16}, {"[Z]", 17},
}};

std::vector<uint8_t> encode_page(const std::string& page) {
    // "{PLAYER}" becomes the player-name tag and "[L]" etc. button icons; the rest is plain text.
    mods::flow::MessageBuilder builder{kResponseStyle};
    std::string_view rest = page;
    while (!rest.empty()) {
        const size_t at = rest.find_first_of("{[");
        if (at == std::string_view::npos) {
            builder.text(rest);
            break;
        }
        builder.text(rest.substr(0, at));
        rest.remove_prefix(at);
        if (rest.starts_with("{PLAYER}")) {
            builder.player_name();
            rest.remove_prefix(8);
            continue;
        }
        bool matched = false;
        for (const auto& [token, type] : kButtonTags) {
            if (rest.starts_with(token)) {
                builder.raw_tag(0, type, {});
                rest.remove_prefix(token.size());
                matched = true;
                break;
            }
        }
        if (!matched) {
            builder.text(rest.substr(0, 1));
            rest.remove_prefix(1);
        }
    }
    return builder.build(MESSAGE_LANGUAGE_ENGLISH).text();
}

// Flow event: runs when the player picks "Ask for advice", before the first page is shown.
void prepare_advice(ModContext*, const FlowEventContext*, void*) {
    g_pageText.clear();
    g_adviceActive = true;
    const auto state = current_state();
    const advice::Block* block = advice::match(g_blocks, state);
    std::vector<std::string> pages;
    if (block == nullptr) {
        pages = {"Hmm... I can't think of anything right now."};
        g_lastBlock = nullptr;
    } else {
        // Asking past the last level repeats it, or in a `loop` block goes back to level 1 (so a flavor line at the
        // end never hides the help).
        const size_t levels = block->levels.size();
        if (block != g_lastBlock) {
            g_level = 0;
        } else if (block->loop) {
            g_level = (g_level + 1) % levels;
        } else {
            g_level = std::min(g_level + 1, levels - 1);
        }
        g_lastBlock = block;
        pages = advice::paginate(block->levels[g_level]);
        mods::log::info("advice: {} room {} layer {} y={:.0f}{}{}{}{}{} -> {} level {}/{}", state.stage, state.room,
            state.layer, state.y,
            state.wolf ? " wolf" : "", state.senses ? " senses" : "", state.swarmed ? " swarmed" : "",
            state.fairy_missed   ? " fairy_missed"
            : state.fairy_healed ? " fairy_healed"
            : state.fairy_here   ? " fairy_here"
                                 : "",
            state.rally_won ? " rally_won" : "", block->source, g_level + 1, block->levels.size());
        // She only remarks once per fairy that got away: the next ask gets the normal advice again.
        for (const auto& c : block->conditions) {
            if (c.kind == advice::Condition::Kind::FairyMissed && !c.negate) {
                g_fairyMissSeen = false;
            }
            if (c.kind == advice::Condition::Kind::FairyHealed && !c.negate) {
                g_fairyHealSeen = false;
            }
            if (c.kind == advice::Condition::Kind::RallyWon && !c.negate) {
                g_rallyRemarked = true;
            }
        }
    }
    if (pages.size() > kMaxPages) {
        mods::log::warn("advice {} has {} pages; only {} are shown", block ? block->source : "", pages.size(),
            kMaxPages);
        pages.resize(kMaxPages);
    }
    for (const auto& page : pages) {
        g_pageText.push_back(encode_page(page));
    }
}

// Flow query: result 0 if advice page [param] exists (show it), 1 otherwise (end).
uint16_t has_page(ModContext*, const FlowQueryContext* query, void*) {
    const bool more = query != nullptr && query->parameter < g_pageText.size();
    if (!more && query != nullptr && query->phase == FLOW_QUERY_PHASE_EXECUTE) {
        g_adviceActive = false;
    }
    return more ? 0 : 1;
}

// Flow query, in front of the submenu: 0 = no advice here (plain "Talk to Midna"), 1 = the submenu in her early voice
// (before Midna's Desperate Hour she never says Link's name), 2 = the submenu with his name.
uint16_t menu_kind(ModContext*, const FlowQueryContext*, void*) {
    if (!advice_available()) {
        return 0;
    }
    return dComIfGs_isEventBit(dSv_event_flag_c::F_0250) ? 2 : 1;
}

// Message override for page i (user_data): the text prepared by prepare_advice.
bool page_text(ModContext*, const MessageOverrideContext*, MessageTextData* out, void* userData) {
    const auto index = reinterpret_cast<uintptr_t>(userData);
    if (!g_adviceActive || out == nullptr || index >= g_pageText.size()) {
        return false;
    }
    out->text = g_pageText[index].data();
    out->text_size = g_pageText[index].size();
    return true;
}

// ------------------------------------------------------------------------------------------------ setup

ModResult add_message(const mods::flow::MessageBuilder& builder, MessageId& outId) {
    std::vector<mods::flow::MessageVariant> variants;
    for (const MessageLanguage language : kAllLanguages) {
        variants.push_back(builder.build(language));
    }
    auto message = mods::flow::register_message(kGroup, variants);
    if (!message) {
        return message.result();
    }
    outId = message.id();
    g_messages.push_back(std::move(message));
    return MOD_OK;
}

ModResult build_flow() {
    MessageId promptId = 0;
    MessageId earlyPromptId = 0;
    MessageId choiceId = 0;
    ModResult result = add_message(mods::flow::MessageBuilder{kPromptStyle}
                                       .text("What do you want, ")
                                       .player_name()
                                       .text("?")
                                       .await_choice(),
        promptId);
    if (result == MOD_OK) {
        result = add_message(mods::flow::MessageBuilder{kPromptStyle}.text("What is it now?").await_choice(),
            earlyPromptId);
    }
    if (result == MOD_OK) {
        result = add_message(
            mods::flow::MessageBuilder{}.speaker(kMidnaSpeaker).options("Just talk", "Ask for advice", "Never mind"),
            choiceId);
    }
    for (size_t i = 0; i < kMaxPages; ++i) {
        for (const MessageLanguage language : kAllLanguages) {
            auto textOverride = mods::flow::override_message_fn(kGroup, kPageMessages[i].messageId, language,
                page_text, reinterpret_cast<void*>(static_cast<uintptr_t>(i)));
            if (!textOverride) {
                mods::log::error("override of message {} failed ({})", kPageMessages[i].messageId,
                    static_cast<int>(textOverride.result()));
                return textOverride.result();
            }
            g_overrides.push_back(std::move(textOverride));
        }
    }
    if (result != MOD_OK) {
        mods::log::error("registering the menu messages failed ({})", static_cast<int>(result));
        return result;
    }

    g_moreQuery = mods::flow::register_query("midna_advice has page", has_page);
    g_menuQuery = mods::flow::register_query("midna_advice menu kind", menu_kind);
    g_prepareEvent = mods::flow::register_event("midna_advice prepare", prepare_advice);
    if (!g_moreQuery || !g_menuQuery || !g_prepareEvent) {
        mods::log::error("registering the flow queries/event failed");
        return !g_moreQuery ? g_moreQuery.result() : !g_menuQuery ? g_menuQuery.result() : g_prepareEvent.result();
    }

    mods::flow::GraphBuilder graph{kGroup};
    // Advice: prepare -> page 0 -> (has page 1?) -> page 1 -> ...
    uint16_t next = mods::flow::kEnd;
    for (size_t i = kMaxPages; i-- > 0;) {
        const auto page = graph.add_message(kPageMessages[i].entryIndex).next(next);
        next = graph.add_branch(g_moreQuery.id(), static_cast<uint16_t>(i)).results({page, mods::flow::kEnd});
    }
    const auto prepare = graph.add_event(g_prepareEvent.id(), {0, 0, 0, 0}).next(next);

    // Submenu: "What do you want?" -> Just talk / Ask for advice / Never mind (B = never mind)
    const auto branch = graph.add_branch(FLOW_QUERY_SELECT_3_CANCEL, 0)
                            .results({kTalkNode, prepare, mods::flow::kEnd, mods::flow::kEnd});
    const auto choice = graph.add_message(choiceId).next(branch);
    const auto prompt = graph.add_message(promptId).next(choice);
    const auto earlyPrompt = graph.add_message(earlyPromptId).next(choice);
    const auto setup = graph.add_event(FLOW_EVENT_SELECT_VERTICAL, {0, 0, 0, 4}).next(prompt);
    const auto earlySetup = graph.add_event(FLOW_EVENT_SELECT_VERTICAL, {0, 0, 0, 4}).next(earlyPrompt);
    // No advice here: straight to the vanilla talk, as if the mod weren't installed.
    const auto menu = graph.add_branch(g_menuQuery.id(), 0).results({kTalkNode, earlySetup, setup});

    for (const uint16_t edge : kTalkEdges) {
        graph.patch_edge(edge, menu);
    }
    for (const uint16_t edge : kDirectTalkEdges) {
        graph.patch_edge(edge, menu);
    }
    g_graph = graph.commit();
    if (!g_graph) {
        mods::log::error("committing the flow graph failed ({})", static_cast<int>(g_graph.result()));
    }
    return g_graph ? MOD_OK : g_graph.result();
}

// ------------------------------------------------------------------------------------------------ switch watcher

void watch_switches() {
    if (!in_game()) {
        return;  // keep the last room: the player is briefly unavailable during some events
    }
    const std::string stage = dComIfGp_getStartStageName();
    const int room = dComIfGp_roomControl_getStayNo();
    const bool moved = stage != g_watchStage || room != g_watchRoom;
    for (int n = 0; n < static_cast<int>(g_watchSwitches.size()); ++n) {
        const bool on = dComIfGs_isSwitch(n, room) != FALSE;
        if (!moved && on != g_watchSwitches[n]) {
            const auto* player = daPy_getPlayerActorClass();
            mods::log::info("switch {} (0x{:02X}) {} in {} room {} at ({:.0f}, {:.0f}, {:.0f})", n, n,
                on ? "ON" : "off", stage, room, player->current.pos.x, player->current.pos.y,
                player->current.pos.z);
        }
        g_watchSwitches[n] = on;
    }
    if (moved) {
        mods::log::info("entered {} room {}", stage, room);
        g_watchStage = stage;
        g_watchRoom = room;
    }
}

void* count_stuck_rat(void* actor, void* stuck) {
    if (fopAcM_GetName(actor) == fpcNm_E_NZ_e && static_cast<e_nz_class*>(actor)->mAction == kRatStick) {
        ++*static_cast<int*>(stuck);
    }
    return nullptr;  // keep going: every actor gets looked at
}

void watch_rats() {
    if (!in_game()) {
        return;
    }
    int stuck = 0;
    fopAcM_Search(count_stuck_rat, &stuck);
    if (stuck > 0) {
        g_lastSwarm = std::chrono::steady_clock::now();
        g_swarmSeen = true;
    }
    if (kDebugLog && (stuck > 0) != (g_stuckRats > 0)) {
        if (stuck > 0) {
            mods::log::info("ghost rats on Link ({}) in {} room {}", stuck, g_watchStage, g_watchRoom);
        } else {
            mods::log::info("ghost rats off Link");
        }
    }
    g_stuckRats = stuck;
}

void watch_puppet() {
    if (!in_game()) {
        return;
    }
    const fopAc_ac_c* puppet = fopAcM_SearchByName(fpcNm_E_HZELDA_e);
    const s16 health = puppet != nullptr ? puppet->health : -1;
    if (health < 0 || health >= kPuppetFullHealth) {
        g_rallyRemarked = false;  // no fight, or a fresh one
    }
    if (health >= 0 && g_puppetHealth >= 0 && health < g_puppetHealth) {
        mods::log::info("puppet Zelda hit by a returned ball (health {})", health);
    }
    g_puppetHealth = health;
}

void* count_fairy(void* actor, void* count) {
    if (fopAcM_GetName(actor) == fpcNm_Obj_Yousei_e) {
        ++*static_cast<int*>(count);
    }
    return nullptr;
}

void watch_fairies() {
    if (!in_game()) {
        return;
    }
    const std::string stage = dComIfGp_getStartStageName();
    const int room = dComIfGp_roomControl_getStayNo();
    int count = 0;
    fopAcM_Search(count_fairy, &count);
    const int bottles = dComIfGs_checkBottle(dItemNo_FAIRY_e);
    const auto now = std::chrono::steady_clock::now();
    const u16 life = dComIfGs_getLife();
    if (life > g_life) {
        g_lifeRose = true;
        g_lifeRoseAt = now;
    }
    g_life = life;
    if (stage != g_fairyStage || room != g_fairyRoom) {
        // Leaving a room unloads its fairies; that isn't a miss.
        g_fairyStage = stage;
        g_fairyRoom = room;
        g_fairyCount = count;
        g_fairyBottles = bottles;
        g_fairyPending = false;
        return;
    }
    if (bottles > g_fairyBottles) {
        g_fairyPending = false;
        mods::log::info("fairy caught in a bottle in {} room {}", stage, room);
    } else if (bottles < g_fairyBottles) {
        g_fairyPending = false;
        g_fairyReleased = true;
        g_fairyReleasedAt = now;
    }
    const bool released = g_fairyReleased && now - g_fairyReleasedAt < kFairyReleaseIgnore;
    if (count < g_fairyCount && !released) {
        g_fairyPending = true;
        g_fairyGoneAt = now;
    }
    if (g_fairyPending && now - g_fairyGoneAt > kFairyCatchWindow) {
        g_fairyPending = false;
        if (g_lifeRose && now - g_lifeRoseAt < kFairyHealWindow) {
            g_fairyHealSeen = true;
            g_lastFairyHeal = now;
            mods::log::info("fairy healed Link in {} room {}", stage, room);
        } else {
            g_fairyMissSeen = true;
            g_lastFairyMiss = now;
            mods::log::info("fairy got away in {} room {}", stage, room);
        }
    }
    g_fairyCount = count;
    g_fairyBottles = bottles;
}

const char* group_name(u8 group) {
    switch (group) {
    case fopAc_ENEMY_e: return "enemy";
    case fopAc_NPC_e: return "npc";
    case fopAc_ENV_e: return "env";
    default: return "object";
    }
}

std::string actor_name(const SeenActor& a) {
    return dStage_getName(a.proc, a.argument);  // copied: unknown actors come back in a shared buffer
}

struct ActorSearch {
    int room;
    std::vector<SeenActor>* out;
};

void* collect_actor(void* actor, void* search) {
    const auto* s = static_cast<ActorSearch*>(search);
    const auto* ac = static_cast<fopAc_ac_c*>(actor);
    if (fopAcM_GetRoomNo(ac) == s->room && ac->group != fopAc_PLAYER_e) {
        s->out->push_back({fopAcM_GetID(actor), fopAcM_GetName(actor), ac->argument, ac->group, ac->health,
            ac->home.pos, ac->current.pos});
    }
    return nullptr;
}

void log_census(const std::string& stage, int room) {
    // Enemies one by one with where they started (to tell them apart in alive:NAME@X,Z); everything else counted.
    std::map<std::string, int> others;
    for (const auto& a : g_actors) {
        if (a.group == fopAc_ENEMY_e) {
            mods::log::info("  enemy {} (health {}) from ({:.0f}, {:.0f}, {:.0f})", actor_name(a), a.health, a.home.x,
                a.home.y, a.home.z);
        } else {
            ++others[actor_name(a) + " [" + group_name(a.group) + "]"];
        }
    }
    std::string list;
    for (const auto& [name, count] : others) {
        list += (list.empty() ? "" : ", ") + name + (count > 1 ? " x" + std::to_string(count) : "");
    }
    mods::log::info("actors in {} room {}: {}", stage, room, list.empty() ? "none" : list);
}

void watch_actors() {
    if (!in_game()) {
        return;
    }
    const std::string stage = dComIfGp_getStartStageName();
    const int room = dComIfGp_roomControl_getStayNo();
    const auto now = std::chrono::steady_clock::now();
    if (stage != g_actorStage || room != g_actorRoom) {
        g_actorStage = stage;
        g_actorRoom = room;
        g_actors.clear();
        g_censusDone = false;
        g_actorRoomAt = now;
    }
    std::vector<SeenActor> current;
    ActorSearch search{room, &current};
    fopAcM_Search(collect_actor, &search);
    if (!kDebugLog || !g_censusDone) {
        g_actors = std::move(current);
        if (kDebugLog && now - g_actorRoomAt >= kCensusDelay) {
            log_census(stage, room);
            g_censusDone = true;
        }
        return;
    }
    auto find = [](const std::vector<SeenActor>& list, fpc_ProcID id) {
        return std::find_if(list.begin(), list.end(), [id](const SeenActor& a) { return a.id == id; });
    };
    for (const auto& a : current) {
        const auto before = find(g_actors, a.id);
        if (before == g_actors.end()) {
            mods::log::info("{} {} appeared at ({:.0f}, {:.0f}, {:.0f})", group_name(a.group), actor_name(a), a.pos.x,
                a.pos.y, a.pos.z);
        } else if (a.group == fopAc_ENEMY_e && a.health < before->health) {
            mods::log::info("enemy {} hit (health {} -> {}) at ({:.0f}, {:.0f}, {:.0f})", actor_name(a),
                before->health, a.health, a.pos.x, a.pos.y, a.pos.z);
        }
    }
    for (const auto& a : g_actors) {
        if (find(current, a.id) == current.end()) {
            mods::log::info("{} {} gone (health {}) at ({:.0f}, {:.0f}, {:.0f}), started at ({:.0f}, {:.0f}, {:.0f})",
                group_name(a.group), actor_name(a), a.health, a.pos.x, a.pos.y, a.pos.z, a.home.x, a.home.y, a.home.z);
        }
    }
    g_actors = std::move(current);
}

void watch_flags() {
    if (!in_game()) {
        return;
    }
    const auto* bits = static_cast<const u8*>(dComIfGs_getPEventBit());
    if (!g_eventsKnown) {
        std::memcpy(g_eventBits.data(), bits, g_eventBits.size());
        g_eventsKnown = true;
        return;
    }
    int changes = 0;
    for (size_t i = 0; i < g_eventBits.size(); ++i) {
        changes += std::popcount(static_cast<unsigned>(bits[i] ^ g_eventBits[i]));
    }
    if (changes > kBulkChanges) {
        mods::log::info("{} story flags changed at once (a save or state was loaded)", changes);
    } else if (changes > 0) {
        for (size_t i = 0; i < g_eventBits.size(); ++i) {
            for (int bit = 0; bit < 8; ++bit) {
                const u8 mask = static_cast<u8>(1 << bit);
                if ((bits[i] ^ g_eventBits[i]) & mask) {
                    const auto value = static_cast<uint16_t>(i << 8 | mask);
                    const char* name = advice::flag_name(value);
                    mods::log::info("flag {} (0x{:04X}) {}", name ? name : "?", value, bits[i] & mask ? "set" : "cleared");
                }
            }
        }
    }
    std::memcpy(g_eventBits.data(), bits, g_eventBits.size());
}

void watch_items() {
    if (!in_game()) {
        return;
    }
    std::array<bool, 256> got{};
    int changes = 0;
    for (int item = 0; item < static_cast<int>(got.size()); ++item) {
        got[item] = dComIfGs_isItemFirstBit(static_cast<u8>(item)) != 0;
        changes += got[item] != g_firstItems[item];
    }
    if (g_itemsKnown && changes > kBulkChanges) {
        mods::log::info("{} items changed at once (a save or state was loaded)", changes);
    } else if (g_itemsKnown) {
        for (int item = 0; item < static_cast<int>(got.size()); ++item) {
            if (got[item] && !g_firstItems[item]) {
                const char* name = advice::item_name(static_cast<uint8_t>(item));
                mods::log::info("got item {} (0x{:02X})", name ? name : "?", item);
            }
        }
    }
    g_firstItems = got;
    g_itemsKnown = true;
}

}  // namespace

extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError* outError) {
    load_advice();
    const ModResult result = build_flow();
    if (result != MOD_OK) {
        return mods::set_error(outError, result, "failed to set up Midna's advice menu");
    }
    mods::log::info("Midna's Advice ready");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    if constexpr (kDebugLog) {
        watch_switches();
        watch_flags();
        watch_items();
    }
    watch_rats();
    watch_fairies();
    watch_puppet();
    watch_actors();
    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    g_graph.reset();
    g_overrides.clear();
    g_messages.clear();
    g_moreQuery = {};
    g_menuQuery = {};
    g_prepareEvent = {};
    g_pageText.clear();
    g_blocks.clear();
    g_adviceStages.clear();
    g_lastBlock = nullptr;
    g_actors.clear();
    g_actorStage.clear();
    g_actorRoom = -1;
    g_eventsKnown = false;
    g_itemsKnown = false;
    return MOD_OK;
}
}
