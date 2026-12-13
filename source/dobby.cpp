#include "dobby/dobby_internal.h"
#include "Interceptor.h"
#include "OperationRecord/OperationRecord.h"

#include <plog/Log.h>
#include <plog/Init.h>
#include <plog/Formatters/FuncMessageFormatter.h>
#if defined(ANDROID)
#include <plog/Appenders/AndroidAppender.h>
#endif

__attribute__((constructor)) static void ctor() {
#if !defined(PLOG_DISABLE_LOGGING)
#if defined(ANDROID)
  static plog::AndroidAppender<plog::FuncMessageFormatter> *appender =
      new plog::AndroidAppender<plog::FuncMessageFormatter>("Dobby");
  plog::init(plog::debug, appender);
#endif

  PLOGD.printf("================================");
  PLOGD.printf("Dobby");
  PLOGD.printf("dobby in debug log mode, disable with cmake flag \"-DDOBBY_DEBUG=OFF\"");
  PLOGD.printf("================================");
#endif

// enable the near-branch plugin by default: with it active every entry patch
// is a single 4-byte `b` instruction -- an aligned single word store is
// atomic on ARM64, so concurrent callers never observe a torn entry. The
// remaining bytes of the prologue stay untouched (relocated copies live in
// the trampoline), so even a thread that already fetched the old first
// instruction keeps executing consistent original code.
#ifdef DOBBY_NEAR_BRANCH
  dobby_enable_near_branch_trampoline();
#endif
}

PUBLIC const char *DobbyGetVersion(void) {
  return DOBBY_BUILD_VERSION;
}

// restore a hooked address to its original instructions, retiring the chain
// layer gate blocks and the relocated code block (delayed reclamation), and
// freeing the chain links and the entry itself
static int RestoreEntry(InterceptEntry *entry) {
  if (DobbyCodePatch((void *)entry->patched_addr, entry->origin_insns, entry->origin_insn_size) == -1) {
    PLOGE.printf("[destroy] restore patch failed");
    return -1;
  }
  if (entry->type == kFunctionInlineHook) {
    for (auto *link : entry->replace_chain) {
      if (link->gate_block) {
        MemoryAllocator::SharedAllocator()->deallocateExecBlock(link->gate_block);
        delete link->gate_block;
      }
      Interceptor::unregisterHandle(link);
      delete link;
    }
    entry->replace_chain.clear();
    if (entry->gate_head_block) {
      MemoryAllocator::SharedAllocator()->deallocateExecBlock(entry->gate_head_block);
      delete entry->gate_head_block;
    }
    entry->gate_head_block = nullptr;
    if (entry->enter_stub_block) {
      MemoryAllocator::SharedAllocator()->deallocateExecBlock(entry->enter_stub_block);
      delete entry->enter_stub_block;
    }
    entry->enter_stub_block = nullptr;
  }
  // the routing destructor retires the relocated exec block and frees the
  // trampoline buffer / block metadata
  if (entry->routing) {
    delete entry->routing;
    entry->routing = nullptr;
  }
  Interceptor::SharedInstance()->remove((addr_t)entry->patched_addr);
  delete entry;
  return 0;
}

PUBLIC int DobbyDestroy(void *address) {
  // Serialize against concurrent DobbyHook/DobbyInstrument/DobbyDestroy;
  // nested find/remove take the same recursive lock.
  Interceptor::ScopedLock hook_lock;

  auto entry = Interceptor::SharedInstance()->find((addr_t)address);
  if (entry) {
    if (entry->type == kFunctionInlineHook && entry->chain_mode) {
      if (entry->replace_chain.size() > 1) {
        // pop the head (LIFO): point the gate head at the previous head's
        // replace and retire the popped layer's gate block. Patch first, and
        // only mutate the chain after the patch succeeded: on failure the
        // entry state stays untouched so the chain stays consistent.
        auto *head = entry->replace_chain.back();
        auto *prev = entry->replace_chain[entry->replace_chain.size() - 2];
        if (PatchChainSlot(entry->gate_head_slot_addr, (addr_t)prev->replace_func) == -1) {
          PLOGE.printf("[destroy] chain slot patch failed");
          dobby::OperationLogger::Record(kDobbyOpDestroy, address, (dobby_func_ptr_t)head->replace_func, 0,
                                         (dobby_hook_handle_t)head, DOBBY_ERR_PATCH);
          return DOBBY_ERR_PATCH;
        }
        dobby_func_ptr_t popped_replace = (dobby_func_ptr_t)head->replace_func;
        head->removed = true;
        if (head->gate_block) {
          MemoryAllocator::SharedAllocator()->deallocateExecBlock(head->gate_block);
          delete head->gate_block;
        }
        head->gate_block = nullptr;
        entry->replace_chain.pop_back();
        Interceptor::unregisterHandle(head);
        delete head;
        dobby::OperationLogger::Record(kDobbyOpDestroy, address, popped_replace, 0, 0, 0);
        return 0;
      }
      // single layer left in chain mode: fall through to full restore
    }
    dobby_func_ptr_t head_replace = 0;
    dobby_hook_handle_t head_handle = 0;
    if (entry->type == kFunctionInlineHook && entry->replace_chain.size() > 0) {
      head_replace = (dobby_func_ptr_t)entry->replace_chain.back()->replace_func;
      head_handle = (dobby_hook_handle_t)entry->replace_chain.back();
    }
    int rc = RestoreEntry(entry);
    if (rc == -1)
      rc = DOBBY_ERR_PATCH; // the restore code patch failed
    dobby::OperationLogger::Record(kDobbyOpDestroy, address, head_replace, 0, head_handle, rc);
    return rc;
  }

  return DOBBY_ERR_NOT_HOOKED;
}

