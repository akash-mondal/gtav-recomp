// gtav - frame-rate limit (--gtav_fps_limit).
//
// The game paces itself in sub_827B5878: while less than N/60 s (N = the int at 0x8391D9D4,
// 2 on the 360) passed since the last frame (timebase), it sleeps. N <= 0 skips the wait.
// --gtav_fps_limit=30 (default) leaves the game's limiter alone; any other value sets N = 0
// and, unless 0 (uncapped), paces frames here to that rate instead. The game itself is not
// the only limit: with the emulated GPU's vblank at 60 Hz (--vsync=true) other waits still
// tie it to the display, so uncapped play also wants --vsync=false.

#include "linux_threads.h"

#include <rex/chrono/clock.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/input/mnk/mnk_input_driver.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <iterator>
#include <cstring>
#include <cstdint>
#include <thread>
#if defined(__APPLE__)
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#endif

#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#endif

REXCVAR_DEFINE_INT32(gtav_fps_limit, 0, "GTAV",
                     "Frame-rate limit: 30 = the game's own limiter, 0 = uncapped, other = that rate");
REXCVAR_DEFINE_BOOL(gtav_vehicle_30fps, true, "GTAV",
                    "In vehicles, run at the Xbox's 30 fps (the game's own limiter): the driving and flying "
                    "handling is tuned for it and too fast/twitchy above (issue #12). On foot the limit applies");
REXCVAR_DEFINE_BOOL(gtav_timestep_nudge, false, "GTAV",
                    "Keep the frame timestep out of a narrow band around 1/60 s: there the vehicle handling "
                    "runs ~50% faster (#12). Off: the drive test showed the real 60 Hz pacing, not the timestep value, is the trigger");
REXCVAR_DEFINE_INT32(gtav_vehicle_fps, 72, "GTAV",
                     "Frame rate in vehicles when gtav_vehicle_30fps is on: 30 = the game's own limiter (the Xbox). "
                     "Any rate the sleep limiter holds, away from ~60, drives like 30 (drive tests 11-21: 29-55 and "
                     "65-120 fps match; ~60 is ~50% faster, unlimited ~8%). 72: half a 144 Hz display, held on a base M5");
REXCVAR_DEFINE_INT32(gtav_vehicle_fps_low, 48, "GTAV",
                     "Vehicles: the steady rate used while the game cannot hold gtav_vehicle_fps (never the "
                     "~60 fps band where the handling runs ~50% fast; 48 = a third of 144 Hz)");
REXCVAR_DEFINE_INT32(gtav_fps_catchup, 1, "GTAV",
                     "Frame-rate limit: frames the game may run early to get back on schedule after a long one "
                     "(keeps the display's queued frame; 0: none)");
REXCVAR_DEFINE_INT32(gtav_main_thread_importance, 0, "GTAV",
                     "macOS: scheduling precedence of the game's main thread over its other threads "
                     "(THREAD_PRECEDENCE_POLICY importance; 0: as the system decides)");
REXCVAR_DEFINE_BOOL(gtav_audio_unsync, true, "GTAV",
                    "Above 30 fps: stop the audio update waiting for the next 16 ms audio frame "
                    "(otherwise the game cannot exceed 62.5 fps)");
REXCVAR_DEFINE_BOOL(gtav_clock_carry, true, "GTAV",
                    "Above 30 fps: keep the fraction of a millisecond the game clocks drop every frame "
                    "(they ran slow, and stopped in slow motion: Mission Failed never moved on)");
REXCVAR_DEFINE_BOOL(gtav_no_power_throttling, true, "GTAV",
                    "Windows: opt out of power throttling (EcoQoS / efficiency cores, ignored timer "
                    "resolution) while the window is hidden, minimized or in the background");

