// Console commands for the macOS build only; the iOS app does not contain them.
//
// "cmd <text>" in the input script (input_script.cpp) queues a line here, so every campaign map can
// be loaded, checked and have its shaders recorded without playing the story to its end. The game's
// own player controller runs the line, as its console would:
//   cmd open Jungle2a_P        travel to a map
//   cmd cheat on 0             a switch of cheats.cpp (off 0; run 7 for a gift)
//   cmd checkpoint Jungle2a_01 make a checkpoint of the game's own list current, and load it
//
// Addresses belong to default.xex 0.0.0.1 (title 41560816, media 09FF5403).

#include "wolverine_pch.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "cheats.h"

REX_EXTERN(sub_824A88C8);
REX_EXTERN(sub_8243C750);
REX_EXTERN(sub_8291A8E8);
REX_EXTERN(sub_8291A960);

namespace {
std::mutex g_lock;
std::vector<std::string> g_commands;

uint32_t LoadWord(const uint8_t* base, uint32_t address) {
  uint32_t value;
  std::memcpy(&value, base + address, sizeof(value));
  return __builtin_bswap32(value);
}

void StoreWord(uint8_t* base, uint32_t address, uint32_t value) {
  value = __builtin_bswap32(value);
  std::memcpy(base + address, &value, sizeof(value));
}

// An FString over guest stack memory: the header at `address`, the characters behind it.
void StoreString(uint8_t* base, uint32_t address, const std::string& text) {
  const uint32_t characters = address + 16;
  for (size_t i = 0; i <= text.size(); ++i) {
    base[characters + 2 * i] = 0;
    base[characters + 2 * i + 1] = i < text.size() ? uint8_t(text[i]) : 0;
  }
  StoreWord(base, address, characters);
  StoreWord(base, address + 4, uint32_t(text.size() + 1));
  StoreWord(base, address + 8, uint32_t(text.size() + 1));
}

// Calls the virtual function at `offset` of a guest object's table; the arguments are already set.
uint32_t CallVirtual(PPCContext& ctx, uint8_t* base, uint32_t object, uint32_t offset) {
  REX_CALL_INDIRECT_FUNC(LoadWord(base, LoadWord(base, object) + offset));
  return ctx.r3.u32;
}

// What New Game does for its first checkpoint (sub_82982810): the checkpoint manager looks the
// checkpoint up, takes its persistent map, level, checkpoint and act names as the current data, and
// travels there.
void LoadCheckpoint(PPCContext& ctx, uint8_t* base, uint32_t game, const std::string& name,
                    uint32_t scratch) {
  ctx.r3.u64 = game;
  const uint32_t manager = CallVirtual(ctx, base, game, 1052);
  uint32_t provider = 0;
  if (manager) {
    StoreString(base, scratch + 96, name);
    StoreWord(base, scratch + 80, 0);
    ctx.r3.u64 = manager;
    ctx.r4.u64 = scratch + 96;
    ctx.r5.u64 = scratch + 80;
    provider = CallVirtual(ctx, base, manager, 1064);
  }
  std::fprintf(stderr, "console: checkpoint '%s': manager %08X, provider %08X\n", name.c_str(),
               manager, provider);
  if (!provider) {
    return;
  }
  constexpr uint32_t kNames[4] = {124, 132, 140, 184};
  std::memset(base + scratch, 0, 64);
  for (uint32_t i = 0; i < 4; ++i) {
    ctx.r3.u64 = provider + kNames[i];
    ctx.r4.u64 = scratch + 16 * i;
    sub_824A88C8(ctx, base);  // FName::ToString
  }
  ctx.r3.u64 = manager;
  ctx.r4.u64 = scratch;
  ctx.r5.u64 = scratch + 16;
  ctx.r6.u64 = scratch + 32;
  ctx.r7.u64 = scratch + 48;
  CallVirtual(ctx, base, manager, 1000);
  for (uint32_t i = 0; i < 4; ++i) {
    ctx.r3.u64 = scratch + 16 * i;
    sub_8243C750(ctx, base);  // ~FString
  }
  ctx.r3.u64 = manager;
  CallVirtual(ctx, base, manager, 1036);
  StoreString(base, scratch + 96, "");
  ctx.r3.u64 = manager;
  ctx.r4.u64 = scratch + 96;
  CallVirtual(ctx, base, manager, 1016);
}

// APlayerController::ConsoleCommand(const FString& command, bool write_to_log); r3 takes the result.
void ConsoleCommand(PPCContext& ctx, uint8_t* base, uint32_t controller, const std::string& text,
                    uint32_t scratch) {
  std::memset(base + scratch, 0, 16);
  StoreString(base, scratch + 16, text);
  ctx.r3.u64 = scratch;
  ctx.r4.u64 = controller;
  ctx.r5.u64 = scratch + 16;
  ctx.r6.u64 = 1;
  CallVirtual(ctx, base, controller, 368);
  std::string result;
  const uint32_t data = LoadWord(base, scratch);
  for (uint32_t i = 0; data && i + 1 < LoadWord(base, scratch + 4); ++i) {
    result += char(base[data + 2 * i + 1]);
  }
  std::fprintf(stderr, "console: '%s' -> '%s'\n", text.c_str(), result.c_str());
}
// "cheat state": the numbers the cheats change, to check them by reading them back.
void PrintState(PPCContext& ctx, uint8_t* base, uint32_t controller) {
  ctx.r3.u64 = controller;
  const uint32_t client = CallVirtual(ctx, base, controller, 1324);
  ctx.r3.u64 = controller;
  ctx.r4.u64 = 0;
  ctx.r3.u64 = LoadWord(base, 0x835E0570);
  sub_8291A960(ctx, base);
  const uint32_t system = ctx.r3.u32;
  const auto ask = [&](uint32_t object, uint32_t offset) {
    if (!object) return 0u;
    ctx.r3.u64 = object;
    ctx.r4.u64 = 0;
    return CallVirtual(ctx, base, object, offset);
  };
  const auto cast = [&](uint32_t object) {
    ctx.r3.u64 = object;
    sub_8291A8E8(ctx, base);
    return ctx.r3.u32;
  };
  const uint32_t pawn = cast(ask(controller, 1144));
  const uint32_t player = pawn;
  if (!client || !pawn || !player || !system) {
    std::fprintf(stderr, "state: client %08X pawn %08X player %08X system %08X\n", client, pawn, player, system);
    return;
  }
  const auto number = [&](uint32_t object, uint32_t offset) {
    ctx.r3.u64 = object;
    CallVirtual(ctx, base, object, offset);
    return ctx.f1.f64;
  };
  const double health = number(pawn + 1236, 8);
  const double most = number(pawn, 1564);
  const double rage = number(pawn, 2196);
  const double most_rage = number(pawn, 2204);
  std::fprintf(stderr, "state: switches %08X health %.0f/%.0f rage %.1f/%.1f\n",
               LoadWord(base, client + 272), health, most, rage, most_rage);
  ctx.r3.u64 = system;
  ctx.r4.u64 = 0;
  ctx.r5.u64 = player;
  uint32_t stats = CallVirtual(ctx, base, system, 408);
  if (!stats) {
    ctx.r3.u64 = system;
    ctx.r4.u64 = player;
    ctx.r5.u64 = 0;
    stats = CallVirtual(ctx, base, system, 408);
  }
  std::string words;
  for (uint32_t i = 60; stats && i < 400; i += 4) {
    if (const uint32_t word = LoadWord(base, stats + i); word && word < 10000000) {
      words += " +" + std::to_string(i) + "=" + std::to_string(word);
    }
  }
  std::fprintf(stderr, "state: stats %08X%s\n", stats, words.c_str());
}
}  // namespace