PUBLIC int DobbyQueryEntryState(void *address, dobby_entry_state_t *state) {
  if (address == nullptr || state == nullptr)
    return -1;
  memset(state, 0, sizeof(*state));

  Interceptor::ScopedLock hook_lock;
  auto *entry = Interceptor::SharedInstance()->find((addr_t)address);
  if (entry == nullptr)
    return 0; // not hooked: hooked = 0, everything else zero

  state->hooked = 1;
  state->origin_func = (dobby_func_ptr_t)entry->relocated_addr;
  if (entry->type == kFunctionInlineHook) {
    state->chain_mode = entry->chain_mode ? 1 : 0;
    state->layer_count = (uint32_t)entry->replace_chain.size();
    if (entry->replace_chain.size() > 0) {
      state->head_replace = entry->replace_chain.back()->replace_func;
      state->head_handle = (dobby_hook_handle_t)entry->replace_chain.back();
    }
  }
  return 0;
}

PUBLIC int DobbyIsHooked(void *address) {
  // find() takes the recursive lock itself; the explicit lock matches the
  // convention of the other entry points in this file.
  Interceptor::ScopedLock hook_lock;
  return Interceptor::SharedInstance()->find((addr_t)address) != nullptr ? 1 : 0;
}

PUBLIC int DobbyHookCount(void) {
  Interceptor::ScopedLock hook_lock;
  return Interceptor::SharedInstance()->count();
}

PUBLIC int DobbyUnhook(dobby_hook_handle_t handle) {
  if (handle == nullptr)
    return DOBBY_ERR_BAD_ARG;
  // Serialize against concurrent hook/destroy/unhook; the recursive lock makes
  // the DobbyDestroy re-entry below safe.
  Interceptor::ScopedLock hook_lock;

  // validate membership first: a stale handle (already unhooked or fully
  // restored, memory possibly freed) must not be dereferenced
  if (!Interceptor::isRegisteredHandle(handle))
    return DOBBY_ERR_NOT_HOOKED; // never registered or already removed

  auto *link = (ChainLink *)handle;
  auto *entry = Interceptor::SharedInstance()->findByChainLink(link);
  if (entry == nullptr)
    return DOBBY_ERR_NOT_HOOKED; // never registered or already removed

  // removing the last remaining layer is a full restore
  if (entry->replace_chain.size() == 1) {
    auto *patched_address = (void *)entry->patched_addr;
    auto removed_replace = link->replace_func;
    int rc = DobbyDestroy(patched_address);
    dobby::OperationLogger::Record(kDobbyOpUnhook, patched_address, removed_replace, 0, handle, rc);
    return rc;
  }

  // locate the link's position in the chain
  size_t idx = 0;
  for (; idx < entry->replace_chain.size(); idx++) {
    if (entry->replace_chain[idx] == link)
      break;
  }
  if (idx == entry->replace_chain.size())
    return DOBBY_ERR_NOT_HOOKED;

  // rewire the predecessor's origin (or the gate head for the head layer) to
  // skip this layer, so the rest of the chain stays intact
  addr_t prev_target = (idx == 0) ? entry->relocated_addr : (addr_t)entry->replace_chain[idx - 1]->replace_func;
  addr_t slot_to_rewrite =
      (idx == entry->replace_chain.size() - 1) ? entry->gate_head_slot_addr : entry->replace_chain[idx + 1]->slot_addr;

  if (PatchChainSlot(slot_to_rewrite, prev_target) == -1) {
    dobby::OperationLogger::Record(kDobbyOpUnhook, (void *)entry->patched_addr, (dobby_func_ptr_t)link->replace_func,
                                   0, handle, DOBBY_ERR_PATCH);
    return DOBBY_ERR_PATCH;
  }

  dobby_func_ptr_t removed_replace = (dobby_func_ptr_t)link->replace_func;
  dobby_hook_handle_t removed_handle = (dobby_hook_handle_t)link;
  link->removed = true;
  if (link->gate_block) {
    MemoryAllocator::SharedAllocator()->deallocateExecBlock(link->gate_block);
    delete link->gate_block;
  }
  link->gate_block = nullptr;
  entry->replace_chain.erase(entry->replace_chain.begin() + idx);
  Interceptor::unregisterHandle(link);
  delete link;
  dobby::OperationLogger::Record(kDobbyOpUnhook, (void *)entry->patched_addr, removed_replace, 0, removed_handle, 0);
  return 0;
}
