#include "dobby/dobby_internal.h"

#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>

#include "TrampolineBridge/Trampoline/Trampoline.h"
#include "InterceptRouting/RoutingPlugin/RoutingPlugin.h"
#include "MemoryAllocator/NearMemoryAllocator.h"

#include "core/assembler/assembler-arm64.h"
#include "core/codegen/codegen-arm64.h"
#define CHAIN_NOP32 0xd503201f // AArch64 NOP
#define GATE_HEAD_NEAR_RANGE ((1 << 25) << 2) // ±128MB: keeps the entry patch in adrp range (12 bytes)

// minimal routing used only to drive the trampoline-generation plugin while
// building a chain re-patch trampoline
class ChainTrampolineRouting : public InterceptRouting {
public:
  using InterceptRouting::InterceptRouting;
  void DispatchRouting() override {}
};

CodeBufferBase *GenerateChainTrampoline(addr_t src, addr_t dst, uint32_t required_size) {
  InterceptEntry temp_entry(kFunctionInlineHook, src);
  ChainTrampolineRouting routing(&temp_entry);

  if (RoutingPluginManager::near_branch_trampoline) {
    auto plugin = static_cast<RoutingPluginInterface *>(RoutingPluginManager::near_branch_trampoline);
    plugin->GenerateTrampolineBuffer(&routing, src, dst);
  }
  // release instead of get: the buffer must outlive the stack-local routing,
  // whose destructor would otherwise free it
  CodeBufferBase *buffer = routing.ReleaseTrampolineBuffer();
  if (buffer == nullptr)
    buffer = GenerateNormalTrampolineBuffer(src, dst);
  if (buffer == nullptr) {
    PLOGE.printf("[chain] failed to generate trampoline");
    return nullptr;
  }
  if (buffer->GetBufferSize() > required_size) {
    PLOGE.printf("[chain] trampoline (%zu bytes) exceeds patch slot (%u bytes)", buffer->GetBufferSize(), required_size);
    delete buffer;
    return nullptr;
  }
  // pad to the exact patch-slot size, so the relocated-code tail jump
  // (patched_addr + required_size) of the first hook stays valid
  while (buffer->GetBufferSize() < required_size) {
    buffer->Emit32(CHAIN_NOP32);
  }
  return buffer;
}

CodeBufferBase *GenerateGateBuffer(addr_t src, addr_t slot_value, uint32_t required_size, uint32_t *slot_offset_out) {
  CodeBufferBase *buffer = nullptr;
  uint32_t slot_offset = 0;

  using namespace dobby::arm64;
  TurboAssembler turbo_assembler_((void *)src);
#define _ turbo_assembler_.
  // landing pad: the gate is entered indirectly (entry patch br / chain hop br)
  // and is itself invoked via blr as `origin_func`
  _ bti_c();
  CodeGen codegen(&turbo_assembler_);
  codegen.LiteralLdrBranch((uint64_t)slot_value); // [bti c][ldr x16, #imm][br x16]
  _ nop();                                        // 8-byte-align the slot (PatchChainSlot stores atomically)
#undef _
  turbo_assembler_.RelocBind();
  buffer = turbo_assembler_.GetCodeBuffer()->Copy();
  slot_offset = 16;

  if (buffer == nullptr)
    return nullptr;

  if (required_size > 0 && buffer->GetBufferSize() > required_size) {
    PLOGE.printf("[gate] gate buffer (%zu bytes) exceeds required size (%u bytes)", buffer->GetBufferSize(),
                 required_size);
    delete buffer;
    return nullptr;
  }

  // pad to the exact patch-slot size with NOPs (after the slot), so the
  // relocated-code tail jump (patched_addr + required_size) stays valid
  while (buffer->GetBufferSize() < required_size) {
    buffer->Emit32(CHAIN_NOP32);
  }

  if (slot_offset_out)
    *slot_offset_out = slot_offset;
  return buffer;
}

