// gtav - guards for guest code that dereferences objects the recompiled game can reach in a state
// the console never shows it (timing differs from the 360), where the 360 itself would crash.

#include <rex/hook.h>
#include <rex/logging.h>

#include <atomic>
#include <cstdint>
#include <mutex>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

namespace {

uint32_t be32(const uint8_t* base, uint32_t addr) {
  const uint8_t* p = base + addr;
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

#if defined(__APPLE__) && defined(__aarch64__)  // Mac and iPhone (the iPhone crashed opening the pause menu, 12-02)
// The UI heap can be used by both the main and movie threads. Some of its
// callers skip the guest critical section. Protect the entire bin operation,
// including the unlink/split/insert sequence, rather than individual stores
// to the circular list. These routines operate on heap metadata without
// waiting on a guest critical section or calling the movie interpreter.
std::mutex g_ui_heap_mutex;
#endif

}  // namespace

// #3 (Windows, Mission Failed in the prologue): crash.txt read guest 0x000000E4 with
// LR 0x8282C59C. sub_8282C548 walks a list of objects and calls sub_8281E5F0(object, r29) on
// each; sub_8281E5F0 calls the object's virtual function at vtable +228 (slot 57). The object had
// vtable 0: its memory was already cleared (destroyed while still listed). A cleared object is no
// object any more, so it is skipped instead of calling through address 0.
REX_EXTERN(__imp__sub_8281E5F0);
REX_HOOK_RAW(sub_8281E5F0) {
  const uint32_t object = ctx.r3.u32;
  if (object >= 0x10000 && be32(base, object) == 0) {
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 8)
      REXLOG_WARN("[guard] sub_8281E5F0: object {:08X} has no vtable (cleared while listed), skipped; lr {:08X}",
                  object, uint32_t(ctx.lr));
    return;
  }
  __imp__sub_8281E5F0(ctx, base);
}

#if defined(__APPLE__) && defined(__aarch64__)  // Mac and iPhone (the iPhone crashed opening the pause menu, 12-02)
// TU27 heap entry points that allocate, release, or resize a block in the
// same free lists. Keep the lock at this level, below the optional guest lock.
#define GTAV_LOCK_UI_HEAP(name)            \
  REX_EXTERN(__imp__##name);               \
  REX_HOOK_RAW(name) {                     \
    std::lock_guard lock(g_ui_heap_mutex); \
    __imp__##name(ctx, base);              \
  }

GTAV_LOCK_UI_HEAP(sub_8360C2A8)
GTAV_LOCK_UI_HEAP(sub_8360C330)
GTAV_LOCK_UI_HEAP(sub_8360C480)
GTAV_LOCK_UI_HEAP(sub_8360C5D8)
GTAV_LOCK_UI_HEAP(sub_8360C668)
GTAV_LOCK_UI_HEAP(sub_8360C790)
GTAV_LOCK_UI_HEAP(sub_8360CA00)
GTAV_LOCK_UI_HEAP(sub_8360CB68)

#undef GTAV_LOCK_UI_HEAP
#endif
