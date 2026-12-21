// malloc without devkitA64's forced 32-byte alignment. Its newlib malloc hands every request over
// 31 bytes to _memalign_r(32, n), which asks _malloc_r for n + 64 and frees the misaligned head and
// the tail it cuts off: a 48- or 64-byte free chunk wedged between live blocks per allocation. Over
// a session the free lists fill with them, and every _malloc_r and _free_r walks longer bins under
// newlib's one heap lock. The frame worker's Dawn objects (a 664-byte RenderPassEncoder per render
// pass) went from 4% to 47% of its core in allocator code over ten races (test 17,
// docs/RR-PERFORMANCE-2026-10.md), and the game thread and the GX worker queued on the lock behind it.
// _malloc_r's own blocks are 16-byte aligned: alignof(max_align_t) on AArch64, and what calloc and
// realloc already return. Aligned new, memalign and aligned_alloc still go to _memalign_r.
// Linked with -Wl,--wrap=malloc (GraphicsLink.cmake), unless KARTPAD_HEAP_GUARD wraps it instead.
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
#include <switch.h>
#include <sys/reent.h>

void* _malloc_r(struct _reent*, size_t);

// Names the functions on a stack that is nearly used up (a recursion without end shows as a repeating pattern); a
// crash on a full stack cannot report anything by itself.
extern char _start[];
void prime_log_raw(const char* text, size_t length);
static void ReportFullStack(uintptr_t sp) {
  static int once;
  if (__atomic_exchange_n(&once, 1, __ATOMIC_SEQ_CST)) return;
  static char text[8192];
  size_t n = (size_t)snprintf(text, sizeof text, "\n[CRASH] stack nearly full, return addresses:");
  for (const uintptr_t* p = (const uintptr_t*)sp; n < sizeof text - 24 && p < (const uintptr_t*)sp + 8192; ++p)
    if (*p - (uintptr_t)_start < 0x4194cb0 && !(*p & 3)) n += (size_t)snprintf(text + n, sizeof text - n, " +%lx", *p - (uintptr_t)_start);
  text[n++] = '\n';
  prime_log_raw(text, n);
}

// Per-thread stock of freed small blocks (build 33). Every thread took newlib's one heap lock for every malloc and
// free, about 800,000 times a second; with two shader translation workers the threads waited on it for 8 s of every
// 5 s in all (one wait 1.7 s) and each shader took three times as long. A thread now keeps up to 32 freed blocks of
// each size up to 1 KiB (at most 256 KiB in all) and reuses them without the lock. The blocks stay in use as far
// as newlib knows; they go back to it when the stock is full and when the thread ends. A block's size is read from
// newlib's chunk header (the word before it: size | flags); prime_switch_heap_cache_start checks that layout first.
// perf.cfg heap_cache 0 turns it off.
void _free_r(struct _reent*, void*);
void* _calloc_r(struct _reent*, size_t, size_t);
enum { kTcClasses = 65, kTcPerClass = 32, kTcBytes = 256 << 10 };
typedef struct {
  void* head[kTcClasses];
  uint16_t count[kTcClasses];
  uint32_t bytes;
} TCache;
static s32 g_tcSlot = -1;
static int g_tcOn;

static inline size_t tc_need(size_t n) { return n + 8 + 15 < 32 ? 32 : (n + 8 + 15) & ~(size_t)15; }

static void tc_release(void* value) {
  TCache* t = (TCache*)value;
  if (!t) return;
  for (int i = 0; i < kTcClasses; ++i)
    for (void* p = t->head[i]; p;) {
      void* next = *(void**)p;
      _free_r(_REENT, p);
      p = next;
    }
  _free_r(_REENT, t);
}

static inline TCache* tc_get(void) {
  if (!__atomic_load_n(&g_tcOn, __ATOMIC_ACQUIRE)) return NULL;
  TCache* t = (TCache*)threadTlsGet(g_tcSlot);
  if (!t) {
    t = (TCache*)_calloc_r(_REENT, 1, sizeof *t);
    if (t) threadTlsSet(g_tcSlot, t);
  }
  return t;
}

