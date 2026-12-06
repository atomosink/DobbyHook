#pragma once

#include "MemoryAllocator/AssemblyCodeBuilder.h"

CodeBufferBase *GenerateNormalTrampolineBuffer(addr_t from, addr_t to);

// generate a trampoline from `src` to `dst` padded to exactly `required_size`
// bytes; used to re-patch a chained hook into the existing patch slot so the
// first hook's relocated-code tail jump (patched_addr + required_size) stays valid
CodeBufferBase *GenerateChainTrampoline(addr_t src, addr_t dst, uint32_t required_size);

// generate a "gate": literal-ldr-branch with the branch target embedded at a
// known offset inside the buffer (the mutable slot). If required_size > 0, pad
// with NOPs after the slot to exactly required_size (used for the entry
// gate-head, which must fill the origin_insn_size patch slot so the relocated
// tail jump stays valid). Reports the slot offset via slot_offset_out.
CodeBufferBase *GenerateGateBuffer(addr_t src, addr_t slot_value, uint32_t required_size, uint32_t *slot_offset_out);

// build a chain-layer gate block: code reads the embedded slot and branches to
// it; the slot initially holds `slot_value`. Returns the block (exec memory)
// or null. `slot_addr_out` receives the address of the mutable slot.
CodeMemBlock *GenerateChainGateBlock(addr_t anchor, addr_t slot_value, addr_t *slot_addr_out);

// rewrite a chain slot with a single pointer-sized store
int PatchChainSlot(addr_t slot_addr, addr_t value);

// patch the entry of `entry` to a gate head (literal-ldr-branch padded to the
// patch slot) whose slot initially points at `head_target`; enters chain mode
int PatchEntryAsGateHead(InterceptEntry *entry, addr_t head_target);
