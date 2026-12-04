// gtav - copy-on-write protection of the guest memory queued draws read (see draw_guard.h).

#include "draw_guard.h"

#include <rex/cvar.h>
#include <rex/kernel.h>
#include <rex/logging.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
// Not on the iPhone (12-04): with it the game's pause menu crashed there now and then (a half-built
// Scaleform object; the Mac never did), and the menu opened every time without it; fence copies
// keep the queued draws' data there instead.
#if defined(__APPLE__) && TARGET_OS_IPHONE
#define GTAV_DRAW_GUARD_DEFAULT false
#elif defined(__APPLE__)
#define GTAV_DRAW_GUARD_DEFAULT true
#else
#define GTAV_DRAW_GUARD_DEFAULT false
#endif

REXCVAR_DEFINE_BOOL(gtav_native_draw_guard, GTAV_DRAW_GUARD_DEFAULT, "GTAV",
                    "Write-protect the guest memory of queued draws and save a page's old contents when the "
                    "game writes it before the draw is recorded (no torn meshes); read at start");

namespace gtav::native::draw_guard {
namespace {

constexpr uint32_t kPhysicalSize = 0x20000000;
constexpr uint32_t kPageShift = 12;
constexpr uint32_t kPageSize = 1u << kPageShift;
constexpr uint32_t kPages = kPhysicalSize >> kPageShift;
// The SDK does not watch the first 16 MB through its 7F window (write_watch.cpp): never tracked.
constexpr uint32_t kFirstPage = 0x01000000 >> kPageShift;
#if defined(__APPLE__) && TARGET_OS_IPHONE
constexpr uint32_t kSlots = 4096;  // 16 MB of saved pages
#else
constexpr uint32_t kSlots = 8192;
#endif
constexpr uint32_t kNone = ~0u;

std::once_flag g_init;
bool g_ready = false;

// Per page: the last two frames that read it (frame + 1; 0: none), written by the game's render
// thread only. Read by OnWrite on whichever game thread faults.
std::unique_ptr<std::atomic<uint64_t>[]> g_last, g_prev;
std::unique_ptr<std::atomic<uint64_t>[]> g_armed;  // bit per page: write-protected by Use or Fenced
// Per page: the latest draw of the frame being built whose GPU fence was reached and that reads
// it, as (frame + 1) << 24 | (draw + 1), written by the command processor (Fenced).
std::unique_ptr<std::atomic<uint64_t>[]> g_fenced;
std::unique_ptr<std::atomic<uint8_t>[]> g_saved;   // per page: slots holding it
std::unique_ptr<uint32_t[]> g_head;                 // per page: newest slot, kNone (under g_lock)
std::atomic<uint64_t> g_building{0};                // frame the game is building
std::atomic<uint64_t> g_floor{0};                   // frames below are recorded
// Of the frame being built: how many of its draws had their fence reached, (frame + 1) << 24 | count.
std::atomic<uint64_t> g_fence_count{0};
constexpr uint32_t kDrawBits = 24;
constexpr uint64_t kDrawMask = (uint64_t(1) << kDrawBits) - 1;

struct Slot {
  uint32_t page = 0, next = kNone;
  uint64_t frame = 0;   // saved while this frame was being built
  uint32_t fenced = 0;  // ...after the fences of its first `fenced` draws: those read these bytes too
  bool used = false;
};
std::unique_ptr<Slot[]> g_slots;
std::unique_ptr<uint8_t[]> g_data;  // kSlots pages
std::unique_ptr<uint32_t[]> g_free;
uint32_t g_free_count = 0;
std::atomic<uint32_t> g_held{0};

// OnWrite runs in the SDK's fault handler: a spinlock, no allocation, no blocking calls.
std::atomic_flag g_lock = ATOMIC_FLAG_INIT;
struct SpinLock {
  SpinLock() {
    while (g_lock.test_and_set(std::memory_order_acquire)) {
    }
  }
  ~SpinLock() { g_lock.clear(std::memory_order_release); }
};

std::atomic<uint64_t> g_faults{0}, g_saves{0}, g_drops{0}, g_views{0}, g_runs{0};
constexpr uint32_t kEpochCells = 1u << 16;  // 4 KB pages, folded
std::atomic<uint32_t> g_epochs[kEpochCells];

std::pair<uint32_t, uint32_t> OnWrite(void*, uint32_t physical, uint32_t length, bool) {
  if (physical >= kPhysicalSize || !length) return {physical, length};
  g_faults.fetch_add(1, std::memory_order_relaxed);
  {  // (the written pages' epochs: WriteEpochs)
    const uint32_t a = physical >> 12, b = uint32_t((uint64_t(physical) + length - 1) >> 12);
    for (uint32_t pg = a; pg <= b; pg++) g_epochs[pg & (kEpochCells - 1)].fetch_add(1, std::memory_order_relaxed);
  }
  const uint64_t building = g_building.load(std::memory_order_acquire);
  const uint64_t floor = g_floor.load(std::memory_order_acquire);
  const uint32_t first = physical >> kPageShift;
  const uint32_t last = uint32_t(std::min<uint64_t>((uint64_t(physical) + length - 1) >> kPageShift, kPages - 1));
  const uint8_t* base = REX_KERNEL_MEMORY()->TranslatePhysical(0);
  for (uint32_t p = first; p <= last; p++) {
    g_armed[p >> 6].fetch_and(~(uint64_t(1) << (p & 63)), std::memory_order_acq_rel);
    // The latest frame before the one being built that read the page.
    const uint64_t l = g_last[p].load(std::memory_order_acquire), v = g_prev[p].load(std::memory_order_acquire);
    const uint64_t older = l && l - 1 < building ? l : v;
    const bool for_older = older && older - 1 >= floor && floor < building;
    // A draw of the frame being built that the GPU is done with (its fence was reached): the game
    // may reuse its memory from then on, and the draws after it read the new bytes.
    const uint64_t fenced = g_fenced[p].load(std::memory_order_acquire);
    const uint32_t fenced_draws = uint32_t(fenced & kDrawMask);
    const bool for_fenced = fenced_draws && (fenced >> kDrawBits) == building + 1;
    if (!for_older && !for_fenced) continue;  // recorded already, or a fill before the GPU got there
    SpinLock lock;
    bool have_older = false, have_fenced = false;  // saved earlier while this frame was built
    for (uint32_t s = g_head[p]; s != kNone; s = g_slots[s].next)
      if (g_slots[s].frame == building) have_older = true, have_fenced = have_fenced || g_slots[s].fenced >= fenced_draws;
    if (!(for_older && !have_older) && !(for_fenced && !have_fenced)) continue;  // those are the older bytes
    if (!g_free_count) {
      g_drops.fetch_add(1, std::memory_order_relaxed);
      continue;
    }
    const uint64_t count = g_fence_count.load(std::memory_order_acquire);
    uint32_t covered = (count >> kDrawBits) == building + 1 ? uint32_t(count & kDrawMask) : 0;
    if (for_fenced) covered = std::max(covered, fenced_draws);
    const uint32_t s = g_free[--g_free_count];
    g_slots[s] = {p, g_head[p], building, covered, true};
    std::memcpy(g_data.get() + size_t(s) * kPageSize, base + (size_t(p) << kPageShift), kPageSize);
    g_head[p] = s;
    g_saved[p].fetch_add(1, std::memory_order_release);
    g_held.fetch_add(1, std::memory_order_release);
    g_saves.fetch_add(1, std::memory_order_relaxed);
  }
  return {physical, length};  // unwatch only the pages written
}

void Init() {
  auto* mem = REX_KERNEL_MEMORY();
  if (!mem || !REXCVAR_GET(gtav_native_draw_guard)) return;
  g_last = std::make_unique<std::atomic<uint64_t>[]>(kPages);
  g_prev = std::make_unique<std::atomic<uint64_t>[]>(kPages);
  g_saved = std::make_unique<std::atomic<uint8_t>[]>(kPages);
  g_fenced = std::make_unique<std::atomic<uint64_t>[]>(kPages);
  g_head = std::make_unique<uint32_t[]>(kPages);
  for (uint32_t p = 0; p < kPages; p++) {
    g_last[p].store(0, std::memory_order_relaxed);
    g_prev[p].store(0, std::memory_order_relaxed);
    g_saved[p].store(0, std::memory_order_relaxed);
    g_fenced[p].store(0, std::memory_order_relaxed);
    g_head[p] = kNone;
  }
  g_armed = std::make_unique<std::atomic<uint64_t>[]>(kPages / 64);
  for (uint32_t w = 0; w < kPages / 64; w++) g_armed[w].store(0, std::memory_order_relaxed);
  g_slots = std::make_unique<Slot[]>(kSlots);
  g_data = std::make_unique<uint8_t[]>(size_t(kSlots) * kPageSize);
  g_free = std::make_unique<uint32_t[]>(kSlots);
  for (uint32_t s = 0; s < kSlots; s++) g_free[s] = kSlots - 1 - s;
  g_free_count = kSlots;
  mem->RegisterPhysicalMemoryInvalidationCallback(OnWrite, nullptr);
  g_ready = true;
  REXLOG_INFO("[native] draw guard on: queued draws' guest pages write-protected, {} MB for saved pages",
              (size_t(kSlots) * kPageSize) >> 20);
}

}  // namespace

uint64_t WriteEpochs(uint32_t physical, uint32_t size) {
  if (!size) return 0;
  const uint32_t a = physical >> 12, b = uint32_t((uint64_t(physical) + size - 1) >> 12);
  uint64_t h = 1469598103934665603ull;
  for (uint32_t pg = a; pg <= b; pg++)
    h = (h ^ g_epochs[pg & (kEpochCells - 1)].load(std::memory_order_relaxed)) * 1099511628211ull;
  return h;
}

bool Enabled() {
  std::call_once(g_init, Init);
  return g_ready;
}

void BeginFrame(uint64_t frame) {
  if (g_ready) g_building.store(frame, std::memory_order_release);
}

// Write-protects the pages [first, last] not armed yet; `mark` runs for each page first.
template <typename Mark>
void Arm(uint32_t first, uint32_t last, Mark mark) {
  uint32_t run = kNone;
  auto arm = [&](uint32_t end) {  // pages [run, end)
    REX_KERNEL_MEMORY()->EnablePhysicalMemoryAccessCallbacks(run << kPageShift, (end - run) << kPageShift, true, false);
    g_runs.fetch_add(1, std::memory_order_relaxed);
    run = kNone;
  };
  for (uint32_t p = first; p <= last; p++) {
    mark(p);
    const uint64_t bit = uint64_t(1) << (p & 63);
    if (g_armed[p >> 6].load(std::memory_order_acquire) & bit) {
      if (run != kNone) arm(p);
      continue;
    }
    // Armed before the SDK call: a write landing in between faults and clears it again.
    g_armed[p >> 6].fetch_or(bit, std::memory_order_acq_rel);
    if (run == kNone) run = p;
  }
  if (run != kNone) arm(last + 1);
}

void Use(uint32_t physical, uint32_t size, uint64_t frame) {
  if (!g_ready || !size || physical >= kPhysicalSize) return;
  const uint32_t first = std::max(physical >> kPageShift, kFirstPage);
  const uint32_t last = uint32_t(std::min<uint64_t>((uint64_t(physical) + size - 1) >> kPageShift, kPages - 1));
  const uint64_t tag = frame + 1;
  Arm(first, last, [&](uint32_t p) {
    const uint64_t l = g_last[p].load(std::memory_order_relaxed);
    if (l != tag) {
      if (l < tag) g_prev[p].store(l, std::memory_order_release);
      g_last[p].store(tag, std::memory_order_release);
    }
  });
}

void Fenced(uint32_t physical, uint32_t size, uint64_t frame, uint32_t draw) {
  if (!g_ready || !size || physical >= kPhysicalSize || draw >= kDrawMask) return;
  if (frame != g_building.load(std::memory_order_acquire)) return;  // finished frames: Use covers them
  const uint32_t first = std::max(physical >> kPageShift, kFirstPage);
  const uint32_t last = uint32_t(std::min<uint64_t>((uint64_t(physical) + size - 1) >> kPageShift, kPages - 1));
  const uint64_t tag = (frame + 1) << kDrawBits | (draw + 1);
  Arm(first, last, [&](uint32_t p) {
    uint64_t seen = g_fenced[p].load(std::memory_order_relaxed);
    while (seen < tag && !g_fenced[p].compare_exchange_weak(seen, tag, std::memory_order_acq_rel)) {
    }
  });
  uint64_t seen = g_fence_count.load(std::memory_order_relaxed);
  while (seen < tag && !g_fence_count.compare_exchange_weak(seen, tag, std::memory_order_acq_rel)) {
  }
}

void Recorded(uint64_t frame) {
  if (!g_ready) return;
  const uint64_t floor = frame + 1;
  g_floor.store(floor, std::memory_order_release);
  if (!g_held.load(std::memory_order_acquire)) return;
  SpinLock lock;
  // A page saved while frame W was built serves frames below W, and W's fenced draws: once those
  // are recorded it goes.
  for (uint32_t s = 0; s < kSlots; s++) {
    Slot& slot = g_slots[s];
    if (!slot.used || slot.frame > floor || (slot.frame == floor && slot.fenced)) continue;
    uint32_t* link = &g_head[slot.page];
    while (*link != s) link = &g_slots[*link].next;
    *link = slot.next;
    slot.used = false;
    g_free[g_free_count++] = s;
    g_saved[slot.page].fetch_sub(1, std::memory_order_release);
    g_held.fetch_sub(1, std::memory_order_release);
  }
}

const uint8_t* View(uint32_t physical, uint32_t size, uint64_t frame, uint32_t draw, std::vector<uint8_t>& scratch,
                    bool* copied) {
  const uint8_t* live = REX_KERNEL_MEMORY()->TranslatePhysical(physical);
  if (copied) *copied = false;
  if (!live || !g_ready || !size || !g_held.load(std::memory_order_acquire) || physical >= kPhysicalSize) return live;
  const uint32_t first = physical >> kPageShift;
  const uint32_t last = uint32_t(std::min<uint64_t>((uint64_t(physical) + size - 1) >> kPageShift, kPages - 1));
  bool any = false;
  for (uint32_t p = first; p <= last && !any; p++) any = g_saved[p].load(std::memory_order_acquire) != 0;
  if (!any) return live;
  if (scratch.size() < size) scratch.resize(size);
  std::memcpy(scratch.data(), live, size);
  bool laid = false;
  {
    SpinLock lock;
    for (uint32_t p = first; p <= last; p++) {
      // The oldest page saved after this draw was done with (a later frame was being built, or
      // this one past the draw's fence): the bytes as the draw left them.
      uint32_t best = kNone;
      auto later = [](const Slot& a, const Slot& b) { return a.frame != b.frame ? a.frame > b.frame : a.fenced > b.fenced; };
      for (uint32_t s = g_head[p]; s != kNone; s = g_slots[s].next) {
        const Slot& slot = g_slots[s];
        if ((slot.frame > frame || (slot.frame == frame && draw < slot.fenced)) && (best == kNone || later(g_slots[best], slot)))
          best = s;
      }
      if (best == kNone) continue;
      const uint64_t page_start = uint64_t(p) << kPageShift;
      const uint64_t lo = std::max<uint64_t>(page_start, physical);
      const uint64_t hi = std::min<uint64_t>(page_start + kPageSize, uint64_t(physical) + size);
      std::memcpy(scratch.data() + (lo - physical), g_data.get() + size_t(best) * kPageSize + (lo - page_start),
                  size_t(hi - lo));
      laid = true;
    }
  }
  if (!laid) return live;
  g_views.fetch_add(1, std::memory_order_relaxed);
  if (copied) *copied = true;
  return scratch.data();
}

Stats TakeStats() {
  Stats s;
  s.faults = g_faults.exchange(0, std::memory_order_relaxed);
  s.saved = g_saves.exchange(0, std::memory_order_relaxed);
  s.dropped = g_drops.exchange(0, std::memory_order_relaxed);
  s.views = g_views.exchange(0, std::memory_order_relaxed);
  s.armed_runs = g_runs.exchange(0, std::memory_order_relaxed);
  s.held = g_held.load(std::memory_order_relaxed);
  return s;
}

}  // namespace gtav::native::draw_guard
