#include "dobby/dobby_internal.h"

#include "Interceptor.h"
#include "InterceptRouting/Routing/FunctionInlineHook/FunctionInlineHookRouting.h"
#include "OperationRecord/OperationRecord.h"

// chain a new replace_func onto an already-hooked address. The first chained
// hook switches the entry to pointer-chain mode (patched once to a gate head);
// later hooks only rewrite the gate-head slot. Each layer gets a gate block
// whose slot points to the previous layer's replace (or the relocated original
// code for the first layer), so layers can be removed in any order.
static int ChainHook(InterceptEntry *entry, dobby_func_ptr_t replace_func, dobby_func_ptr_t *origin_func,
                     dobby_hook_handle_t *handle) {
  PLOGD.printf("----- [DobbyHook:%p] chained -----", entry->patched_addr);

  if (!entry->chain_mode) {
    // --- enter pointer-chain mode (second hook) ---
    // build the first layer's gate (origin -> relocated original code) and the
    // new layer's gate (origin -> first replace), then repatch the entry once
    // to a jump into the gate head pointing at the new replace. Everything is
    // built before the entry patch so a failure leaves the single-hook state
    // untouched.
    ChainLink *link_1 = entry->replace_chain[0];
    if (link_1 == nullptr) {
      dobby::OperationLogger::Record(kDobbyOpChainHook, (void *)entry->patched_addr, replace_func, 0, 0,
                                     DOBBY_ERR_NOT_HOOKED);
      return DOBBY_ERR_NOT_HOOKED;
    }

    addr_t gate_1_slot = 0;
    auto *gate_1 = GenerateChainGateBlock(entry->patched_addr, entry->relocated_addr, &gate_1_slot);
    if (gate_1 == nullptr) {
      dobby::OperationLogger::Record(kDobbyOpChainHook, (void *)entry->patched_addr, replace_func, 0, 0,
                                     DOBBY_ERR_MEMORY);
      return DOBBY_ERR_MEMORY;
    }

    auto *link_2 = new ChainLink();
    link_2->replace_func = replace_func;
    link_2->removed = false;
    link_2->gate_block =
        GenerateChainGateBlock(entry->patched_addr, (addr_t)link_1->replace_func, &link_2->slot_addr);
    if (link_2->gate_block == nullptr) {
      MemoryAllocator::SharedAllocator()->deallocateExecBlock(gate_1);
      delete gate_1;
      delete link_2;
      dobby::OperationLogger::Record(kDobbyOpChainHook, (void *)entry->patched_addr, replace_func, 0, 0,
                                     DOBBY_ERR_MEMORY);
      return DOBBY_ERR_MEMORY;
    }
    link_2->gate_addr = link_2->gate_block->addr;

    if (PatchEntryAsGateHead(entry, (addr_t)replace_func) == -1) {
      MemoryAllocator::SharedAllocator()->deallocateExecBlock(gate_1);
      delete gate_1;
      MemoryAllocator::SharedAllocator()->deallocateExecBlock(link_2->gate_block);
      delete link_2->gate_block;
      delete link_2;
      dobby::OperationLogger::Record(kDobbyOpChainHook, (void *)entry->patched_addr, replace_func, 0, 0,
                                     DOBBY_ERR_PATCH);
      return DOBBY_ERR_PATCH;
    }

    link_1->gate_block = gate_1;
    link_1->gate_addr = gate_1->addr;
    link_1->slot_addr = gate_1_slot;

    // from now on the guard stub's fresh-entry target is the gate-head block
    // (its mutable slot selects the live head); chain add/remove only rewrites
    // slots, so this cache value never changes again
    entry->rec_guard_target_cache = (addr_t)entry->gate_head_block->addr;

    entry->replace_chain.push_back(link_2);
    Interceptor::indexChainLink(link_2, entry);
    Interceptor::registerHandle(link_2);
    if (origin_func)
      *origin_func = (dobby_func_ptr_t)link_2->gate_addr;
    if (handle)
      *handle = (dobby_hook_handle_t)link_2;
    dobby::OperationLogger::Record(kDobbyOpChainHook, (void *)entry->patched_addr, replace_func,
                                   (dobby_func_ptr_t)link_2->gate_addr, (dobby_hook_handle_t)link_2, 0);
    return 0;
  }

  // --- already in pointer-chain mode: add a new head layer ---
  auto *link = new ChainLink();
  link->replace_func = replace_func;
  link->removed = false;
  link->gate_block = GenerateChainGateBlock(entry->patched_addr, (addr_t)entry->replace_chain.back()->replace_func,
                                            &link->slot_addr);
  if (link->gate_block == nullptr) {
    delete link;
    dobby::OperationLogger::Record(kDobbyOpChainHook, (void *)entry->patched_addr, replace_func, 0, 0,
                                   DOBBY_ERR_MEMORY);
    return DOBBY_ERR_MEMORY;
  }
  link->gate_addr = link->gate_block->addr;

  // point the gate head at the new replace, then record the link (readers see
  // either the old chain or the new one)
  if (PatchChainSlot(entry->gate_head_slot_addr, (addr_t)replace_func) == -1) {
    MemoryAllocator::SharedAllocator()->deallocateExecBlock(link->gate_block);
    delete link->gate_block;
    delete link;
    dobby::OperationLogger::Record(kDobbyOpChainHook, (void *)entry->patched_addr, replace_func, 0, 0,
                                   DOBBY_ERR_PATCH);
    return DOBBY_ERR_PATCH;
  }

  entry->replace_chain.push_back(link);
  Interceptor::indexChainLink(link, entry);
  Interceptor::registerHandle(link);
  if (origin_func)
    *origin_func = (dobby_func_ptr_t)link->gate_addr;
  if (handle)
    *handle = (dobby_hook_handle_t)link;
  dobby::OperationLogger::Record(kDobbyOpChainHook, (void *)entry->patched_addr, replace_func,
                                 (dobby_func_ptr_t)link->gate_addr, (dobby_hook_handle_t)link, 0);
  return 0;
}

