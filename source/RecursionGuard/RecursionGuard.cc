#include "RecursionGuard.h"

#include <pthread.h>
#include <string.h>

#include "dobby/dobby_internal.h"
#include "Interceptor.h"

#include "core/assembler/assembler-arm64.h"
#include "core/codegen/codegen-arm64.h"
#include "MemoryAllocator/NearMemoryAllocator.h"
#include "MemoryAllocator/AssemblyCodeBuilder.h"

namespace dobby {

// ---------------------------------------------------------------------------
// per-thread frame stack (thread-local, zero-initialized)
// ---------------------------------------------------------------------------

static __thread RecursionStack g_rec_stack;
static addr_t pop_stub_addr = 0;

// one-instruction TLS base access: the compiler emits
// `mrs x0, tpidr_el0; add x0, x0, #tls_offset`, replacing the
// pthread_getspecific + first-call calloc/setspecific dance. The generated
// stubs call this once per invocation and then do all frame bookkeeping in
// machine code (no Enter/Leave C helpers on the hot path).
RecursionStack *RecursionGuard::RecStackAddr() {
  return &g_rec_stack;
}

// two-pass branch emission: emit a placeholder (zero immediate), remember the
// instruction offset, then patch the immediate once the buffer layout is
// fixed. The assembler's Label/bind machinery is not implemented, and the
// relocated stub layout is only known after emission.
namespace {

struct BranchPatch {
  uint32_t insn_off;
  uint32_t target_off;
};

uint32_t BufOff(dobby::arm64::TurboAssembler *as) {
  return as->GetCodeBuffer()->GetBufferSize();
}

// B.cond imm19 field at bits 5..23, B imm26 at bits 0..25; `is_cond` selects
// which patch is which (they share one array with heterogeneous encodings)
void PatchBranches(dobby::arm64::TurboAssembler *as, const BranchPatch *patches, size_t n,
                   bool (*is_cond)(size_t)) {
  uint8_t *base = (uint8_t *)as->GetCodeBuffer()->GetBuffer();
  for (size_t i = 0; i < n; ++i) {
    int64_t delta = (int64_t)patches[i].target_off - (int64_t)patches[i].insn_off;
    uint32_t *insn = (uint32_t *)(base + patches[i].insn_off);
    if (is_cond(i)) {
      *insn |= (uint32_t)((delta >> 2) & 0x7FFFF) << 5;
    } else {
      *insn |= (uint32_t)((delta >> 2) & 0x3FFFFFF);
    }
  }
}

} // namespace

// ---------------------------------------------------------------------------
// shared pop stub (generated once): entered via the hijacked lr when the
// replace function returns. Saves the return value, pops the TLS frame in
// generated code, restores the return value and returns to the real caller.
// ---------------------------------------------------------------------------

static bool GeneratePopStubImpl() {
  using namespace dobby::arm64;
  TurboAssembler turbo_assembler_(0);
#define _ turbo_assembler_.
#define MEM(reg, offset) MemOperand(reg, offset)

  AssemblerPseudoLabel rec_stack_fn_label(0);
  BranchPatch patches[2];
  uint32_t bind_underflow = 0;
  uint32_t bind_done = 0;

  // landing pad: entered via the hijacked `ret` (indirect), so BTI applies
  _ bti_c();

  // save the replace function's return value (x0/x1 + q0/q1 = 48 bytes)
  // while the helper call clobbers the caller-saved registers. The save
  // area must be 48 bytes: stp q0,q1 at [sp,#16] spans [sp+16, sp+48).
  _ sub(SP, SP, 0x30);
  _ stp(X(0), X(1), MEM(SP, 0x00));
  _ stp(Q(0), Q(1), MEM(SP, 0x10));

  // x0 = &g_rec_stack (thin TLS base access); x16 = frame-stack base
  _ Ldr(TMP_REG_0, &rec_stack_fn_label);
  _ blr(TMP_REG_0);
  _ mov(X(16), X(0));

  // pop the top frame: size > 0 -> real caller LR goes into x30 (the stub
  // returns with `ret`, which uses x30; keeping BTYPE=00 for BTI-exempt
  // returns into system libraries requires ret, not br)
  _ ldr(X(10), MEM(X(16), 64 * 16)); // size (u64 at fixed offset 1024)
  _ cmp(X(10), xzr);
  patches[0].insn_off = BufOff(&turbo_assembler_);
  _ b_cond(0 /*EQ*/, 0);
  _ sub(X(10), X(10), 1);
  _ str(X(10), MEM(X(16), 64 * 16)); // size--
  _ orr(X(11), xzr, Operand(X(10), LSL, 4));
  _ add(X(11), X(16), X(11)); // &frames[size-1]
  _ ldr(X(30), MEM(X(11), 8)); // real_lr -> x30 (ret target)
  patches[1].insn_off = BufOff(&turbo_assembler_);
  _ b((int64_t)0);
  bind_underflow = BufOff(&turbo_assembler_);
  // mov x30, xzr would encode as `mov x30, sp` (xzr shares register 31 with
  // SP and the mov helper's SP check fires), so load 0 explicitly
  _ Mov(X(30), 0); // unbalanced pop: caller address 0, ret will crash loudly
  bind_done = BufOff(&turbo_assembler_);

  // restore the return value and return to the real caller with `ret` -- not
  // `br` -- because the caller often lives inside a BTI-enabled mapping (e.g.
  // libdl.so's dlopen, which reaches __loader_dlopen via `bl` and therefore
  // has no `bti` landing pad at its internal continuation address). A `br`
  // there is an indirect branch (BTYPE=01) and must land on `bti c`; the
  // original function's own return reaches that address via `ret` after a
  // direct `bl`, i.e. with BTYPE=00, which the BTI check skips. The `b` just
  // before the `ret` keeps BTYPE=00 (direct branches reset it), so the ret is
  // exempt exactly like the original return path.
  _ ldp(Q(0), Q(1), MEM(SP, 0x10));
  _ ldp(X(0), X(1), MEM(SP, 0x00));
  _ add(SP, SP, 0x30);
  _ b(4); // BTYPE=00 for the ret below
  _ ret();

  _ PseudoBind(&rec_stack_fn_label);
  _ EmitInt64((uint64_t)&RecursionGuard::RecStackAddr);

  patches[0].target_off = bind_underflow;
  patches[1].target_off = bind_done;
  PatchBranches(&turbo_assembler_, patches, 2, [](size_t i) { return i == 0; });
#undef _
#undef MEM

  auto *code = AssemblyCodeBuilder::FinalizeFromTurboAssembler(&turbo_assembler_);
  if (code == nullptr)
    return false;
  pop_stub_addr = code->addr;
  delete code;
  return true;
}

// ---------------------------------------------------------------------------
// per-entry enter stub (near the hooked address so the entry patch stays a
// single 4-byte `b`): saves every caller-saved register, runs the frame check
// and dispatch entirely in generated code (stack-top-first re-entry scan,
// then full scan), restores everything except lr and dispatches with
// `mov lr, <decided>; br x16`.
// ---------------------------------------------------------------------------

CodeMemBlock *RecursionGuard::GenerateEnterStub(InterceptEntry *entry, addr_t anchor) {
  using namespace dobby::arm64;
  TurboAssembler turbo_assembler_((void *)anchor);
#define _ turbo_assembler_.
#define MEM(reg, offset) MemOperand(reg, offset)

  AssemblerPseudoLabel rec_stack_fn_label(0);
  AssemblerPseudoLabel patched_addr_label(0);
  AssemblerPseudoLabel relocated_addr_label(0);
  AssemblerPseudoLabel target_cache_label(0);
  AssemblerPseudoLabel pop_stub_label(0);

  // branch placeholders and their bind targets (two-pass patching)
  enum {
    kTopReentry = 0, // 4x b.cond -> reentry (stack-top quick scan)
    kTopFresh = 4,   // 4x b.cond -> fresh (scanned frames[0])
    kScanReentry = 8, // b.cond -> reentry (full scan loop)
    kScanFresh = 9,  // b.cond -> fresh
    kScanBack = 10,  // b -> scan_loop
    kFreshFull = 11, // b.cond(HS) -> fresh_full
    kFreshDone = 12, // b -> restore_common (fresh_full)
    kReentryDone = 13, // b -> restore_common (reentry)
    kPatchCount = 14
  };
  BranchPatch patches[kPatchCount];
  uint32_t bind_fresh = 0;
  uint32_t bind_fresh_full = 0;
  uint32_t bind_reentry = 0;
  uint32_t bind_restore = 0;
  uint32_t bind_scan_loop = 0;

  // landing pad: the entry patch `b` reaches this stub directly, but the stub
  // is also a valid indirect target; keep BTI happy unconditionally
  _ bti_c();

  // save {x0-x8, lr}
  _ sub(SP, SP, 10 * 8);
  _ stp(X(0), X(1), MEM(SP, 0 * 8));
  _ stp(X(2), X(3), MEM(SP, 2 * 8));
  _ stp(X(4), X(5), MEM(SP, 4 * 8));
  _ stp(X(6), X(7), MEM(SP, 6 * 8));
  _ stp(X(8), X(30), MEM(SP, 8 * 8)); // x8 + lr

  // save {q0-q7}
  _ sub(SP, SP, 8 * 16);
  _ stp(Q(0), Q(1), MEM(SP, 0 * 16));
  _ stp(Q(2), Q(3), MEM(SP, 2 * 16));
  _ stp(Q(4), Q(5), MEM(SP, 4 * 16));
  _ stp(Q(6), Q(7), MEM(SP, 6 * 16));

  // --- frame check + dispatch (generated code, no C helper on this path) ---
  // x9 = frame-stack base; x10 = patched_addr key; x11 = frame count
  _ Ldr(TMP_REG_0, &rec_stack_fn_label);
  _ blr(TMP_REG_0); // x0 = &g_rec_stack
  _ mov(X(9), X(0));
  _ Ldr(X(15), &patched_addr_label);
  _ ldr(X(10), MEM(X(15), 0));
  _ ldr(X(11), MEM(X(9), 64 * 16)); // size (u64 at fixed offset 1024)

  // stack-top-first re-entry scan: check the newest 4 frames (no loop setup),
  // then scan the rest; the saved x30 (real caller LR) sits at [sp + 200]
  _ cmp(X(11), xzr);
  patches[kTopFresh + 0].insn_off = BufOff(&turbo_assembler_);
  _ b_cond(0 /*EQ*/, 0); // size == 0 -> fresh
  _ orr(X(15), xzr, Operand(X(11), LSL, 4));
  _ add(X(15), X(9), X(15));
  _ sub(X(15), X(15), 16); // addr = &frames[size-1]

  _ ldr(X(13), MEM(X(15), 0));
  _ cmp(X(13), X(10));
  patches[kTopReentry + 0].insn_off = BufOff(&turbo_assembler_);
  _ b_cond(0 /*EQ*/, 0); // frame hit -> reentry
  _ cmp(X(15), X(9)); // scanned frames[0]?
  patches[kTopFresh + 1].insn_off = BufOff(&turbo_assembler_);
  _ b_cond(0 /*EQ*/, 0); // exhausted -> fresh
  _ sub(X(15), X(15), 16);

  _ ldr(X(13), MEM(X(15), 0));
  _ cmp(X(13), X(10));
  patches[kTopReentry + 1].insn_off = BufOff(&turbo_assembler_);
  _ b_cond(0 /*EQ*/, 0);
  _ cmp(X(15), X(9));
  patches[kTopFresh + 2].insn_off = BufOff(&turbo_assembler_);
  _ b_cond(0 /*EQ*/, 0);
  _ sub(X(15), X(15), 16);

  _ ldr(X(13), MEM(X(15), 0));
  _ cmp(X(13), X(10));
  patches[kTopReentry + 2].insn_off = BufOff(&turbo_assembler_);
  _ b_cond(0 /*EQ*/, 0);
  _ cmp(X(15), X(9));
  patches[kTopFresh + 3].insn_off = BufOff(&turbo_assembler_);
  _ b_cond(0 /*EQ*/, 0);
  _ sub(X(15), X(15), 16);

  _ ldr(X(13), MEM(X(15), 0));
  _ cmp(X(13), X(10));
  patches[kTopReentry + 3].insn_off = BufOff(&turbo_assembler_);
  _ b_cond(0 /*EQ*/, 0);
  _ cmp(X(15), X(9));
  patches[kTopFresh + 4].insn_off = BufOff(&turbo_assembler_);
  _ b_cond(0 /*EQ*/, 0);
  _ sub(X(15), X(15), 16);

  bind_scan_loop = BufOff(&turbo_assembler_);
  _ ldr(X(13), MEM(X(15), 0));
  _ cmp(X(13), X(10));
  patches[kScanReentry].insn_off = BufOff(&turbo_assembler_);
  _ b_cond(0 /*EQ*/, 0);
  _ cmp(X(15), X(9));
  patches[kScanFresh].insn_off = BufOff(&turbo_assembler_);
  _ b_cond(0 /*EQ*/, 0);
  _ sub(X(15), X(15), 16);
  patches[kScanBack].insn_off = BufOff(&turbo_assembler_);
  _ b((int64_t)0);
  patches[kScanBack].target_off = bind_scan_loop;

  // fresh entry: dispatch target = *(&entry->rec_guard_target_cache) (kept in
  // sync by the chain mutations; equals replace_func for a single hook and the
  // gate-head block address once chained), lr = pop stub
  bind_fresh = BufOff(&turbo_assembler_);
  _ Ldr(X(15), &target_cache_label);
  _ ldr(X(16), MEM(X(15), 0));
  // push {patched_addr, real_lr} unless the frame stack is full
  _ Mov(X(13), 64);
  _ cmp(X(11), X(13));
  patches[kFreshFull].insn_off = BufOff(&turbo_assembler_);
  _ b_cond(8 /*HS*/, 0);
  _ orr(X(15), xzr, Operand(X(11), LSL, 4));
  _ add(X(15), X(9), X(15)); // &frames[size]
  _ str(X(10), MEM(X(15), 0)); // patched_addr
  _ ldr(X(14), MEM(SP, 8 * 16 + 9 * 8)); // real_lr (saved x30: q区 128 + x区 x30 槽 72)
  _ str(X(14), MEM(X(15), 8)); // real_lr
  _ add(X(11), X(11), 1);
  _ str(X(11), MEM(X(9), 64 * 16)); // size++

  bind_fresh_full = BufOff(&turbo_assembler_);
  _ Ldr(X(17), &pop_stub_label); // lr = pop stub
  patches[kFreshDone].insn_off = BufOff(&turbo_assembler_);
  _ b((int64_t)0);

  // re-entry: jump to the relocated original code with lr = real caller LR
  // (no hijack): the original function runs and its ret returns into the
  // replace function
  bind_reentry = BufOff(&turbo_assembler_);
  _ Ldr(X(15), &relocated_addr_label);
  _ ldr(X(16), MEM(X(15), 0));
  _ ldr(X(17), MEM(SP, 8 * 16 + 9 * 8)); // lr = real_lr (saved x30)
  patches[kReentryDone].insn_off = BufOff(&turbo_assembler_);
  _ b((int64_t)0);

  // restore {q0-q7} and {x0-x8}, then dispatch: lr = decided value,
  // br to the decided target
  bind_restore = BufOff(&turbo_assembler_);
  _ ldp(Q(6), Q(7), MEM(SP, 6 * 16));
  _ ldp(Q(4), Q(5), MEM(SP, 4 * 16));
  _ ldp(Q(2), Q(3), MEM(SP, 2 * 16));
  _ ldp(Q(0), Q(1), MEM(SP, 0 * 16));
  _ add(SP, SP, 8 * 16);

  _ ldp(X(6), X(7), MEM(SP, 6 * 8));
  _ ldp(X(4), X(5), MEM(SP, 4 * 8));
  _ ldp(X(2), X(3), MEM(SP, 2 * 8));
  _ ldp(X(0), X(1), MEM(SP, 0 * 8));
  _ ldr(X(8), MEM(SP, 8 * 8));
  _ add(SP, SP, 10 * 8);

  _ mov(X(30), X(17)); // lr: pop stub (fresh) or caller address (re-entry)
  _ br(X(16)); // jump to the decided target

  _ PseudoBind(&rec_stack_fn_label);
  _ EmitInt64((uint64_t)&RecursionGuard::RecStackAddr);
  _ PseudoBind(&patched_addr_label);
  _ EmitInt64((uint64_t)&entry->patched_addr);
  _ PseudoBind(&relocated_addr_label);
  _ EmitInt64((uint64_t)&entry->relocated_addr);
  _ PseudoBind(&target_cache_label);
  _ EmitInt64((uint64_t)&entry->rec_guard_target_cache);
  _ PseudoBind(&pop_stub_label);
  _ EmitInt64((uint64_t)pop_stub_addr);

  // patch every branch placeholder now that the layout is fixed
  for (int i = 0; i < 4; ++i) {
    patches[kTopReentry + i].target_off = bind_reentry;
    patches[kTopFresh + i].target_off = bind_fresh;
  }
  patches[kTopFresh + 4].target_off = bind_fresh;
  patches[kScanReentry].target_off = bind_reentry;
  patches[kScanFresh].target_off = bind_fresh;
  patches[kFreshFull].target_off = bind_fresh_full;
  patches[kFreshDone].target_off = bind_restore;
  patches[kReentryDone].target_off = bind_restore;
  PatchBranches(&turbo_assembler_, patches, kPatchCount,
                [](size_t i) { return i != kScanBack && i != kFreshDone && i != kReentryDone; });
#undef _
#undef MEM

  auto *buffer = turbo_assembler_.GetCodeBuffer()->Copy();
  if (buffer == nullptr)
    return nullptr;
  uint32_t buffer_size = buffer->GetBufferSize();

  auto *mem = NearMemoryAllocator::SharedAllocator()->allocateNearExecMemory(
      buffer->GetBuffer(), buffer_size, anchor, ((1 << 25) << 2));
  delete buffer;
  if (mem == nullptr)
    return nullptr;

  return new CodeMemBlock((addr_t)mem, buffer_size);
}

void RecursionGuard::EnsureInitialized() {
  static pthread_once_t pop_stub_once = PTHREAD_ONCE_INIT;
  pthread_once(&pop_stub_once, RecursionGuard::InitOnce);
}

void RecursionGuard::InitOnce() {
  GeneratePopStubImpl();
}

addr_t RecursionGuard::PopStubAddr() {
  return pop_stub_addr;
}

} // namespace dobby
