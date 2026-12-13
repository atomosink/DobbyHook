#include "platform_detect_macro.h"

#if defined(TARGET_ARCH_ARM64)

#include "dobby/dobby_internal.h"

#include "core/arch/arm64/registers-arm64.h"
#include "core/assembler/assembler-arm64.h"
#include "core/codegen/codegen-arm64.h"

#include "inst_constants.h"
#include "inst_decode_encode_kit.h"

#include "MemoryAllocator/NearMemoryAllocator.h"

using namespace dobby::arm64;

#define arm64_trunc_page(x) ((x) & (~(0x1000 - 1)))

typedef struct {
  addr_t mapped_addr;

  uint8_t *buffer;
  uint8_t *buffer_cursor;
  size_t buffer_size;

  addr_t src_vmaddr;
  addr_t dst_vmaddr;

  CodeMemBlock *origin;
  CodeMemBlock *relocated;

  // offset (in the generated buffer) of the tail `br x16` emitted by
  // LiteralLdrBranch. After the relocated block gets its final address this
  // br is rewritten into a direct `b origin+size` when the distance allows
  // (ARM64 b range): a direct branch is BTI-transparent, while `br x16` is an
  // indirect branch whose target must be a `bti c` landing pad on Android
  // 13+ -- the middle of a system library function is not one, so hooking
  // system libs (libdl's __loader_dlopen etc.) would SIGILL without this.
  uint32_t tail_br_offset;

  dobby::unordered_map<off_t, off_t> relocated_offset_map;

  dobby::unordered_map<addr_t, AssemblerPseudoLabel *> label_map;

} relo_ctx_t;

// ---

addr_t relo_cur_src_vmaddr(relo_ctx_t *ctx) {
  return ctx->src_vmaddr + (ctx->buffer_cursor - ctx->buffer);
}

addr_t relo_cur_dst_vmaddr(relo_ctx_t *ctx, TurboAssembler *assembler) {
  return ctx->dst_vmaddr + assembler->GetCodeBuffer()->GetBufferSize();
}

addr_t relo_src_offset_to_vmaddr(relo_ctx_t *ctx, off_t offset) {
  return ctx->src_vmaddr + offset;
}

addr_t relo_dst_offset_to_vmaddr(relo_ctx_t *ctx, off_t offset) {
  return ctx->dst_vmaddr + offset;
}

// ---

#if 0
bool has_relo_label_at(relo_ctx_t *ctx, addr_t addr) {
  if (ctx->label_map.count(addr)) {
    return true;
  }
  return false;
}

AssemblerPseudoLabel *relo_label_create_or_get(relo_ctx_t *ctx, addr_t addr) {
  if (!ctx->label_map.count(addr)) {
    auto *label = new AssemblerPseudoLabel(addr);
    ctx->label_map[addr] = label;
  }
  return ctx->label_map[addr];
}

int64_t relo_label_link_offset(relo_ctx_t *ctx, pcrel_type_t pcrel_type, int64_t offset) {
  auto is_offset_undefined = [ctx](int64_t offset) -> bool {
    if (ctx->buffer_cursor + offset < ctx->buffer || ctx->buffer_cursor + offset > ctx->buffer + ctx->buffer_size) {
      return true;
    }
    return false;
  };

  auto is_offset_uninitialized = [ctx](int64_t offset) -> bool {
    if (ctx->buffer_cursor + offset > ctx->buffer && ctx->buffer_cursor + offset < ctx->buffer + ctx->buffer_size) {
      if (!ctx->relocated_offset_map.count(ctx->buffer_cursor + offset - ctx->buffer_cursor))
        return true;
    }
    return false;
  };

  addr_t label_vmaddr = relo_cur_src_vmaddr(ctx) + offset;
  if (pcrel_type == RELO_ARM64_RELOC_PAGE21) {
    label_vmaddr = arm64_trunc_page(label_vmaddr);
  }

  auto *label = relo_label_create_or_get(ctx, label_vmaddr);
  if (is_offset_undefined(offset)) { // pc relative target is beyond our scope
    label->link_to(AssemblerPseudoLabel::kLabelImm19, relo_cur_src_vmaddr(ctx), (addr_t)ctx->buffer_cursor - ctx->mapped_addr);
    return 0;
  } else if (is_offset_uninitialized(offset)) { // pc relative target is in our control, but not handle yet
    label->link_to(AssemblerPseudoLabel::kLabelImm19, relo_cur_src_vmaddr(ctx), (addr_t)ctx->buffer_cursor - ctx->mapped_addr);
    return 0;
  } else { // pc relative target is already handled
    off_t off = ctx->buffer_cursor + offset - ctx->buffer;
    off_t relocated_off = label->pos();
    int64_t new_offset = relo_dst_offset_to_vmaddr(ctx, relocated_off) - relo_src_offset_to_vmaddr(ctx, off);
    return new_offset;
  }
}
#endif

