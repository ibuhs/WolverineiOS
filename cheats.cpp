// Cheats: the developers' own combat switches, and the calls behind the published button codes.
//
// The game keeps its developer switches in one word of its viewport client (the console commands
// COMBAT HEROUNDYING, COMBAT INFINITERAGE and so on set them, sub_82986230; the names in the
// config file are mCombatHeroIsGod, mCombatHeroUndying ...), and its combat code still reads every
// one used here. The gifts are the same calls those commands and the game's cheat manager make.
//
// Left out: the cheat manager's "unlock all chapters" (its virtual function 296). It marks the story
// as finished, and Continue Game is gone from the main menu at the next start.
//
// Also left out: "grabs kill at once" (0x00010000) made no visible difference, and "easy counters"
// (0x00000001) was not tried.
//
// Everything runs in AWGameInfo's tick, on the game's main thread.
// Addresses belong to default.xex 0.0.0.1 (title 41560816, media 09FF5403).

#include "wolverine_pch.h"

#include "cheats.h"

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>

#include <rex/logging/log_category.h>

REX_EXTERN(sub_8243C750);  // ~FString
REX_EXTERN(sub_8291A8E8);  // the player's character record, or null when the object is something else
REX_EXTERN(sub_829D2678);  // the checkpoint number the profile will continue from
REX_EXTERN(sub_8291AB40);  // the player's profile object, or null
REX_EXTERN(sub_8291A960);  // the game's system object, likewise

#ifdef WOLVERINE_TEST_COMMANDS
// Queued console lines of the macOS build (mac-app/test_commands.cpp); r3 is the game info.
void RunTestCommands(PPCContext& ctx, uint8_t* base);
#endif

