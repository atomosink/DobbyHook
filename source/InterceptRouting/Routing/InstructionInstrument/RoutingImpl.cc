
#include "dobby/dobby_internal.h"

#include <initializer_list>

#include "core/assembler/assembler-arm64.h"
#include "core/codegen/codegen-arm64.h"
#include "TrampolineBridge/ClosureTrampolineBridge/ClosureTrampoline.h"
#include "TrampolineBridge/Trampoline/Trampoline.h"
#include "MemoryAllocator/NearMemoryAllocator.h"

#include "InterceptRouting/Routing/InstructionInstrument/InstructionInstrumentRouting.h"
#include "InterceptRouting/Routing/InstructionInstrument/instrument_routing_handler.h"

// arm64 `b` reach: signed ±128MB, used as the near-stub search window
#define ARM64_B_XXX_RANGE ((1 << 25) << 2)

// create closure trampoline jump to prologue_routing_dispatch with the `entry_` data
void InstructionInstrumentRouting::BuildRouting() {
  void *handler = (void *)instrument_routing_dispatch;
  auto closure_trampoline = ClosureTrampoline::CreateClosureTrampoline(entry_, handler);
  if (closure_trampoline == nullptr) {
    // leave the trampoline buffer unset so DispatchRouting stops here and the
    // API reports the memory failure
    SetLastError(DOBBY_ERR_MEMORY);
    return;
  }
  this->prologue_closure_ = closure_trampoline;
  this->SetTrampolineTarget((addr_t)closure_trampoline->address);
  PLOGD.printf("[closure trampoline] closure trampoline: %p, data: %p", closure_trampoline->address, entry_);

  // optional on-leave closure: with post_handler set, `ret` instructions inside
  // the relocated prologue are redirected here; the closure runs post_handler
  // with x0 = the return value, then returns to the real caller.
  if (post_handler) {
    auto leave_closure = ClosureTrampoline::CreateClosureTrampoline(entry_, (void *)instrument_leave_handler);
    if (leave_closure == nullptr) {
      SetLastError(DOBBY_ERR_MEMORY);
      return;
    }
    this->leave_closure_ = leave_closure;
    this->leave_trampoline = leave_closure->address;
    PLOGD.printf("[closure trampoline] leave trampoline: %p", this->leave_trampoline);
  }

  addr_t from = entry_->patched_addr;
  addr_t to = GetTrampolineTarget();

  // onLeave needs the function's `ret` inside the relocated prologue so it can
  // be redirected to the leave closure: scan the original entry for the first
  // `ret` (bounded) and size the entry patch to cover it. Functions whose ret
  // lies beyond the window fall back to pre-only behavior.
  uint32_t window = 16;  // default: far-branch entry patch (ldr+br+.quad)
  if (post_handler) {
    const uint32_t kRet = 0xD65F03C0u;
    const uint32_t kMaxWindow = 64;
    for (uint32_t off = 0; off < kMaxWindow; off += 4) {
      uint32_t inst = *(uint32_t *)(from + off);
      window = off + 4;
      if (inst == kRet)
        break;
    }
  }

  // entry patch: near/far branch to the closure, NOP-padded to `window` so the
  // relocated prologue spans the function's `ret` (the extra instructions are
  // harmless: execution leaves via the redirected ret before reaching them)
  {
    using namespace dobby::arm64;
    TurboAssembler turbo_assembler_((void *)from);
#define _ turbo_assembler_.
    uint64_t distance = llabs((int64_t)(from - to));
    uint64_t adrp_range = ((uint64_t)1 << (2 + 19 + 12 - 1));
    if (distance < adrp_range) {
      _ AdrpAdd(TMP_REG_0, from, to);
      _ br(TMP_REG_0);
    } else {
      CodeGen codegen(&turbo_assembler_);
      codegen.LiteralLdrBranch((uint64_t)to);
    }
    // bind literal labels (writes the .quad payload) BEFORE NOP-padding: the
    // literal must land right after the branch, padding would push it to the
    // end of the window and clobber whatever follows the patched function
    turbo_assembler_.RelocBind();
    while (turbo_assembler_.GetCodeBuffer()->GetBufferSize() < window) {
      _ nop();
    }
#undef _
    SetTrampolineBuffer(turbo_assembler_.GetCodeBuffer()->Copy());
  }
}