void* __wrap_malloc(size_t n) {
  const uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
  const Thread* self = threadGetSelf();
  if (self && sp - (uintptr_t)self->stack_mirror < 0x18000) ReportFullStack(sp);
  if (n <= 1024 - 8) {
    TCache* t = tc_get();
    if (t) {
      const size_t idx = tc_need(n) >> 4;
      void* p = t->head[idx];
      if (p) {
        t->head[idx] = *(void**)p;
        t->count[idx]--;
        t->bytes -= (uint32_t)(idx << 4);
        return p;
      }
    }
  }
  return _malloc_r(_REENT, n);
}

void __wrap_free(void* p) {
  if (!p) return;
  TCache* t = tc_get();
  if (t) {
    const size_t head = ((const size_t*)p)[-1];
    const size_t size = head & ~(size_t)7;
    if (!(head & 2) && size >= 32 && size <= 1024 && !(size & 15)) {  // 2: a block of its own mapping
      const size_t idx = size >> 4;
      if (t->count[idx] < kTcPerClass && t->bytes + size <= kTcBytes) {
        *(void**)p = t->head[idx];
        t->head[idx] = p;
        t->count[idx]++;
        t->bytes += (uint32_t)size;
        return;
      }
    }
  }
  _free_r(_REENT, p);
}

// Called once from main after perf.cfg is read; before that every thread goes to newlib directly.
void prime_switch_heap_cache_start(int wanted) {
  static const size_t sizes[] = {1, 8, 24, 25, 40, 100, 255, 500, 1000, 1016};
  void* blocks[sizeof sizes / sizeof sizes[0]];
  int ok = 1;
  for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
    blocks[i] = _malloc_r(_REENT, sizes[i]);
    const size_t head = blocks[i] ? ((const size_t*)blocks[i])[-1] : 0;
    const size_t size = head & ~(size_t)7;
    // reuse hands a block of exactly tc_need(n) bytes to a request of n: newlib must size them the same way
    if (!blocks[i] || ((uintptr_t)blocks[i] & 15) || (head & 2) || size < tc_need(sizes[i]) || size >= tc_need(sizes[i]) + 32)
      ok = 0;
  }
  for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; ++i)
    if (blocks[i]) _free_r(_REENT, blocks[i]);
  if (ok && wanted) g_tcSlot = threadTlsAlloc(tc_release);
  const int on = ok && wanted && g_tcSlot >= 0;
  printf("[heap] per-thread block reuse %s%s\n", on ? "on" : "off",
         !ok ? " (newlib's block layout is not the expected one)" : !wanted ? " (perf.cfg heap_cache 0)" : g_tcSlot < 0 ? " (no thread slot)" : "");
  __atomic_store_n(&g_tcOn, on, __ATOMIC_RELEASE);
}

// Time spent waiting for newlib's one heap lock (build 33: two shader translation workers made each shader three
// times slower; this shows whether they queue on the heap). Logged every 5 s by StatusThread (main_switch.cpp).
void __real___malloc_lock(struct _reent*);
static uint64_t g_heapCalls, g_heapWaits, g_heapWaitTicks, g_heapMaxTicks;
void __wrap___malloc_lock(struct _reent* r) {
  const uint64_t t0 = armGetSystemTick();
  __real___malloc_lock(r);
  const uint64_t dt = armGetSystemTick() - t0;
  __atomic_add_fetch(&g_heapCalls, 1, __ATOMIC_RELAXED);
  if (dt > 96) {  // over 5 us: another thread held it
    __atomic_add_fetch(&g_heapWaits, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_heapWaitTicks, dt, __ATOMIC_RELAXED);
    uint64_t max = __atomic_load_n(&g_heapMaxTicks, __ATOMIC_RELAXED);
    while (dt > max && !__atomic_compare_exchange_n(&g_heapMaxTicks, &max, dt, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
  }
}
void prime_switch_heap_report(void) {
  const uint64_t calls = __atomic_exchange_n(&g_heapCalls, 0, __ATOMIC_RELAXED);
  const uint64_t waits = __atomic_exchange_n(&g_heapWaits, 0, __ATOMIC_RELAXED);
  const uint64_t ticks = __atomic_exchange_n(&g_heapWaitTicks, 0, __ATOMIC_RELAXED);
  const uint64_t max = __atomic_exchange_n(&g_heapMaxTicks, 0, __ATOMIC_RELAXED);
  printf("[heap] lock over 5 s: %llu takes, %llu waited, %.1f ms waiting in all, longest %.2f ms\n",
         (unsigned long long)calls, (unsigned long long)waits, (double)ticks / 19200.0, (double)max / 19200.0);
}