namespace wolverine {
namespace {

enum class Act { kSetBit, kClearBit, kXp, kSkills, kMoves, kCostumes, kReflexes, kSkip };

struct Entry {
  Cheat cheat;
  Act act;
  uint32_t value;  // the switch's bit, or an amount
};

constexpr const char* kFight = "While switched on";
constexpr const char* kGifts = "Gifts, saved at the next checkpoint";

constexpr const char* kStuck = "Stuck?";

constexpr std::array kEntries{
    Entry{{kFight, "Invincible", "Nothing hurts Wolverine; rage stays full.", true}, Act::kSetBit, 0x04000000},
    Entry{{kFight, "Cannot die", "The published code: hits still cost health.", true},
          Act::kSetBit, 0x02000000},
    Entry{{kFight, "Infinite rage", "", true}, Act::kSetBit, 0x00080000},
    Entry{{kFight, "One-hit kills", "", true}, Act::kSetBit, 0x00800000},
    Entry{{kFight, "Enemies stand still", "Scenes that wait for an enemy need it off.", true},
          Act::kClearBit, 0x00100000},
    Entry{{kGifts, "10,000 XP", "", false}, Act::kXp, 10000},
    Entry{{kGifts, "100,000 XP", "", false}, Act::kXp, 100000},
    Entry{{kGifts, "All skills", "At their highest rank", false}, Act::kSkills, 0},
    Entry{{kGifts, "All moves", "", false}, Act::kMoves, 0},
    Entry{{kGifts, "All costumes", "Main menu: Replay Mission, after the checkpoint", false}, Act::kCostumes, 0},
    Entry{{kGifts, "Enemy reflexes", "", false}, Act::kReflexes, 0},
    Entry{{kStuck, "Skip this part", "Loads the next checkpoint", false},
          Act::kSkip, 0},
};

constexpr auto kCheats = [] {
  std::array<Cheat, kEntries.size()> cheats{};
  for (size_t i = 0; i < cheats.size(); ++i) {
    cheats[i] = kEntries[i].cheat;
  }
  return cheats;
}();

constexpr uint32_t kSwitchWord = 272;       // of the viewport client
constexpr uint32_t kSystemPointer = 0x835E0570;
constexpr auto kPatience = std::chrono::seconds(2);
constexpr int kLastCheckpoint = 178;  // "Fin", the end of the story
constexpr auto kSkipPause = std::chrono::seconds(20);  // a second tap must not skip twice

std::array<std::atomic<bool>, kEntries.size()> g_on{};
std::array<bool, kEntries.size()> g_applied{};  // game thread only
uint32_t g_cheat_manager = 0;                // game thread only
std::atomic<uint32_t> g_requests{0};  // one bit per gift asked for and not given yet
std::atomic<CheatState> g_state{CheatState::kIdle};
std::atomic<int64_t> g_requested_at{0};

int64_t Now() {
  return std::chrono::steady_clock::now().time_since_epoch().count();
}

uint32_t LoadWord(const uint8_t* base, uint32_t address) {
  uint32_t value;
  std::memcpy(&value, base + address, sizeof(value));
  return __builtin_bswap32(value);
}

void StoreWord(uint8_t* base, uint32_t address, uint32_t value) {
  value = __builtin_bswap32(value);
  std::memcpy(base + address, &value, sizeof(value));
}

// Calls the virtual function at `offset` of a guest object's table; other arguments are already set.
uint32_t CallVirtual(PPCContext& ctx, uint8_t* base, uint32_t object, uint32_t offset) {
  ctx.r3.u64 = object;
  REX_CALL_INDIRECT_FUNC(LoadWord(base, LoadWord(base, object) + offset));
  return ctx.r3.u32;
}

// The switches are put back after every level: the word is the game's, and only the bits of
// switches turned on here (or just turned off) are touched.
void ApplySwitches(uint8_t* base, uint32_t client) {
  uint32_t word = LoadWord(base, client + kSwitchWord);
  const uint32_t before = word;
  for (size_t i = 0; i < kEntries.size(); ++i) {
    const Entry& entry = kEntries[i];
    if (!entry.cheat.is_switch) {
      continue;
    }
    const bool on = g_on[i].load(std::memory_order_relaxed);
    if (!on && !g_applied[i]) {
      continue;
    }
    if (on == (entry.act == Act::kSetBit)) {
      word |= entry.value;
    } else {
      word &= ~entry.value;
    }
    g_applied[i] = on;
  }
  if (word != before) {
    StoreWord(base, client + kSwitchWord, word);
    REXLOG_INFO("Cheats: switches {:08X} -> {:08X}", before, word);
  }
}

// The cheat manager belongs to the player controller; its own button command shows which it is.
// "U" is part of none of the published codes.
uint32_t FindCheatManager(PPCContext& ctx, uint8_t* base, uint32_t controller) {
  constexpr char kCommand[] = "CheatButton U";
  const uint32_t result = ctx.r1.u32 - 512;
  const uint32_t command = result + 16;
  const uint32_t text = result + 32;
  std::memset(base + result, 0, 16);
  for (uint32_t i = 0; i < sizeof(kCommand); ++i) {
    base[text + 2 * i] = 0;
    base[text + 2 * i + 1] = uint8_t(kCommand[i]);
  }
  StoreWord(base, command, text);
  StoreWord(base, command + 4, sizeof(kCommand));
  StoreWord(base, command + 8, sizeof(kCommand));
  g_cheat_manager = 0;
  ctx.r1.u64 -= 1024;
  ctx.r3.u64 = result;  // an FString, returned through memory
  ctx.r4.u64 = controller;
  ctx.r5.u64 = command;
  ctx.r6.u64 = 0;
  REX_CALL_INDIRECT_FUNC(LoadWord(base, LoadWord(base, controller) + 368));
  if (LoadWord(base, result)) {
    ctx.r3.u64 = result;
    sub_8243C750(ctx, base);  // ~FString
  }
  ctx.r1.u64 += 1024;
  return g_cheat_manager;
}

bool Unlock(PPCContext& ctx, uint8_t* base, Act act, uint32_t controller) {
  const uint32_t manager = FindCheatManager(ctx, base, controller);
  if (!manager) {
    return false;
  }
  switch (act) {
    case Act::kReflexes:
      CallVirtual(ctx, base, manager, 292);
      return true;
    case Act::kCostumes:
      for (uint32_t skin = 0; skin < 3; ++skin) {
        ctx.r4.u64 = skin;
        CallVirtual(ctx, base, manager, 304);
      }
      return true;
    default:
      return false;
  }
}

// The checkpoint the profile continues from: a place in the game's own list, or -1.
int CurrentCheckpoint(PPCContext& ctx, uint8_t* base, uint32_t controller) {
  uint32_t object = controller;
  for (const uint32_t offset : {1308u, 176u, 92u}) {  // as CheckpointSkip finds the profile
    object = LoadWord(base, object + offset);
    if (!object) {
      return -1;
    }
  }
  ctx.r3.u64 = object;
  sub_8291AB40(ctx, base);
  if (!ctx.r3.u32) {
    return -1;
  }
  sub_829D2678(ctx, base);
  return int(ctx.r3.s32);
}

// The developers' CheckpointSkip and CheckpointContinue (AWGameInfo's virtual functions 1184 and
// 1180): the first makes the next checkpoint current in the profile, the second loads it. The first
// alone is lost, as going back to the main menu reads the saved profile again.
bool SkipCheckpoint(PPCContext& ctx, uint8_t* base, uint32_t game, uint32_t controller) {
  static int64_t last = 0;
  // The time of the tap counts: one made as the level left waits for the next level's first tick.
  if (last && g_requested_at.load() - last < std::chrono::nanoseconds(kSkipPause).count()) {
    return false;
  }
  const int before = CurrentCheckpoint(ctx, base, controller);
  if (before < 0 || before >= kLastCheckpoint) {
    return false;
  }
  ctx.r4.u64 = 0;  // no developer message on the screen
  CallVirtual(ctx, base, game, 1184);
  const int after = CurrentCheckpoint(ctx, base, controller);
  REXLOG_INFO("Cheats: checkpoint {} -> {}", before, after);
  if (after != before + 1) {
    return false;
  }
  last = Now();
  const uint32_t name = ctx.r1.u32 - 512;  // an empty FString: the act's own name
  std::memset(base + name, 0, 16);
  ctx.r1.u64 -= 1024;
  ctx.r4.u64 = name;
  ctx.r5.u64 = 0;  // the current checkpoint, not the furthest one
  CallVirtual(ctx, base, game, 1180);
  ctx.r1.u64 += 1024;
  return true;
}

bool Give(PPCContext& ctx, uint8_t* base, const Entry& entry, uint32_t game, uint32_t controller) {
  if (entry.act == Act::kCostumes || entry.act == Act::kReflexes) {
    return Unlock(ctx, base, entry.act, controller);
  }
  if (!CallVirtual(ctx, base, controller, 1152)) {  // Wolverine himself
    return false;
  }
  if (entry.act == Act::kSkip) {
    return SkipCheckpoint(ctx, base, game, controller);
  }
  ctx.r4.u64 = 0;
  CallVirtual(ctx, base, controller, 1144);  // leaves its result in r3
  sub_8291A8E8(ctx, base);
  const uint32_t player = ctx.r3.u32;
  ctx.r3.u64 = LoadWord(base, kSystemPointer);
  sub_8291A960(ctx, base);
  const uint32_t system = ctx.r3.u32;
  if (!player || !system) {
    return false;
  }
  switch (entry.act) {
    case Act::kXp:
      ctx.r4.u64 = 0;  // the reward's name: none
      ctx.r5.u64 = entry.value;
      ctx.r6.u64 = player;
      CallVirtual(ctx, base, system, 432);
      return true;
    case Act::kSkills:
      ctx.r4.u64 = 0;
      ctx.r5.u64 = player;
      CallVirtual(ctx, base, system, 420);
      return true;
    case Act::kMoves:
      ctx.r4.u64 = player;
      CallVirtual(ctx, base, system, 444);
      return true;
    default:
      return false;
  }
}

void Frame(PPCContext& ctx, uint8_t* base, uint32_t game) {
  ctx.r4.u64 = 0;
  const uint32_t controller = CallVirtual(ctx, base, game, 1148);  // GetPlayerController(0)
  const uint32_t client = controller ? CallVirtual(ctx, base, controller, 1324) : 0;
  if (client) {
    ApplySwitches(base, client);
  }
  const uint32_t requests = g_requests.load(std::memory_order_acquire);
  if (!requests) {
    return;
  }
  const int request = std::countr_zero(requests);  // one a frame
  const bool given = client && Give(ctx, base, kEntries[request], game, controller);
  if (given || Now() - g_requested_at.load() > std::chrono::nanoseconds(kPatience).count()) {
    REXLOG_INFO("Cheats: {}: {}", kEntries[request].cheat.name, given ? "done" : "not possible now");
    g_requests.fetch_and(~(1u << request));
    g_state.store(given ? CheatState::kDone : CheatState::kNotNow);
  }
}
}  // namespace

std::span<const Cheat> Cheats() { return kCheats; }

void SetCheat(size_t index, bool on) {
  if (index < g_on.size()) {
    g_on[index].store(on, std::memory_order_relaxed);
  }
}

bool CheatIsOn(size_t index) {
  return index < g_on.size() && g_on[index].load(std::memory_order_relaxed);
}

void RunCheat(size_t index) {
  if (index >= kEntries.size() || kEntries[index].cheat.is_switch) {
    return;
  }
  g_requested_at.store(Now());
  g_state.store(CheatState::kWaiting);
  g_requests.fetch_or(1u << index, std::memory_order_release);
}

CheatState GetCheatState() {
  // The tick stops in some films and loading screens; do not leave the panel waiting.
  if (g_state.load() == CheatState::kWaiting &&
      Now() - g_requested_at.load() > 2 * std::chrono::nanoseconds(kPatience).count()) {
    if (g_requests.exchange(0)) {
      g_state.store(CheatState::kNotNow);
    }
  }
  return g_state.load();
}

void ForgetCheats() {
  for (auto& on : g_on) {
    on.store(false);
  }
  g_applied.fill(false);
  g_requests.store(0);
  g_state.store(CheatState::kIdle);
}

}  // namespace wolverine

// UWGameCheatManager::execCheatButton: a button of the published codes was pressed.
REX_EXTERN(__imp__sub_82971C10);
REX_HOOK_RAW(sub_82971C10) {
  wolverine::g_cheat_manager = ctx.r3.u32;
  __imp__sub_82971C10(ctx, base);
}

// AWGameInfo::execTickNative, once per frame on the main thread; r3 is the game info. The caller's
// registers are put back before the game's own tick.
REX_EXTERN(__imp__sub_82970990);
REX_HOOK_RAW(sub_82970990) {
  const PPCContext saved = ctx;
  ctx.r1.u64 -= 256;  // below the caller's frame
#ifdef WOLVERINE_TEST_COMMANDS
  RunTestCommands(ctx, base);
  ctx.r3 = saved.r3;
#endif
  wolverine::Frame(ctx, base, saved.r3.u32);
  ctx = saved;
  __imp__sub_82970990(ctx, base);
}
