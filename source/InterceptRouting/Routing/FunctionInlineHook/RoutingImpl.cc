#include "dobby/dobby_internal.h"
#include "InterceptRouting/Routing/FunctionInlineHook/FunctionInlineHookRouting.h"
#include "RecursionGuard/RecursionGuard.h"

void FunctionInlineHookRouting::BuildRouting() {
  // every entry goes through the recursion-guard stub first: it checks the
  // per-thread frame stack, pushes a frame and points lr at the pop stub on a
  // fresh entry (the replace function's `ret` then pops it), or jumps straight
  // to the relocated code on a re-entry (no hijack, no recursion). The stub is
  // allocated near the target so the entry patch stays a single 4-byte `b`.
  // If the guard cannot be built, fall back to a direct jump (no protection).
  RecursionGuard::EnsureInitialized();
  // fresh-entry dispatch target for the guard stub: the first replace for a
  // single hook (flipped to the gate-head block once chained, see ChainHook)
  entry_->rec_guard_target_cache = (addr_t)replace_func;
  auto *stub = RecursionGuard::GenerateEnterStub(entry_, entry_->patched_addr);
  if (stub != nullptr) {
    entry_->enter_stub_block = stub;
    SetTrampolineTarget(stub->addr);
    PLOGD.printf("[recursion guard] enter stub at %p", (void *)stub->addr);
  } else {
    PLOGW.printf("[recursion guard] enter stub alloc failed, hook without protection");
    SetTrampolineTarget((addr_t)replace_func);
  }

  // generate trampoline buffer, run before GenerateRelocatedCode
  addr_t from = entry_->patched_addr;
  addr_t to = GetTrampolineTarget();
  GenerateTrampolineBuffer(from, to);
}

void FunctionInlineHookRouting::DispatchRouting() {
  BuildRouting();

  // stop when the trampoline could not be built (short function rejected /
  // trampoline buffer allocation failed): GenerateRelocatedCode would only
  // overwrite the fine-grained failure cause with a generic memory error
  if (GetTrampolineBuffer() == nullptr)
    return;

  // generate relocated code which size == trampoline size
  GenerateRelocatedCode();
}