// ---

static inline bool inst_is_b_bl(uint32_t instr) {
  return (instr & UnconditionalBranchFixedMask) == UnconditionalBranchFixed;
}

static inline bool inst_is_ldr_literal(uint32_t instr) {
  return ((instr & LoadRegLiteralFixedMask) == LoadRegLiteralFixed);
}

static inline bool inst_is_adr(uint32_t instr) {
  return (instr & PCRelAddressingFixedMask) == PCRelAddressingFixed && (instr & PCRelAddressingMask) == ADR;
}

static inline bool inst_is_adrp(uint32_t instr) {
  return (instr & PCRelAddressingFixedMask) == PCRelAddressingFixed && (instr & PCRelAddressingMask) == ADRP;
}

static inline bool inst_is_b_cond(uint32_t instr) {
  return (instr & ConditionalBranchFixedMask) == ConditionalBranchFixed;
}

static inline bool inst_is_compare_b(uint32_t instr) {
  return (instr & CompareBranchFixedMask) == CompareBranchFixed;
}

static inline bool inst_is_test_b(uint32_t instr) {
  return (instr & TestBranchFixedMask) == TestBranchFixed;
}

// ---

int relo_relocate(relo_ctx_t *ctx, bool branch) {
  int relocated_insn_count = 0;

  TurboAssembler turbo_assembler_(0);
#define _ turbo_assembler_.

  auto relocated_buffer = turbo_assembler_.GetCodeBuffer();

  // landing pad for the indirect branch into the relocated code (the caller's
  // `origin_func` is invoked via blr, and closure/instrument paths br into it)
  _ bti_c();

  // Try to keep a branch direct instead of expanding it into an absolute load
  // + indirect branch: direct branches reset BTYPE and are therefore exempt
  // from the BTI landing-pad check, while `br`/`blr` into a BTI-enabled
  // mapping (system libraries) must land on `bti c` -- which internal
  // function bodies and PLT stubs are not. Emits the relocated branch (with
  // the immediate recomputed against the relocated block's real address) and
  // returns true when the target fits; otherwise the caller falls back to the
  // absolute form. Needs the real destination (near-allocated) address.
  // `imm_pos` is the bit position of the immediate field: 0 for B/BL (imm26
  // occupies bits 0..25), 5 for B.cond/CBZ/TBZ (imm19/imm14 at bits 5..).
  auto branch_direct = [&](addr_t dst, uint32_t inst_without_imm, int imm_bits, int imm_pos) -> bool {
    if (ctx->dst_vmaddr == 0) return false;
    int64_t new_off = (int64_t)dst - (int64_t)relo_cur_dst_vmaddr(ctx, &turbo_assembler_);
    int64_t range = ((int64_t)1 << (imm_bits - 1)) << 2;
    if (new_off >= range || new_off < -range) return false;
    uint32_t mask = ((((uint32_t)1 << imm_bits) - 1) << imm_pos);
    uint32_t field = ((uint32_t)((new_off >> 2) & (((int64_t)1 << imm_bits) - 1))) << imm_pos;
    _ Emit((inst_without_imm & ~mask) | field);
    return true;
  };

  while (ctx->buffer_cursor < ctx->buffer + ctx->buffer_size) {
    uint32_t orig_off = ctx->buffer_cursor - ctx->buffer;
    uint32_t relocated_off = relocated_buffer->GetBufferSize();
    ctx->relocated_offset_map[orig_off] = relocated_off;

#if 0
    addr_t inst_vmaddr = 0;
    inst_vmaddr = relo_cur_src_vmaddr(ctx);
    if (has_relo_label_at(ctx, inst_vmaddr)) {
      auto *label = relo_label_create_or_get(ctx, inst_vmaddr);
      label->bind_to(inst_vmaddr);
    }
#endif

    arm64_inst_t inst = *(arm64_inst_t *)ctx->buffer_cursor;
    if (inst_is_b_bl(inst)) {
      PLOGD.printf("%d:relo <b_bl> at %p", relocated_insn_count++, relo_cur_src_vmaddr(ctx));

      int64_t offset = decode_imm26_offset(inst);
      addr_t dst_vmaddr = relo_cur_src_vmaddr(ctx) + offset;

      if (branch_direct(dst_vmaddr, inst & UnconditionalBranchMask, 26, 0)) {
        // kept as the original direct B/BL (BTYPE reset, BTI-exempt)
      } else {
        auto dst_label = RelocLabel::withData(dst_vmaddr);
        _ AppendRelocLabel(dst_label);

        {
          _ Ldr(TMP_REG_0, dst_label);
          if ((inst & UnconditionalBranchMask) == BL) {
            _ blr(TMP_REG_0);
          } else {
            _ br(TMP_REG_0);
          }
        }
      }

    } else if (inst_is_ldr_literal(inst)) {
      PLOGD.printf("%d:relo <ldr_literal> at %p", relocated_insn_count++, relo_cur_src_vmaddr(ctx));

      int64_t offset = decode_imm19_offset(inst);
      addr_t dst_vmaddr = relo_cur_src_vmaddr(ctx) + offset;

      int rt = decode_rt(inst);
      char opc = bits(inst, 30, 31);
      char v = bit(inst, 26);

      if (v == 0) {
        // integer literal loads: LDR W/X, LDRSW. PRFM (opc 11) is a prefetch
        // hint whose PC-relative target is only a performance aid, so the
        // relocated copy keeps the original bytes without any correctness cost.
        if (opc == 0b11) {
          _ Emit(inst);
        } else if (opc == 0b10) {
          _ Mov(TMP_REG_0, dst_vmaddr);
          _ ldrsw(X(rt), MemOperand(TMP_REG_0, 0));
        } else {
          _ Mov(TMP_REG_0, dst_vmaddr);
          if (opc == 0b00)
            _ ldr(W(rt), MemOperand(TMP_REG_0, 0));
          else
            _ ldr(X(rt), MemOperand(TMP_REG_0, 0));
        }
      } else {
        // SIMD&FP literal loads: LDR S/D/Q. x16 (TMP_REG_0) is caller-saved
        // and clobbering it here is safe: the relocated prologue runs before
        // any instruction that could depend on it.
        _ Mov(TMP_REG_0, dst_vmaddr);
        if (opc == 0b00)
          _ ldr(S(rt), MemOperand(TMP_REG_0, 0));
        else if (opc == 0b01)
          _ ldr(D(rt), MemOperand(TMP_REG_0, 0));
        else
          _ ldr(Q(rt), MemOperand(TMP_REG_0, 0));
      }
    } else if (inst_is_adr(inst)) {
      PLOGD.printf("%d:relo <adr> at %p", relocated_insn_count++, relo_cur_src_vmaddr(ctx));

      int64_t offset = decode_immhi_immlo_offset(inst);
      addr_t dst_vmaddr = relo_cur_src_vmaddr(ctx) + offset;

      int rd = decode_rd(inst);

      {
        _ Mov(X(rd), dst_vmaddr);
        ;
      }
    } else if (inst_is_adrp(inst)) {
      PLOGD.printf("%d:relo <adrp> at %p", relocated_insn_count++, relo_cur_src_vmaddr(ctx));

      int64_t offset = decode_immhi_immlo_zero12_offset(inst);
      addr_t dst_vmaddr = relo_cur_src_vmaddr(ctx) + offset;
      dst_vmaddr = arm64_trunc_page(dst_vmaddr);

      int rd = decode_rd(inst);

      {
        _ Mov(X(rd), dst_vmaddr);
        ;
      }
    } else if (inst_is_b_cond(inst)) {
      PLOGD.printf("%d:relo <b_cond> at %p", relocated_insn_count++, relo_cur_src_vmaddr(ctx));

      int64_t offset = decode_imm19_offset(inst);
      addr_t dst_vmaddr = relo_cur_src_vmaddr(ctx) + offset;

      if (branch_direct(dst_vmaddr, inst, 19, 5)) {
        // direct conditional branch kept (BTYPE reset, BTI-exempt)
      } else {
        // absolute form, out of branch range: invert the condition so the
        // branch skips the following absolute jump when it would fall through
        arm64_inst_t branch_instr = inst;
        {
          char cond = bits(inst, 0, 3);
          cond = cond ^ 1;
          set_bits(branch_instr, 0, 3, cond);

          int64_t offset = 4 * 3;
          uint32_t imm19 = offset >> 2;
          set_bits(branch_instr, 5, 23, imm19);
        }

        auto dst_label = RelocLabel::withData(dst_vmaddr);
        _ AppendRelocLabel(dst_label);

        {
          _ Emit(branch_instr);
          {
            _ Ldr(TMP_REG_0, dst_label);
            _ br(TMP_REG_0);
          }
        }
      }
    } else if (inst_is_compare_b(inst)) {
      PLOGD.printf("%d:relo <compare_b> at %p", relocated_insn_count++, relo_cur_src_vmaddr(ctx));

      int64_t offset = decode_imm19_offset(inst);
      addr_t dst_vmaddr = relo_cur_src_vmaddr(ctx) + offset;

      if (branch_direct(dst_vmaddr, inst, 19, 5)) {
        // direct CBZ/CBNZ kept (BTYPE reset, BTI-exempt)
      } else {
        arm64_inst_t branch_instr = inst;
        {
          char op = bit(inst, 24);
          op = op ^ 1;
          set_bit(branch_instr, 24, op);

          int64_t offset = 4 * 3;
          uint32_t imm19 = offset >> 2;
          set_bits(branch_instr, 5, 23, imm19);
        }

        auto dst_label = RelocLabel::withData(dst_vmaddr);
        _ AppendRelocLabel(dst_label);

        {
          _ Emit(branch_instr);
          {
            _ Ldr(TMP_REG_0, dst_label);
            _ br(TMP_REG_0);
          }
        }
      }
    } else if (inst_is_test_b(inst)) {
      PLOGD.printf("%d:relo <test_b> at %p", relocated_insn_count++, relo_cur_src_vmaddr(ctx));

      int64_t offset = decode_imm14_offset(inst);
      addr_t dst_vmaddr = relo_cur_src_vmaddr(ctx) + offset;

      if (branch_direct(dst_vmaddr, inst, 14, 5)) {
        // direct TBZ/TBNZ kept (BTYPE reset, BTI-exempt)
      } else {
        arm64_inst_t branch_instr = inst;
        {
          char op = bit(inst, 24);
          op = op ^ 1;
          set_bit(branch_instr, 24, op);

          int64_t offset = 4 * 3;
          uint32_t imm14 = offset >> 2;
          set_bits(branch_instr, 5, 18, imm14);
        }

        auto dst_label = RelocLabel::withData(dst_vmaddr);
        _ AppendRelocLabel(dst_label);

        {
          _ Emit(branch_instr);
          {
            _ Ldr(TMP_REG_0, dst_label);
            _ br(TMP_REG_0);
          }
        }
      }
    } else {
      _ Emit(inst);
    }

    ctx->buffer_cursor += sizeof(arm64_inst_t);
  }
#undef _

  // update origin
  int new_origin_len = (addr_t)ctx->buffer_cursor - (addr_t)ctx->buffer;
  ctx->origin->reset(ctx->origin->addr, new_origin_len);

  // TODO: if last instr is unlink branch, ignore it
  ctx->tail_br_offset = 0;
  if (branch) {
    // remember where the tail starts BEFORE emitting: LiteralLdrBranch emits
    // [ldr x16, #imm19][br x16] (+ .quad appended by RelocBind), so the br
    // sits at tail_start + 4
    uint32_t tail_start = turbo_assembler_.GetCodeBuffer()->GetBufferSize();
    CodeGen codegen(&turbo_assembler_);
    codegen.LiteralLdrBranch(ctx->origin->addr + ctx->origin->size);
    ctx->tail_br_offset = tail_start + 4;
  }

  // Bind all labels
  turbo_assembler_.RelocBind();

  // Generate executable code. When the caller pre-allocated a near block
  // (dst_vmaddr set), write into it so the tail branch can be a direct `b`
  // (BTI-transparent); otherwise use the generic allocator.
  {
    if (ctx->dst_vmaddr != 0) {
      turbo_assembler_.SetRealizedAddress((void *)ctx->dst_vmaddr);
    }
    auto code = AssemblyCodeBuilder::FinalizeFromTurboAssembler(&turbo_assembler_);
    ctx->relocated = code;
  }

  // BTI safety: rewrite the tail `br x16` into a direct `b origin+size` when
  // the distance fits the ARM64 b range. A direct branch is exempt from BTI
  // (indirect branches must land on `bti c`, which the middle of a system
  // library function is not); this makes hooking BTI-enabled system libs
  // (libdl __loader_dlopen etc.) work on Android 13+.
  if (branch && ctx->tail_br_offset && ctx->relocated) {
    addr_t from = ctx->relocated->addr + ctx->tail_br_offset;
    addr_t to = ctx->origin->addr + ctx->origin->size;
    int64_t delta = (int64_t)to - (int64_t)from;
    PLOGD.printf("[relo] tail br @buf+%u relocated=%p from=%p to=%p delta=%lld",
                 ctx->tail_br_offset, (void *)ctx->relocated->addr, (void *)from, (void *)to, (long long)delta);
    if (llabs(delta) < ((1 << 25) << 2)) {
      uint32_t b_inst = 0x14000000u | (((uint32_t)(delta >> 2)) & 0x03FFFFFFu);
      DobbyCodePatch((void *)from, (uint8_t *)&b_inst, sizeof(b_inst));
    }
  }
  return 0;
}

