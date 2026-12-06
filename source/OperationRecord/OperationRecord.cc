#include "OperationRecord.h"

#include <dlfcn.h>
#include <pthread.h>
#include <string.h>
#include <time.h>

#include "Interceptor.h"
#include "dobby/vector.h"

namespace dobby {

// address -> module/symbol names, resolved lazily by the query API only:
// recording stays inside the interceptor lock and must not take the linker
// lock (dl_iterate_phdr) that a concurrent dlopen might hold, on pain of a
// hook/destroy/dlopen lock-order inversion.
static dobby::vector<dobby_operation_record_t> g_records;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

void OperationLogger::Record(int type, void *address, dobby_func_ptr_t replace_func, dobby_func_ptr_t origin_func,
                             dobby_hook_handle_t handle, int result) {
  if (address == nullptr)
    return;

  dobby_operation_record_t rec;
  memset(&rec, 0, sizeof(rec));
  rec.type = type;
  rec.address = address;
  rec.replace_func = replace_func;
  rec.origin_func = origin_func;
  rec.handle = handle;
  rec.result = result;
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  rec.timestamp_us = (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
  rec.thread_id = (uint64_t)pthread_self();

  pthread_mutex_lock(&g_lock);
  g_records.push_back(rec);
  pthread_mutex_unlock(&g_lock);
}

} // namespace dobby

// Fill module/symbol from the address. On Android the vendored xDL resolves
// symbols even from stripped/compressed system tables (libart etc.), so use
// DobbyXdlAddr there; the host test build cannot compile the xDL plugin
// (bionic-only), so it falls back to dladdr to exercise the same code path.
// Best effort: unresolved fields stay empty.
static void ResolveSymbol(void *address, char *module, size_t module_size, char *symbol, size_t symbol_size) {
  module[0] = '\0';
  symbol[0] = '\0';

#if defined(__ANDROID__)
  DobbyXdlInfo info;
  memset(&info, 0, sizeof(info));
  void *cache = nullptr; // xdl_addr4 rejects a NULL cache outright; a fresh
                         // per-query cache keeps this call path lock-free
  if (DobbyXdlAddr(address, &info, &cache) != 1) {
    DobbyXdlAddrClean(&cache);
    return;
  }
  if (info.dli_fname != nullptr) {
    strncpy(module, info.dli_fname, module_size - 1);
    module[module_size - 1] = '\0';
  }
  if (info.dli_sname != nullptr) {
    strncpy(symbol, info.dli_sname, symbol_size - 1);
    symbol[symbol_size - 1] = '\0';
  }
  DobbyXdlAddrClean(&cache);
#else
  Dl_info info;
  memset(&info, 0, sizeof(info));
  if (dladdr(address, &info) == 0)
    return;
  if (info.dli_fname != nullptr) {
    strncpy(module, info.dli_fname, module_size - 1);
    module[module_size - 1] = '\0';
  }
  if (info.dli_sname != nullptr) {
    strncpy(symbol, info.dli_sname, symbol_size - 1);
    symbol[symbol_size - 1] = '\0';
  }
#endif
}

PUBLIC int DobbyQueryOperations(void *address, dobby_operation_record_t *records, uint32_t *count) {
  if (address == nullptr || count == nullptr)
    return -1;
  uint32_t capacity = *count;
  if (capacity > 0 && records == nullptr)
    return -1;

  // snapshot the matching records (oldest first) under the log lock; resolve
  // module/symbol after releasing it
  size_t total = 0;
  uint32_t written = 0;
  {
    pthread_mutex_lock(&dobby::g_lock);
    for (size_t i = 0; i < dobby::g_records.size(); ++i) {
      if (dobby::g_records[i].address != address)
        continue;
      if (written < capacity)
        records[written++] = dobby::g_records[i];
      total++;
    }
    pthread_mutex_unlock(&dobby::g_lock);
  }

  *count = (uint32_t)total;
  for (uint32_t i = 0; i < written; ++i)
    ResolveSymbol(records[i].address, records[i].module, sizeof(records[i].module), records[i].symbol,
                  sizeof(records[i].symbol));
  return 0;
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