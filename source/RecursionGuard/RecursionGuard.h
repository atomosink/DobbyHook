#pragma once

#include <stddef.h>
#include <stdint.h>
#include "InterceptEntry.h"

// Per-thread recursion guard for inline hooks (TLS frame stack).
//
// Every hook entry is patched once to jump into a per-entry `enter_stub`
// (4-byte near branch, so the single-store atomic entry patch is preserved).
// The stub logic is generated as machine code (no C helper calls on the hot
// path): it reads the thread's frame stack (via a one-instruction TLS base
// access), checks whether the target address is already executing on the
// current thread, and dispatches:
//   - not re-entering: push a frame (patched_addr + real caller LR), point LR
//     at the shared `pop_stub`, and jump to the chain head (single hook:
//     replace_func; chained: gate-head block, whose mutable slot selects the
//     current head). When the replace function returns, `ret` lands on
//     pop_stub, which pops the frame and jumps back to the real caller.
//   - re-entering (the replace function called the hooked function by name):
//     do not push, do not hijack LR, jump straight to the relocated original
//     code -- the original function runs and returns to the caller inside the
//     replace function, so no infinite recursion.
//
// Chaining needs no entry re-patch at all: the entry stays `b enter_stub`
// from the first hook on; the stub reads entry->rec_guard_target_cache (kept
// in sync by the chain mutations) as the fresh-entry dispatch target, and
// entry->relocated_addr as the re-entry target.

#define RECURSION_GUARD_FRAME_MAX 64

// one in-flight hook invocation on a thread
typedef struct {
  uint64_t patched_addr; // the hooked entry, used for re-entry detection
  uint64_t real_lr;      // caller return address, restored by the pop stub
} RecursionFrame;

// Per-thread frame stack. Layout is load-bearing for the generated stub
// assembly: frames[0..63] at offset 0 (16 bytes each, so frames[i] lives at
// base + i*16), then the size word at fixed offset 1024. The stub indexes
// frames with register-shifted offsets and reads/writes `size` with an
// immediate offset, so the C layout must stay exactly as asserted below.
typedef struct {
  RecursionFrame frames[RECURSION_GUARD_FRAME_MAX];
  uint64_t size;
} RecursionStack;

static_assert(sizeof(RecursionFrame) == 16, "frame layout is encoded in the stub assembly");
static_assert(sizeof(RecursionStack) == 64 * 16 + 8, "frame-stack layout is encoded in the stub assembly");
static_assert(offsetof(RecursionStack, size) == 64 * 16, "size slot offset is encoded in the stub assembly");

namespace dobby {

class RecursionGuard {
public:
  static void EnsureInitialized();

  // one-instruction-ish accessor for the calling thread's frame stack: the
  // compiler emits `mrs x0, tpidr_el0; add x0, x0, #tls_offset`, so the
  // generated stubs call it instead of pthread_getspecific (no calloc, no
  // key lookup, no function-table indirection).
  __attribute__((noinline)) static RecursionStack *RecStackAddr();

  // per-entry enter stub: saves caller-saved registers, runs the frame check
  // and dispatch entirely in generated code, then jumps to the decided
  // target. Allocated near `anchor` so the entry patch stays a single 4-byte
  // `b`. Returns nullptr on allocation failure.
  static CodeMemBlock *GenerateEnterStub(InterceptEntry *entry, addr_t anchor);

  // address of the shared pop stub (generated once); used by enter stubs to
  // hijack the replace function's return address. 0 until EnsureInitialized.
  static addr_t PopStubAddr();

private:
  static void InitOnce();
  static bool GeneratePopStub();
};

} // namespace dobby