void GenRelocateCode(void *buffer, CodeMemBlock *origin, CodeMemBlock *relocated, bool branch) {
  relo_ctx_t ctx = {0};

  ctx.buffer = ctx.buffer_cursor = (uint8_t *)buffer;
  ctx.buffer_size = origin->size;

  ctx.src_vmaddr = (addr_t)origin->addr;
  ctx.dst_vmaddr = (addr_t)relocated->addr;

  ctx.origin = origin;

  relo_relocate(&ctx, branch);

  // FinalizeFromTurboAssembler returns nullptr when exec memory is exhausted;
  // report an empty relocation so the caller fails with DOBBY_ERR_MEMORY
  // instead of dereferencing a null descriptor
  if (ctx.relocated == nullptr) {
    PLOGE.printf("[insn relocate] failed to realize relocated code");
    relocated->reset(0, 0);
    return;
  }

  relocated->reset(ctx.relocated->addr, ctx.relocated->size);
  // ctx.relocated is only a descriptor for the exec block already owned by
  // the allocator; the caller keeps its own CodeMemBlock
  delete ctx.relocated;
}

void GenRelocateCodeAndBranch(void *buffer, CodeMemBlock *origin, CodeMemBlock *relocated) {
  GenRelocateCode(buffer, origin, relocated, true);
}

#endif