void RunConsoleCommand(const std::string& text) {
  std::lock_guard lock(g_lock);
  g_commands.push_back(text);
}

// Called by cheats.cpp in every tick of the game, on the main thread; r3 is the game info.
void RunTestCommands(PPCContext& ctx, uint8_t* base) {
  std::vector<std::string> commands;
  {
    std::lock_guard lock(g_lock);
    commands.swap(g_commands);
  }
  for (const std::string& command : commands) {
    const PPCContext saved = ctx;
    const uint32_t game = ctx.r3.u32;
    ctx.r1.u64 -= 2048;
    ctx.r4.u64 = 0;
    const uint32_t controller = CallVirtual(ctx, base, game, 1148);  // GetPlayerController(0)
    if (command.starts_with("cheat on ") || command.starts_with("cheat off ") ||
        command.starts_with("cheat run ")) {
      // cheat on|off|run <number in the list of cheats.cpp>
      const size_t index = std::strtoul(command.c_str() + command.rfind(' '), nullptr, 10);
      command[7] == 'u' ? wolverine::RunCheat(index)
                        : wolverine::SetCheat(index, command[7] == 'n');
    } else if (command == "cheat state" && controller) {
      PrintState(ctx, base, controller);
    } else if (command.starts_with("checkpoint ")) {
      LoadCheckpoint(ctx, base, game, command.substr(11, 100), ctx.r1.u32 + 512);
    } else if (controller) {
      ConsoleCommand(ctx, base, controller, command.substr(0, 400), ctx.r1.u32 + 512);
    } else {
      std::fprintf(stderr, "console: no player controller\n");
    }
    ctx = saved;
  }
}