static int InstallHookEx(addr_t hook_addr, dobby_func_ptr_t replace_func, dobby_func_ptr_t *origin_func,
                         dobby_hook_handle_t *handle) {
  addr_t lookup_addr = hook_addr;

#if defined(ANDROID)
  void *page_align_address = (void *)ALIGN_FLOOR(lookup_addr, OSMemory::PageSize());
  if (!OSMemory::SetPermission(page_align_address, OSMemory::PageSize(), kReadExecute)) {
    return DOBBY_ERR_PATCH;
  }
#endif

  PLOGD.printf("----- [DobbyHook:%p] -----", (void *)lookup_addr);

  // Hold the interceptor lock across the find-then-hook sequence so concurrent
  // hooks on the same address can't race. Nested find/add take the same
  // recursive lock.
  Interceptor::ScopedLock hook_lock;

  // check if already register
  auto entry = Interceptor::SharedInstance()->find(lookup_addr);
  if (entry) {
    if (entry->type != kFunctionInlineHook) {
      PLOGE.printf("%p already been instrumented, can't chain a hook.", (void *)lookup_addr);
      // documented contract: every call against a valid address is recorded,
      // including the ones rejected before any patch is attempted
      dobby::OperationLogger::Record(kDobbyOpHook, (void *)lookup_addr, replace_func, 0, 0, DOBBY_ERR_CONFLICT);
      return DOBBY_ERR_CONFLICT;
    }
    // dedupe: the same replace function can't hook the same address twice
    for (auto *link : entry->replace_chain) {
      if (!link->removed && link->replace_func == replace_func) {
        PLOGE.printf("%p already hooked by the same replace function", (void *)lookup_addr);
        dobby::OperationLogger::Record(kDobbyOpHook, (void *)lookup_addr, replace_func, 0, 0, DOBBY_ERR_DUPLICATE);
        return DOBBY_ERR_DUPLICATE;
      }
    }
    return ChainHook(entry, replace_func, origin_func, handle);
  }

  entry = new InterceptEntry(kFunctionInlineHook, hook_addr);
  auto *link = new ChainLink();
  link->replace_func = replace_func;
  link->gate_block = nullptr;
  link->gate_addr = 0;
  link->slot_addr = 0;
  link->removed = false;
  entry->replace_chain.push_back(link);

  auto *routing = new FunctionInlineHookRouting(entry, replace_func);
  routing->Prepare();
  routing->DispatchRouting();

  // only register the entry once the prologue patch actually succeeded;
  // otherwise drop it and leave the target untouched
  if (routing->Commit() == -1) {
    int rc = routing->LastError(); // fine-grained cause (short fn / memory / patch)
    delete link;
    delete routing;
    delete entry;
    dobby::OperationLogger::Record(kDobbyOpHook, (void *)lookup_addr, replace_func, 0, 0, rc);
    return rc;
  }

  // set origin func entry with as relocated instructions
  if (origin_func) {
    *origin_func = (dobby_func_ptr_t)entry->relocated_addr;
  }
  if (handle) {
    *handle = (dobby_hook_handle_t)link;
  }

  Interceptor::SharedInstance()->add(entry);
  Interceptor::registerHandle(link);

  dobby::OperationLogger::Record(kDobbyOpHook, (void *)lookup_addr, replace_func,
                                 (dobby_func_ptr_t)entry->relocated_addr, (dobby_hook_handle_t)link, 0);
  return 0;
}

PUBLIC int DobbyHookEx(void *address, dobby_func_ptr_t replace_func, dobby_func_ptr_t *origin_func,
                       dobby_hook_handle_t *handle) {
  if (handle)
    *handle = nullptr;
  if (!address) {
    PLOGE.printf("function address is 0x0");
    return -1;
  }
  return InstallHookEx((addr_t)address, replace_func, origin_func, handle);
}

PUBLIC int DobbyHook(void *address, dobby_func_ptr_t replace_func, dobby_func_ptr_t *origin_func) {
  return DobbyHookEx(address, replace_func, origin_func, nullptr);
}