namespace {

constexpr uint32_t kFrameIntervalVblanks = 0x8391D9D4;  // N: frame time in 1/60 s units
// The audio update (sub_831D8A68, run by the thread in sub_82488170 that the main loop waits on
// every frame) polls up to 1 s for the audio engine's next frame (768 samples at 48 kHz = 16 ms);
// the main loop therefore never exceeds 62.5 fps. When that poll times out the game sets this
// byte and stops waiting from then on: its own no-audio-sync fallback, set here instead.
constexpr uint32_t kAudioSyncTimedOut = 0x83D0D4CD;

void Store32(uint8_t* base, uint32_t addr, int32_t value) {
  uint8_t* p = base + addr;
  p[0] = uint8_t(uint32_t(value) >> 24), p[1] = uint8_t(value >> 16), p[2] = uint8_t(value >> 8);
  p[3] = uint8_t(value);
}

#ifdef _WIN32
// Windows rounds every host sleep (this limiter's and the guest's) up to the 15.6 ms system tick
// unless the process asks for 1 ms; at 60 fps that alone costs whole frames.
const bool g_timer_resolution = [] { return timeBeginPeriod(1) == TIMERR_NOERROR; }();

// Windows 11 power throttling: a process whose windows are hidden or minimized (or just not in
// front) may get EcoQoS (efficiency cores on hybrid CPUs, lower clocks) and has its timer
// resolution request ignored, so every guest sleep rounds up to 15.6 ms again. Opt out of both
// (--gtav_no_power_throttling; checked every frame so an A/B can flip it in one run).
void ApplyPowerThrottling() {
  static int applied = -1;
  int off = REXCVAR_GET(gtav_no_power_throttling) ? 1 : 0;
  if (off == applied) return;
  applied = off;
  PROCESS_POWER_THROTTLING_STATE state = {};
  state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  state.ControlMask =
      off ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION : 0;
  state.StateMask = 0;  // with ControlMask 0: the system decides again
  SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
}
#else
void ApplyPowerThrottling() {}
#endif

// fwTimer::Update (sub_8352BEC8) turns the timebase delta since the last frame (u64 at 0x83DDDF90,
// times the float at 0x820C9A00) into the frame timestep. Measured with the drivetest command: every
// sleep-limited rate from 29 to 120 fps accelerates like 30 fps except within ~0.4 ms of 16.67 ms
// (60 fps: +50%; 59 / 61 fps, frames partly in the band: +5-8%; uncapped: +8%). Before the update
// runs, a delta in the band is moved just outside it by shifting the stored last timebase; the
// difference is paid back on later frames, so the game clock loses nothing.
constexpr uint32_t kTimerLastTicks = 0x83DDDF90, kTimerTickScale = 0x820C9A00;
uint64_t Load64(const uint8_t* base, uint32_t a) { uint64_t v; std::memcpy(&v, base + a, 8); return __builtin_bswap64(v); }
void Store64(uint8_t* base, uint32_t a, uint64_t v) { v = __builtin_bswap64(v); std::memcpy(base + a, &v, 8); }
float LoadF32(const uint8_t* base, uint32_t a) { uint32_t v; std::memcpy(&v, base + a, 4); return std::bit_cast<float>(__builtin_bswap32(v)); }
double g_timestep_debt = 0;  // seconds the game clock is behind real time (+) from nudges
uint64_t g_timestep_nudged = 0;

void NudgeTimestep(uint8_t* base) {
  constexpr double kSixty = 1.0 / 60.0, kLo = kSixty - 0.00045, kHi = kSixty + 0.00045;
  const uint64_t last = Load64(base, kTimerLastTicks);
  const double scale = LoadF32(base, kTimerTickScale);
  if (!last || scale <= 0) return;
  const uint64_t now = rex::chrono::Clock::QueryGuestTickCount();
  if (now <= last) return;
  const double dt = double(now - last) * scale;
  if (dt > 0.1) return;  // loading / pause: leave it
  double target = dt;
  if (dt > kLo && dt < kHi) {
    target = g_timestep_debt > 0 ? kHi + 0.00005 : kLo - 0.00005;
    ++g_timestep_nudged;
  } else if (g_timestep_debt != 0) {  // pay back, up to 1 ms a frame, without entering the band
    double t = dt + std::clamp(g_timestep_debt, -0.001, 0.001);
    if (!(t > kLo && t < kHi) && t > 0.001) target = t;
  }
  if (target == dt) return;
  g_timestep_debt += dt - target;
  // The update reads mftb itself a moment later: shifting "last" moves its delta by the same amount.
  const int64_t shift = int64_t((dt - target) / scale);
  Store64(base, kTimerLastTicks, last + uint64_t(shift));
}

// Vehicles: gtav_vehicle_fps while the game holds it, else gtav_vehicle_fps_low. Each frame's work
// (from the end of the previous frame's wait to this call) is measured: when most of the last
// second's frames could not have made the higher rate, the lower one for at least 3 s; back up
// when the work fits it with room to spare (a rate the game keeps missing sits near 60 fps, where
// the handling runs fast, and paces unevenly).
std::chrono::steady_clock::time_point g_work_start{};
double g_work_ms[64] = {};
uint32_t g_work_n = 0;
bool g_vehicle_low = false;
std::chrono::steady_clock::time_point g_low_since{};
int32_t VehicleRate() {
  const int32_t high = REXCVAR_GET(gtav_vehicle_fps), low = REXCVAR_GET(gtav_vehicle_fps_low);
  if (high <= 0 || low <= 0 || low >= high) return high;
  const uint32_t n = std::min<uint32_t>(g_work_n, 64);
  if (n < 32) return g_vehicle_low ? low : high;
  uint32_t over = 0, roomy = 0;
  const double high_ms = 1000.0 / high;
  for (uint32_t i = 0; i < n; i++) over += g_work_ms[i] > high_ms * 0.97, roomy += g_work_ms[i] < high_ms * 0.8;
  const auto now = std::chrono::steady_clock::now();
  if (!g_vehicle_low && over > n / 4) g_vehicle_low = true, g_low_since = now;
  else if (g_vehicle_low && roomy > n * 9 / 10 && now - g_low_since > std::chrono::seconds(3)) g_vehicle_low = false;
  return g_vehicle_low ? low : high;
}

#if defined(__APPLE__) && defined(__aarch64__)
// GTAV_HITCH_STACKS=1 (diagnostic): a watchdog samples the main thread's call stack every 2 ms
// while a frame runs past 18 ms, and logs where a frame over 22 ms spent it (symbols by dladdr).
struct HitchWatch {
  std::atomic<int64_t> frame_start_us{0};
  std::atomic<uint64_t> frame_id{0};
  mach_port_t thread = MACH_PORT_NULL;
  uintptr_t stack_lo = 0, stack_hi = 0;
  std::mutex mutex;
  std::vector<std::vector<uintptr_t>> samples;  // this frame's
  uint64_t sampled_frame = 0;
  static int64_t NowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }
  void Sample() {
    if (thread_suspend(thread) != KERN_SUCCESS) return;
    arm_thread_state64_t st;
    mach_msg_type_number_t n = ARM_THREAD_STATE64_COUNT;
    std::vector<uintptr_t> pcs;
    if (thread_get_state(thread, ARM_THREAD_STATE64, reinterpret_cast<thread_state_t>(&st), &n) == KERN_SUCCESS) {
      pcs.push_back(uintptr_t(arm_thread_state64_get_pc(st)));
      pcs.push_back(uintptr_t(arm_thread_state64_get_lr(st)));
      uintptr_t fp = uintptr_t(arm_thread_state64_get_fp(st));
      for (int i = 0; i < 48 && fp >= stack_lo && fp + 16 <= stack_hi && (fp & 7) == 0; i++) {
        const uintptr_t next = reinterpret_cast<uintptr_t*>(fp)[0], lr = reinterpret_cast<uintptr_t*>(fp)[1];
        pcs.push_back(lr & 0x0000FFFFFFFFFFFFull);
        if (next <= fp) break;
        fp = next;
      }
    }
    thread_resume(thread);
    std::lock_guard lock(mutex);
    samples.push_back(std::move(pcs));
  }
  void Run() {
    for (;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      const int64_t start = frame_start_us.load();
      if (!start || thread == MACH_PORT_NULL) continue;
      if (NowUs() - start > 18000) {
        const uint64_t id = frame_id.load();
        {
          std::lock_guard lock(mutex);
          if (sampled_frame != id) samples.clear(), sampled_frame = id;
        }
        Sample();
      }
    }
  }
  static std::string Name(uintptr_t pc) {
    Dl_info info;
    if (dladdr(reinterpret_cast<void*>(pc), &info) && info.dli_sname)
      return fmt::format("{}+{:X}", info.dli_sname, pc - uintptr_t(info.dli_saddr));
    if (dladdr(reinterpret_cast<void*>(pc), &info) && info.dli_fname) {
      const char* f = std::strrchr(info.dli_fname, '/');
      return fmt::format("{}+{:X}", f ? f + 1 : info.dli_fname, pc - uintptr_t(info.dli_fbase));
    }
    return fmt::format("{:X}", pc);
  }
  // At the start of each frame (the main thread): the last frame's report if it was long.
  void FrameStart() {
    const int64_t now = NowUs(), start = frame_start_us.load();
    if (thread == MACH_PORT_NULL) {
      thread = pthread_mach_thread_np(pthread_self());
      stack_hi = uintptr_t(pthread_get_stackaddr_np(pthread_self()));
      stack_lo = stack_hi - pthread_get_stacksize_np(pthread_self());
      std::thread([this] { Run(); }).detach();
    }
    if (start && now - start > 22000) {
      std::vector<std::vector<uintptr_t>> got;
      {
        std::lock_guard lock(mutex);
        if (sampled_frame == frame_id.load()) got.swap(samples);
      }
      std::map<std::string, int> stacks;
      for (const auto& pcs : got) {
        std::string line;
        int kept = 0;
        for (size_t i = 0; i < pcs.size() && kept < 12; i++) {
          const std::string name = Name(pcs[i]);
          // (the waits' own system frames say nothing: who waits does)
          if (name.rfind("__psynch", 0) == 0 || name.rfind("_pthread", 0) == 0 || name.rfind("_ZNSt3__1", 0) == 0 ||
              name.rfind("swtch_pri", 0) == 0 || name.rfind("cthread_yield", 0) == 0)
            continue;
          line += (kept++ ? " < " : "") + (name.size() > 90 ? name.substr(0, 90) : name);
        }
        stacks[line]++;
      }
      std::string out;
      for (const auto& [line, count] : stacks) out += fmt::format("\n    {}x {}", count, line);
      REXLOG_INFO("[hitch] game frame {:.1f} ms, {} samples:{}", (now - start) / 1000.0, got.size(), out);
    }
    frame_id++;
    frame_start_us = now;
  }
};
HitchWatch* g_hitch_watch = std::getenv("GTAV_HITCH_STACKS") ? new HitchWatch : nullptr;
#endif
#if defined(__APPLE__)
// The main thread's scheduling precedence over the title's ~20 other threads (all user-interactive
// QoS): with more busy threads than performance cores, a frame of the main thread could wait or
// run on an efficiency core. GTAV_MAIN_PRIO_AB=N (test): flips between 0 and N every 600 frames and
// logs each side's long frames.
struct MainPriority {
  int32_t importance = REXCVAR_GET(gtav_main_thread_importance);
  int32_t ab = std::getenv("GTAV_MAIN_PRIO_AB") ? std::atoi(std::getenv("GTAV_MAIN_PRIO_AB")) : 0;
  int32_t applied = -1;
  uint64_t frames = 0;
  uint32_t n[2] = {}, slow[2] = {}, slower[2] = {};
  std::chrono::steady_clock::time_point last{};
  void Apply(int32_t value) {
    if (value == applied) return;
    applied = value;
    thread_precedence_policy_data_t policy{value};
    thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_PRECEDENCE_POLICY,
                      reinterpret_cast<thread_policy_t>(&policy), THREAD_PRECEDENCE_POLICY_COUNT);
  }
  void Frame() {
    const auto now = std::chrono::steady_clock::now();
    if (!ab) {
      Apply(REXCVAR_GET(gtav_main_thread_importance));
      return;
    }
    const int side = int((frames / 600) & 1);
    if (last.time_since_epoch().count() && frames % 600 > 5) {
      const double ms = std::chrono::duration<double, std::milli>(now - last).count();
      n[side]++, slow[side] += ms > 17.0, slower[side] += ms > 22.0;
    }
    last = now;
    Apply(side ? ab : 0);
    if (++frames % 7200 == 0) {
      REXLOG_INFO("[prio] main thread importance 0: {} frames, {} over 17 ms, {} over 22 ms | {}: {} frames, {} over 17 ms, {} over 22 ms",
                  n[0], slow[0], slower[0], ab, n[1], slow[1], slower[1]);
      n[0] = n[1] = slow[0] = slow[1] = slower[0] = slower[1] = 0;
    }
  }
};
MainPriority* g_main_priority = nullptr;
#endif
// fwTimer::Update keeps eight clocks (GET_GAME_TIMER's among them), each {+0 time ms, +4 frame
// count, +8 previous time, +12 step s, +16 step ms, +20 1/step}, and advances a clock's time by
// -fctiwz(step * -1000.0f): the fraction of a millisecond is dropped every frame. At the 360's 30 fps
// that is small; uncapped every clock runs slow (144 fps: 6.94 ms frames count 6, ~13%) and in slow
// motion, where a scaled step is under 1 ms, the clocks stop. Mission Failed slows time and waits on
// the game timer, so above 30 fps it never moved on (WASTED was the script timers' version, #21,
// script_timer_fix.cpp). Each clock the update advanced (frame count +1, time + the truncated step)
// gets its dropped fraction carried and added back once it reaches a whole millisecond.
constexpr uint32_t kClockBase = 0x83DE0000;
constexpr uint32_t kClocks[] = {kClockBase - 9408, kClockBase - 9296, kClockBase - 9268, kClockBase - 9240,
                                kClockBase - 9212, kClockBase - 9184, kClockBase - 9124, kClockBase - 9092};