CodeMemBlock *GenerateChainGateBlock(addr_t anchor, addr_t slot_value, addr_t *slot_addr_out) {
  // allocate the block first so the gate can be generated with its real
  // execution address (the literal-ldr-branch is position-independent, but
  // anchoring at the real address keeps every relative encoding consistent)
  const uint32_t block_size = 24;  // bti c + ldr + br + nop + slot
  auto *block = MemoryAllocator::SharedAllocator()->allocateExecBlock(block_size);
  if (block == nullptr)
    return nullptr;

  uint32_t slot_offset = 0;
  auto *buffer = GenerateGateBuffer(block->addr, slot_value, 0, &slot_offset);
  if (buffer == nullptr) {
    MemoryAllocator::SharedAllocator()->deallocateExecBlock(block);
    delete block;
    return nullptr;
  }
  if (DobbyCodePatch((void *)block->addr, buffer->GetBuffer(), buffer->GetBufferSize()) == -1) {
    MemoryAllocator::SharedAllocator()->deallocateExecBlock(block);
    delete block;
    delete buffer;
    return nullptr;
  }
  delete buffer;

  if (slot_addr_out)
    *slot_addr_out = block->addr + slot_offset;
  return block;
}

// publish a chain slot with a single release store: any thread may be calling
// a hooked function (walking the chain via ldr) while the slot is rewritten,
// so the write must be single-copy atomic -- memcpy-based DobbyCodePatch does
// not guarantee that. Slots are 8-byte aligned by construction (MemoryArena
// rounds block sizes up to 8). No icache flush is needed: the slot is plain
// data read by ldr, and ARM64 keeps data caches coherent.
int PatchChainSlot(addr_t slot_addr, addr_t value) {
  int page_size = (int)sysconf(_SC_PAGESIZE);
  uintptr_t page = ALIGN_FLOOR(slot_addr, page_size);
  // the slot page is one of ours (an exec arena, r-x), but restore whatever it
  // actually is rather than assuming, same as DobbyCodePatch
  int prot = PROT_READ | PROT_EXEC;
  bool known = OSMemory::QueryProt((void *)page, &prot);
  if (mprotect((void *)page, page_size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
    return -1;
  __atomic_store_n((addr_t *)slot_addr, value, __ATOMIC_RELEASE);
  if (!known)
    prot = PROT_READ | PROT_EXEC;
  // the slot is published either way, so a failed permission restore is
  // reported (the page would stay writable) but not turned into an error code:
  // callers would otherwise roll back a chain mutation that already took effect
  if (mprotect((void *)page, page_size, prot) != 0) {
    PLOGE.printf("[chain] slot %p published but page %p left RWX: %s", (void *)slot_addr, (void *)page,
                 strerror(errno));
  }
  return 0;
}

int PatchEntryAsGateHead(InterceptEntry *entry, addr_t head_target) {
  // gate-head block: literal-ldr-branch with a mutable slot. The entry patch
  // already points at the recursion-guard enter stub (a single 4-byte `b` set
  // by the first hook) and is never re-written: RecursionGuard::Enter reads
  // entry->chain_mode and dispatches to this block on every call, so chaining
  // only allocates the block and flips the mode flag. The block can sit
  // anywhere in exec memory (the enter stub reaches it via an absolute `br`).
  uint32_t slot_offset = 0;
  auto *buffer = GenerateGateBuffer(entry->patched_addr, head_target, 0, &slot_offset);
  if (buffer == nullptr)
    return -1;

  CodeMemBlock *gate_head_block =
      NearMemoryAllocator::SharedAllocator()->allocateNearBlock(buffer->GetBufferSize(), entry->patched_addr,
                                                                GATE_HEAD_NEAR_RANGE, true);
  if (gate_head_block == nullptr) {
    delete buffer;
    PLOGE.printf("[gate] can't allocate gate-head");
    return -1;
  }
  if (DobbyCodePatch((void *)gate_head_block->addr, buffer->GetBuffer(), buffer->GetBufferSize()) == -1) {
    delete buffer;
    MemoryAllocator::SharedAllocator()->deallocateExecBlock(gate_head_block);
    delete gate_head_block;
    return -1;
  }
  delete buffer;

  entry->gate_head_block = gate_head_block;
  entry->gate_head_slot_addr = gate_head_block->addr + slot_offset;
  entry->chain_mode = true;
  return 0;
}
