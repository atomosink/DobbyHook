#include "dobby/dobby_internal.h"

#include "InterceptRouting/InterceptRouting.h"
#include "InterceptRouting/RoutingPlugin/RoutingPlugin.h"
#include "MemoryAllocator/NearMemoryAllocator.h"

using namespace dobby;

void log_hex_format(uint8_t *buffer, uint32_t buffer_size) {
  char output[1024] = {0};
  size_t offset = 0;
  for (uint32_t i = 0; i < buffer_size && offset + 4 <= sizeof(output); i++) {
    offset += snprintf(output + offset, sizeof(output) - offset, "%02x ", *((uint8_t *)buffer + i));
  }
  PLOGD.printf("%s", output);
};

// size of the multi-instruction entry patch that GenerateNormalTrampolineBuffer
// will emit for the given distance (12 = adrp+add+br, 16 = ldr+br+label)
static uint32_t FallbackTrampolineSize(addr_t from, addr_t to) {
  uint64_t distance = llabs((int64_t)(from - to));
  uint64_t adrp_range = ((uint64_t)1 << (2 + 19 + 12 - 1));
  return distance < adrp_range ? 12 : 16;
}

// byte length of the target function up to its natural end: the first `ret`,
// the first unconditional tail branch (`b`, not `bl`), or the first register
// branch `br` -- e.g. thin wrapper functions like libdl's `__loader_dlopen`
// end with `b dlopen_impl`, and jump-plate functions like libdl's `dlopen`
// are `ldr x16, [pc,#8]; br x16; .quad target` with no `ret`/`b` at all.
// The entry patch must stay within the function: once it reaches past the
// end, the relocation window starts sliding into the following code (and for
// a jump-plate it also clobbers the embedded .quad literal). Returns the scan
// window when no end is found (functions at least that long are safe, since
// the fallback patch never exceeds 16 bytes).
#if defined(TARGET_ARCH_ARM64)
static uint32_t ProbeFunctionLength(addr_t addr) {
  const uint32_t kRet = 0xD65F03C0u;
  const uint32_t kBUncond = 0x14000000u; // B <imm26>
  const uint32_t kBUncondMask = 0xFC000000u;
  const uint32_t kBr = 0xD61F0000u; // BR <Xn> (indirect, no link)
  const uint32_t kBrMask = 0xFFFFFC1Fu; // opcode only; Rn is a field, not an op bit
  const uint32_t kMaxScan = 64;
  for (uint32_t off = 0; off + 4 <= kMaxScan; off += 4) {
    uint32_t inst = *(const uint32_t *)(addr + off);
    if (inst == kRet)
      return off + 4;
    // unconditional `b` (without link) ends the function via tail-call; `bl`
    // is a call that returns, so it is not a function end.
    if ((inst & kBUncondMask) == kBUncond)
      return off + 4;
    // register branch `br` (jump plate / indirect tail-call) ends the
    // function too; BLR/RET are excluded by the mask's op field.
    if ((inst & kBrMask) == kBr)
      return off + 4;
  }
  return kMaxScan;
}
#endif

void InterceptRouting::Prepare() {
}

