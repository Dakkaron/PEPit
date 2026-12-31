/*
 * PEPitCompat — dragon Lua-game frame harness (profiling scaffold).
 *
 * Runs the REAL dragon game (init.lua + mainGame.lua through initGames and
 * drawShortBlowGame — the production framework path) for N frames on the
 * host, to answer "where does the device's lua-net 8.08ms/frame go?" with
 * data instead of guesses (batch 3 of the non-raster front).
 *
 * Two measurements per run:
 *  A) normal GC, SIGPROF PC sampling (top frames into a lock-free ring,
 *     dumped as hex for offline addr2line)
 *  B) GC stopped (LUA_GCSTOP) — wall-time delta vs A = GC's share
 *
 * Caveats: host CPU/OS differ from the device and the Debug (-O0) build
 * over-weights call-heavy paths; the Lua heap is native here, not PSRAM.
 * The split is still structural: GC vs interpreter vs C-wrapper vs engine.
 *
 * Hidden from the default gate (.disabled, like fillbench):
 *   ./pepit_tests "[dragonlua]"
 * Env: DRAGON_FRAMES (default 200), DRAGON_PROF_OUT (default
 * dragon_pc_samples.txt in the cwd).
 */

#include "catch_amalgamated.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <execinfo.h>
#include <sys/time.h>
#include <unistd.h>
#include <cstdlib>
#include <ctime>

#include "Arduino.h"
#include "SD_MMC.h"
#include "constants.h"
#include "gfx2d.hpp"
#include "gfx_backend.h"
#include "games/games.h"
#include "games/gameLua.h"
#include "sdl_panel.hpp"
#include "engine3d.hpp"
#include "hardware/gfxHandler.hpp"
#include "hardware/MyFont.h"
#include "physioProtocolHandler.h"
#include "systemStateHandler.h"
#include "systemconfig.h"
#include "test_helpers.h"

extern GfxContext* luaFramebuffer;

namespace {

constexpr int kW = 320;
constexpr int kH = 240;

// ---- Lua line-hook counter (DRAGON_LUAHOOK=1): per-line execution +
// C-call counts with source attribution. Structural profile: where the VM
// spends its events, not wall time (the hook itself costs ~0.5ms/frame).
#include <map>
#include <array>
struct HookKey {
  std::string src;
  int line;
};
struct HookKeyLess {
  bool operator()(const HookKey& a, const HookKey& b) const {
    if (a.src != b.src) return a.src < b.src;
    return a.line < b.line;
  }
};
std::map<HookKey, std::array<uint64_t, 3>, HookKeyLess> g_hookCounts;
bool g_hookOn = false;
// Last LINE event (src+line) = the call site for the CALL event that
// follows (Lua pre-fills currentline for LINE, not for CALL).
struct LastSite { std::string src; int line; } g_lastSite{"?", 0};

void luaCountHook(lua_State* L, lua_Debug* ar) {
  if (!g_hookOn) return;
  if (ar->event == LUA_HOOKLINE) {
    lua_getinfo(L, "Sn", ar);
    HookKey key{ar->short_src ? ar->short_src : "?", ar->currentline};
    g_hookCounts[key][0]++;
    g_lastSite = {key.src, key.line};
  } else if (ar->event == LUA_HOOKCALL) {
    int isC = (lua_type(L, -1) == LUA_TFUNCTION) && lua_iscfunction(L, -1);
    HookKey key{g_lastSite.src, g_lastSite.line};
    auto& c = g_hookCounts[key];
    c[1]++;
    if (isC) c[2]++;
  }
}

void dumpHookCounts(const char* path) {
  std::ofstream out(path);
  for (const auto& kv : g_hookCounts) {
    out << kv.first.src << "\t" << kv.first.line << "\t" << kv.second[0]
        << "\t" << kv.second[1] << "\t" << kv.second[2] << "\n";
  }
  out.close();
  fprintf(stderr, "[dragonlua] hook counts -> %s (%zu lines)\n", path,
          g_hookCounts.size());
}

// ---- SIGPROF sampler: grouped backtraces (phase attribution offline) ----
constexpr int kMaxDepth = 8;
constexpr size_t kRingSamples = 1u << 16;
struct ProfSample {
  uint32_t n;
  uintptr_t pc[kMaxDepth];
};
ProfSample g_profRing[kRingSamples];
std::atomic<uint32_t> g_profCount{0};
std::atomic<bool> g_profOn{false};

void profSignalHandler(int, siginfo_t*, void*) {
  if (!g_profOn.load(std::memory_order_relaxed)) return;
  void* bt[kMaxDepth] = {nullptr};
  int n = backtrace(bt, kMaxDepth);
  uint32_t slot = g_profCount.fetch_add(1, std::memory_order_relaxed);
  ProfSample& s = g_profRing[slot % kRingSamples];
  s.n = (uint32_t)n;
  for (int i = 0; i < n; i++) {
    s.pc[i] = reinterpret_cast<uintptr_t>(bt[i]);
  }
}

// PIE load base parsing proved unreliable under proot; the test binary is
// linked -no-pie so dumped PCs are link addresses addr2line resolves
// directly.

void dumpPcSamples(const char* path) {
  uint32_t n = g_profCount.load(std::memory_order_relaxed);
  std::ofstream out(path);
  out << std::hex;
  uint32_t written = 0;
  for (uint32_t i = 0; i < n && written < kRingSamples; i++, written++) {
    const ProfSample& s = g_profRing[i % kRingSamples];
    out << s.n;
    for (uint32_t k = 0; k < s.n; k++) out << " " << s.pc[k];
    out << "\n";
  }
  out.close();
  fprintf(stderr, "[dragonlua] dumped %u grouped samples -> %s\n", written,
          path);
}

std::string readFile(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)),
                     std::istreambuf_iterator<char>());
}