constexpr uint32_t kClockMinusMs = 0x8201CD20;  // float -1000.0, the factor the update truncates
constexpr size_t kNumClocks = std::size(kClocks);
uint32_t Load32(const uint8_t* base, uint32_t a) { uint32_t v; std::memcpy(&v, base + a, 4); return __builtin_bswap32(v); }
float g_clock_carry[kNumClocks] = {};
uint32_t g_carried_ms = 0;  // added to the game timer since the last LogClockRate line

struct ClockSnapshot {
  uint32_t time[kNumClocks], frames[kNumClocks];
};
ClockSnapshot SnapshotClocks(const uint8_t* base) {
  ClockSnapshot s;
  for (size_t i = 0; i < kNumClocks; i++) s.time[i] = Load32(base, kClocks[i]), s.frames[i] = Load32(base, kClocks[i] + 4);
  return s;
}
// Every 3000 updates: how far the game clock (GET_GAME_TIMER's) moved against real time, and how
// much of that the carry added. At time scale 1 the two should match; without the carry the clock
// lagged by the dropped fractions.
void LogClockRate(const uint8_t* base) {
  using clock = std::chrono::steady_clock;
  static uint32_t updates = 0, game_start = 0;
  static clock::time_point real_start;
  const uint32_t game = Load32(base, kClockBase - 9240);
  if (updates++ == 0) {
    game_start = game, real_start = clock::now(), g_carried_ms = 0;
    return;
  }
  if (updates < 3000) return;
  const double real_ms = std::chrono::duration<double, std::milli>(clock::now() - real_start).count();
  REXLOG_INFO("[clock] game timer +{} ms in {:.0f} ms real over {} frames ({} ms carried)", game - game_start, real_ms,
              updates - 1, g_carried_ms);
  updates = 0;
  g_carried_ms = 0;
}
void CarryClocks(uint8_t* base, const ClockSnapshot& before) {
  static const bool factor_ok = [&] {  // the build this was read from
    const bool ok = LoadF32(base, kClockMinusMs) == -1000.0f;
    if (!ok) REXLOG_WARN("[clock] carry off: the factor at {:08X} is not -1000", kClockMinusMs);
    return ok;
  }();
  if (!factor_ok) return;
  LogClockRate(base);
  for (size_t i = 0; i < kNumClocks; i++) {
    const uint32_t a = kClocks[i];
    const uint32_t time = Load32(base, a);
    // The game's product in single precision, so the carry is exactly what fctiwz dropped.
    const float ms = -(LoadF32(base, a + 12) * -1000.0f);
    if (Load32(base, a + 4) != before.frames[i] + 1 || !(ms > 0.0f && ms < 1000.0f) ||
        time - before.time[i] != uint32_t(std::trunc(ms))) {
      g_clock_carry[i] = 0.0f;  // not advanced normally this frame (paused, reset): start over
      continue;
    }
    float& carry = g_clock_carry[i];
    carry += ms - std::trunc(ms);
    if (carry >= 1.0f) {
      const uint32_t extra = uint32_t(carry);
      carry -= float(extra);
      Store32(base, a, int32_t(time + extra));
      if (a == kClockBase - 9240) g_carried_ms += extra;
    }
  }
}

}  // namespace