// generate relocated code
bool InterceptRouting::GenerateRelocatedCode() {
  if (GetTrampolineBuffer() == nullptr) {
    PLOGE.printf("[intercept routing] no trampoline buffer, skip relocation");
    SetLastError(DOBBY_ERR_MEMORY);
    return false;
  }
  uint32_t tramp_size = GetTrampolineBuffer()->GetBufferSize();
  origin_ = new CodeMemBlock(entry_->patched_addr, tramp_size);
  relocated_ = new CodeMemBlock();

  // Near-allocate the relocated block so the tail branch can be a direct `b`
  // back to origin+size (BTI-transparent; an indirect `br` would need a
  // `bti c` landing pad, which the middle of a system library function is
  // not). Size is a generous upper bound -- relocation can expand instructions
  // (b -> ldr+br+literal etc.) -- and checked after generation below.
  uint32_t relo_buf_size = tramp_size * 8 + 128;
  uint8_t *relo_mem = NearMemoryAllocator::SharedAllocator()->allocateNearExecMemory(
      relo_buf_size, entry_->patched_addr, ((1 << 25) << 2));
  if (relo_mem != nullptr) {
    relocated_->addr = (addr_t)relo_mem;
    relocated_->size = relo_buf_size;
  }

  auto buffer = (void *)entry_->patched_addr;
  GenRelocateCodeAndBranch(buffer, origin_, relocated_);
  if (relocated_->size == 0) {
    PLOGE.printf("[insn relocate]] failed");
    SetLastError(DOBBY_ERR_MEMORY);
    return false;
  }
  if (relo_mem != nullptr && relocated_->size > relo_buf_size) {
    PLOGE.printf("[insn relocate] relocated %u bytes exceeds near buffer %u", relocated_->size, relo_buf_size);
    SetLastError(DOBBY_ERR_MEMORY);
    return false;
  }

  // set the relocated instruction address
  entry_->relocated_addr = relocated_->addr;

  // save original prologue
  if (origin_->size > sizeof(entry_->origin_insns)) {
    PLOGE.printf("[insn relocate] prologue %u bytes exceeds snapshot buffer", origin_->size);
    SetLastError(DOBBY_ERR_MEMORY);
    return false;
  }
  memcpy((void *)entry_->origin_insns, (void *)origin_->addr, origin_->size);
  entry_->origin_insn_size = origin_->size;

  // log
  PLOGD.printf("[insn relocate] origin %p - %d", origin_->addr, origin_->size);
  log_hex_format((uint8_t *)origin_->addr, origin_->size);

  PLOGD.printf("[insn relocate] relocated %p - %d", relocated_->addr, relocated_->size);
  log_hex_format((uint8_t *)relocated_->addr, relocated_->size);

  return true;
}

bool InterceptRouting::GenerateTrampolineBuffer(addr_t src, addr_t dst) {
  // if near branch trampoline plugin enabled
  if (RoutingPluginManager::near_branch_trampoline) {
    auto plugin = static_cast<RoutingPluginInterface *>(RoutingPluginManager::near_branch_trampoline);
    if (plugin->GenerateTrampolineBuffer(this, src, dst) == false) {
      PLOGD.printf("Failed enable near branch trampoline plugin");
    }
  }

  if (GetTrampolineBuffer() == nullptr) {
    // no near branch available (disabled or near memory exhausted): the
    // entry patch falls back to a multi-instruction sequence, which loses
    // the single-store atomicity of the `b` patch
    PLOGW.printf("near branch unavailable, entry patch falls back to multi-instruction form");

    // short-function guard: the fallback patch is 12/16 bytes but very short
    // functions (e.g. an -O2 leaf `add; ret`) end before that window. Patching
    // past the function slides the relocation window into the following code
    // and silently corrupts it, so reject instead of smashing the neighbor.
#if defined(TARGET_ARCH_ARM64)
    uint32_t func_len = ProbeFunctionLength(src);
    if (func_len < FallbackTrampolineSize(src, dst)) {
      PLOGE.printf("[intercept routing] function too short (%u bytes) for a %u-byte entry patch; "
                   "enable the near branch trampoline to hook short functions",
                   func_len, FallbackTrampolineSize(src, dst));
      SetLastError(DOBBY_ERR_SHORT_FUNC);
      return false;
    }
#endif

    auto tramp_buffer = GenerateNormalTrampolineBuffer(src, dst);
    if (tramp_buffer == nullptr) {
      PLOGE.printf("[intercept routing] failed to generate normal trampoline buffer");
      SetLastError(DOBBY_ERR_MEMORY);
      return false;
    }
    SetTrampolineBuffer(tramp_buffer);
  }
  return true;
}

// active routing, patch origin instructions as trampoline
int InterceptRouting::Active() {
  auto ret = DobbyCodePatch((void *)entry_->patched_addr, trampoline_buffer_->GetBuffer(),
                            trampoline_buffer_->GetBufferSize());
  if (ret == -1) {
    PLOGE.printf("[intercept routing] active failed");
    SetLastError(DOBBY_ERR_PATCH);
    return -1;
  }
  PLOGD.printf("[intercept routing] active");
  return 0;
}

int InterceptRouting::Commit() {
  if (trampoline_buffer_ == nullptr || entry_->origin_insn_size == 0) {
    PLOGE.printf("[intercept routing] commit: trampoline or relocation not ready");
    return -1;
  }
  return this->Active();
}

InterceptEntry *InterceptRouting::GetInterceptEntry() {
  return entry_;
};