// gfxContext save/restore (same pattern as test_lua_game_frame.cpp): the game
// mutates text state every frame; keep it from leaking into later cases.
struct GfxContextGuard {
  GfxContextGuard() : saved(gfxContext) {
    gfxContext.setTextColor(TFT_WHITE);
    gfxContext.setTextSize(1);
    gfxContext.setTextDatum(TL_DATUM);
    gfxContext.setCursor(0, 0);
    gfxContext.setFreeFont(&Font5x7Fixed);
  }
  ~GfxContextGuard() { gfxContext = saved; }
private:
  GfxContext saved;
};

// Recursive copy of the dragon game tree into the SD fixture root.
void seedDragonTree(const std::filesystem::path& root) {
  std::filesystem::path src = std::filesystem::path(__FILE__).parent_path()
                                  .parent_path().parent_path() /
                              "SDCardContent" / "games" / "dragon";
  REQUIRE(std::filesystem::exists(src / "init.lua"));
  REQUIRE(std::filesystem::exists(src / "models" / "dragon_body.obj"));
  size_t files = 0;
  for (auto& entry : std::filesystem::recursive_directory_iterator(src)) {
    if (!entry.is_regular_file()) continue;
    std::string rel =
        std::filesystem::relative(entry.path(), src).generic_string();
    pepit_test::writeSdFile(root, "games/dragon/" + rel, readFile(entry.path()));
    files++;
  }
  INFO("seeded " << files << " files");
  REQUIRE(files > 20);
}

}  // namespace

// REQUIRE aborts skip manual restores; the guard restores on every exit path.
struct DragonStateGuard {
  DragonStateGuard() : dev(systemConfig.devServer), blow(blowData) {
    systemConfig.devServer = false;
  }
  ~DragonStateGuard() {
    systemConfig.devServer = dev;
    blowData = blow;
  }
  bool dev;
  BlowData blow;
};