void InstructionInstrumentRouting::DispatchRouting() {
  BuildRouting();

  // stop when the trampoline could not be built so the fine-grained failure
  // cause survives for the API entry point; the relo step would otherwise
  // overwrite it with a generic memory error
  if (GetTrampolineBuffer() == nullptr)
    return;

  // generate relocated code which size == trampoline size
  GenerateRelocatedCode();

  if (post_handler && leave_trampoline) {
    RedirectRelocatedRetsToLeave();
  }
}

// rewrite every `ret` inside the relocated prologue to jump to the leave
// closure. Each ret (4 bytes) becomes `b stub`; the stub (12 bytes, allocated
// near the relocated code) far-branches: [ldr x16, #8][br x16][.quad leave].
// The function body therefore runs to completion, then post_handler fires with
// the live return value in x0 before control returns to the caller.
void InstructionInstrumentRouting::RedirectRelocatedRetsToLeave() {
  auto *relocated = this->GetRelocatedBlock();
  if (!relocated)
    return;

  const uint32_t kRet = 0xD65F03C0u;
  uint8_t *code = (uint8_t *)relocated->addr;
  for (uint32_t off = 0; off + 4 <= relocated->size; off += 4) {
    if (*(uint32_t *)(code + off) != kRet)
      continue;

    // near stub: [ldr x16, #8][br x16][.quad leave_trampoline] = 16 bytes
    uint8_t stub_code[16];
    *(uint32_t *)(stub_code + 0) = 0x58000050u; // ldr x16, [pc, #8]
    *(uint32_t *)(stub_code + 4) = 0xD61F0200u; // br x16
    *(uint64_t *)(stub_code + 8) = (uint64_t)leave_trampoline;

    // allocate and write the stub near the ret (buffer form: the allocator
    // writes via DobbyCodePatch, so the RX block is never written directly)
    uint8_t *stub = NearMemoryAllocator::SharedAllocator()->allocateNearExecMemory(
        stub_code, sizeof(stub_code), (addr_t)(code + off), ARM64_B_XXX_RANGE);
    if (stub == nullptr) {
      PLOGE.printf("[instrument onLeave] near stub alloc failed");
      continue;
    }

    // patch the ret in place to `b stub`
    int32_t delta = (int32_t)((intptr_t)stub - (intptr_t)(code + off));
    uint32_t branch = 0x14000000u | (((uint32_t)delta >> 2) & 0x03FFFFFFu);
    if (DobbyCodePatch((void *)(code + off), (uint8_t *)&branch, 4) == -1) {
      PLOGE.printf("[instrument onLeave] patch ret failed");
      continue;
    }
    leave_stubs_.push_back(stub);
    PLOGD.printf("[instrument onLeave] ret@%p -> leave %p (stub %p)", (void *)(code + off),
                 (void *)leave_trampoline, (void *)stub);
  }
}

InstructionInstrumentRouting::~InstructionInstrumentRouting() {
  // deallocateExecBlock only captures addr/size, so the descriptor can be a
  // stack temporary (heap-allocating one here leaked it on every uninstrument)
  for (auto *stub : leave_stubs_) {
    CodeMemBlock block((addr_t)stub, 16);
    MemoryAllocator::SharedAllocator()->deallocateExecBlock(&block);
  }
  leave_stubs_.clear();

  // the closure trampolines are owned by this routing: retire their exec ranges
  // (delayed reclamation, the entry patch is already restored by the caller)
  // and release the descriptors handed out by CreateClosureTrampoline
  for (auto *closure : {prologue_closure_, leave_closure_}) {
    if (closure == nullptr)
      continue;
    CodeMemBlock block((addr_t)closure->address, closure->size);
    MemoryAllocator::SharedAllocator()->deallocateExecBlock(&block);
    delete closure;
  }
  prologue_closure_ = nullptr;
  leave_closure_ = nullptr;
}

#if 0
void *InstructionInstrumentRouting::GetTrampolineTarget() {
  return this->prologue_dispatch_bridge;
}
#endif