void ApplyDrawDistances(PPCContext& ctx, uint8_t* base);  // pc_controls.cpp

REX_EXTERN(__imp__sub_827B5878);
REX_HOOK_RAW(sub_827B5878) {
  gtav::linux_threads::Note(gtav::linux_threads::kMain);
  ApplyDrawDistances(ctx, base);
#if defined(__APPLE__) && defined(__aarch64__)
  if (g_hitch_watch) g_hitch_watch->FrameStart();
#endif
#if defined(__APPLE__)
  if (!g_main_priority) g_main_priority = new MainPriority;
  g_main_priority->Frame();
#endif
  {  // (the frame's work: since the end of the last frame's wait)
    const auto now = std::chrono::steady_clock::now();
    if (g_work_start.time_since_epoch().count())
      g_work_ms[g_work_n++ % 64] = std::chrono::duration<double, std::milli>(now - g_work_start).count();
  }
  struct WorkMark {
    ~WorkMark() { g_work_start = std::chrono::steady_clock::now(); }
  } work_mark;
  ApplyPowerThrottling();
  int32_t limit = REXCVAR_GET(gtav_fps_limit);
  if (REXCVAR_GET(gtav_vehicle_30fps)) {
    // The player's context comes from the game (pc_controls.cpp, also without keyboard/mouse).
    using C = rex::input::mnk::InputContext;
    switch (rex::input::mnk::GetGameplayContext()) {
      case C::kCar: case C::kBike: case C::kBicycle: case C::kBoat: case C::kAircraft: case C::kSub:
        // (never 56-64: at ~60 fps the handling runs ~50% fast; see gtav_vehicle_fps)
        limit = VehicleRate();
        if (limit <= 0 || (limit > 55 && limit < 65)) limit = 30;
        if (REXCVAR_GET(gtav_fps_limit) > 0 && REXCVAR_GET(gtav_fps_limit) < limit) limit = REXCVAR_GET(gtav_fps_limit);
        break;
      default: break;
    }
  }
  if (limit == 30) {
    Store32(base, kFrameIntervalVblanks, 2);  // the 360's value (also after a switch from another limit)
    __imp__sub_827B5878(ctx, base);
    return;
  }
  Store32(base, kFrameIntervalVblanks, 0);
  if (REXCVAR_GET(gtav_audio_unsync)) base[kAudioSyncTimedOut] = 1;
  __imp__sub_827B5878(ctx, base);
  if (limit <= 0) return;
  using clock = std::chrono::steady_clock;
  static clock::time_point next = clock::now();
  auto period = std::chrono::nanoseconds(1000000000 / limit);
  auto now = clock::now();
  if (next > now) std::this_thread::sleep_until(next);
  // After a long frame, up to gtav_fps_catchup frames are run early to get back on the schedule:
  // the display keeps a frame or two queued (Metal presents each at its 1/limit slot), and the
  // schedule kept means that queue still covers the next long frame (0: no catch-up, the queue
  // shrinks by every overrun until frames go on screen late).
  const auto catchup = period * std::clamp(REXCVAR_GET(gtav_fps_catchup), 0, 3);
  next = std::max(next + period, clock::now() - catchup);
}

REX_EXTERN(__imp__sub_8352BEC8);
REX_HOOK_RAW(sub_8352BEC8) {
  if (REXCVAR_GET(gtav_timestep_nudge)) NudgeTimestep(base);
  if (!REXCVAR_GET(gtav_clock_carry)) {
    __imp__sub_8352BEC8(ctx, base);
    return;
  }
  const ClockSnapshot before = SnapshotClocks(base);
  __imp__sub_8352BEC8(ctx, base);
  CarryClocks(base, before);
}