TEST_CASE("dragon lua frame harness: real game runs N frames (profiling)",
          "[dragonlua][.disabled]") {
  int frames = 200;
  if (const char* e = getenv("DRAGON_FRAMES")) frames = atoi(e);
  if (frames <= 0) SKIP("DRAGON_FRAMES must be a positive integer");
  const char* profOut = getenv("DRAGON_PROF_OUT");
  if (!profOut) profOut = "dragon_pc_samples.txt";

  auto root = pepit_test::makeSdRoot("dragon_lua_frame");
  seedDragonTree(root);

  GfxContextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  luaDisplay = &gfxContext;
  luaFramebuffer = &gfxContext;
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  DragonStateGuard sg;

  String err;
  initGames("/games/dragon/", &err);
  INFO("initGames error: " << err.c_str());
  REQUIRE(err.isEmpty());
  REQUIRE(isLuaGame());

  blowData = BlowData{};
  blowData.taskType = PROFILE_TASK_TYPE_SHORTBLOWS;
  blowData.targetDurationMs = 1000000;
  blowData.currentlyBlowing = false;
  blowData.pressure = 30.0f;
  blowData.targetPressure = 100;
  blowData.taskNumber = 1;
  blowData.cycleNumber = 1;
  blowData.totalTaskNumber = 1;
  blowData.totalCycleNumber = 1;

  auto runFrames = [&](int n, uint32_t startMs) {
    String frameErr;
    for (int f = 0; f < n; f++) {
      blowData.ms = startMs + (uint32_t)f * 80;  // ~12.5 fps cadence
      blowData.blowStartMs = blowData.ms;
      drawShortBlowGame(&gfxContext, &blowData, &frameErr);
      if (!frameErr.isEmpty()) {
        INFO("frame " << f << " error: " << frameErr.c_str());
        REQUIRE(frameErr.isEmpty());
      }
      blitWorld3DFrame3D();
    }
  };

  // Warmup: lazy allocs (strip buffers, xf pool, recorder, caches) + Lua
  // script compile cache.
  runFrames(40, 1000);

  // Optional line-hook counting window (restored before the timed passes).
  if (getenv("DRAGON_LUAHOOK")) {
    g_hookCounts.clear();
    g_hookOn = true;
    lua_sethook(luaState, luaCountHook, LUA_MASKLINE | LUA_MASKCALL, 0);
    runFrames(20, 500000);
    lua_sethook(luaState, nullptr, 0, 0);
    g_hookOn = false;
    const char* hookOut = getenv("DRAGON_HOOK_OUT");
    dumpHookCounts(hookOut ? hookOut : "dragon_hook_counts.txt");
  }

  // Optional walking phase: shove the player forward so the move-gated
  // world scans and cell caches all execute.
  if (getenv("DRAGON_WALK")) {
    String werr;
    for (int f = 0; f < 40; f++) {
      werr = lua_dostring("px = px + 25", "walk");
      blowData.ms = 700000 + (uint32_t)f * 80;
      drawShortBlowGame(&gfxContext, &blowData, &werr);
      if (!werr.isEmpty()) {
        INFO("walk frame " << f << " error: " << werr.c_str());
        REQUIRE(werr.isEmpty());
      }
      blitWorld3DFrame3D();
    }
    fprintf(stderr, "[dragonlua] walk phase: 40 frames OK\n");
  }

  struct timespec t0, t1;
  // Pass A: normal GC + PC sampling.
  g_profCount.store(0, std::memory_order_relaxed);
  struct sigaction sa;
  struct sigaction savedSa;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_SIGINFO | SA_RESTART;
  sa.sa_sigaction = profSignalHandler;
  sigaction(SIGPROF, &sa, &savedSa);
  struct itimerval it;
  struct itimerval savedIt;
  it.it_interval.tv_sec = 0;
  it.it_interval.tv_usec = 1000;  // 1 ms of CPU per sample
  it.it_value = it.it_interval;
  setitimer(ITIMER_PROF, &it, &savedIt);
  g_profOn.store(true, std::memory_order_relaxed);

  clock_gettime(CLOCK_MONOTONIC, &t0);
  runFrames(frames, 100000);
  clock_gettime(CLOCK_MONOTONIC, &t1);

  g_profOn.store(false, std::memory_order_relaxed);
  setitimer(ITIMER_PROF, &savedIt, nullptr);
  sigaction(SIGPROF, &savedSa, nullptr);
  dumpPcSamples(profOut);
  double msA = (t1.tv_sec - t0.tv_sec) * 1000.0 +
               (t1.tv_nsec - t0.tv_nsec) / 1e6;
  size_t samples = g_profCount.load(std::memory_order_relaxed);
  fprintf(stderr, "[dragonlua] pass A (GC on): %d frames in %.1f ms (%.2f "
                  "ms/frame), %zu PC samples -> %s\n",
          frames, msA, msA / frames, samples, profOut);

  // Pass B: GC stopped — delta vs A bounds GC's share (heap grows; native
  // host RAM absorbs it). Run after A so both passes see a warmed heap.
  lua_gc(luaState, LUA_GCSTOP, 0);
  clock_gettime(CLOCK_MONOTONIC, &t0);
  runFrames(frames, 300000);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  lua_gc(luaState, LUA_GCRESTART, 0);
  int kb = lua_gc(luaState, LUA_GCCOUNT, 0);
  fprintf(stderr, "[dragonlua] lua heap in use: %d KB (after GC-off pass)\n", kb);
  double msB = (t1.tv_sec - t0.tv_sec) * 1000.0 +
               (t1.tv_nsec - t0.tv_nsec) / 1e6;
  fprintf(stderr, "[dragonlua] pass B (GC stopped): %.1f ms (%.2f ms/frame)\n",
          msB, msB / frames);
  fprintf(stderr, "[dragonlua] GC share estimate: %.1f%% of frame time\n",
          100.0 * (msA - msB) / msA);

  REQUIRE(samples > 0);
}