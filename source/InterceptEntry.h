#pragma once

#include <stdint.h>
#include "dobby/common.h"
#include "PlatformUnifiedInterface/MemoryAllocator.h"

typedef enum { kFunctionInlineHook, kInstructionInstrument } InterceptEntryType;

class InterceptRouting;

// one chained-hook layer: a "gate" (literal-ldr-branch) whose embedded slot
// holds the address of the next-older layer's replace function, or the
// relocated original code for the first layer. Calling the gate (the "origin"
// handed to a replace function) jumps to that target. Chain mutations rewrite
// slots with single pointer-sized stores instead of re-patching the entry.
typedef struct ChainLink {
  dobby_func_ptr_t replace_func; // user replace function
  CodeMemBlock *gate_block;      // exec block containing the gate code (null until chain mode for layer 1)
  addr_t gate_addr;              // entry point of the gate (the "origin")
  addr_t slot_addr;              // address of the mutable slot inside gate_block
  bool removed;                  // true once unhooked (handle invalidated)
} ChainLink;

typedef struct InterceptEntry {
  uint32_t id;
  InterceptEntryType type;
  InterceptRouting *routing;

  union {
    addr_t addr;
    addr_t patched_addr;
  };
  uint32_t patched_size;

  addr_t relocated_addr;
  uint32_t relocated_size;

  uint8_t origin_insns[256];
  uint32_t origin_insn_size;

  // replace-function chain for chained inline hooks; index 0 is the first
  // (oldest) hook, the last element is the current head. Each link's "origin"
  // is its gate (slot -> previous layer's replace, or relocated_addr for the
  // first layer).
  dobby::vector<ChainLink *> replace_chain;

  // pointer-chain mode: active once a second hook lands on this address. The
  // entry is patched once to a jump into `gate_head_block` (a literal-ldr-branch
  // whose mutable slot is rewritten on every chain mutation).
  bool chain_mode;
  CodeMemBlock *gate_head_block;  // gate-head block (chain mode; null otherwise)
  addr_t gate_head_slot_addr;     // address of the mutable gate-head slot (chain mode)

  // per-entry recursion-guard stub (null when the guard could not be built):
  // the entry patch jumps here, the stub checks the per-thread frame stack
  // and dispatches to the chain head (or the relocated code on re-entry).
  CodeMemBlock *enter_stub_block;

  // fresh-entry dispatch target for the recursion-guard stub (its machine
  // code reads this field by address on every call): the first replace
  // function for a single hook, the gate-head block address once chained.
  // Kept in sync by the hook/chain mutations -- the value only changes when
  // the entry enters pointer-chain mode, so chain add/remove never touches it.
  addr_t rec_guard_target_cache;

  InterceptEntry(InterceptEntryType type, addr_t address);
} InterceptEntry;