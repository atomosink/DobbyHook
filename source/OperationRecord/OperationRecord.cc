#include "OperationRecord.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dobby/utility_macro.h"

namespace dobby {

// address -> module/symbol names, resolved lazily by the query API only:
// recording stays inside the interceptor lock and must not take the linker
// lock (dl_iterate_phdr) that a concurrent dlopen might hold, on pain of a
// hook/destroy/dlopen lock-order inversion.
//
// Bounded ring instead of an ever-growing list: this library lives inside a
// host process that may hook/unhook for hours, and an unbounded audit log is a
// slow memory leak there. Once full, the oldest record is overwritten.
//
// The stored form drops module/symbol: those 256 bytes are resolved by the
// query API anyway, so keeping them per record would multiply the footprint
// of every retained operation by five.
struct OperationEntry {
  int type;
  void *address;
  dobby_func_ptr_t replace_func;
  dobby_func_ptr_t origin_func;
  dobby_hook_handle_t handle;
  int result;
  uint64_t timestamp_us;
  uint64_t thread_id;
};

static constexpr uint32_t kMaxRecords = 512;
// allocated on the first record: a static ring would sit in the shipped image
// (the build forces zero-initialized data out of .bss) even for users who never
// hook anything
static OperationEntry *g_records = nullptr;
static uint32_t g_next = 0;  // next write slot
static uint32_t g_count = 0; // retained records, oldest first from g_next - g_count
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

void OperationLogger::Record(int type, void *address, dobby_func_ptr_t replace_func, dobby_func_ptr_t origin_func,
                             dobby_hook_handle_t handle, int result) {
  if (address == nullptr)
    return;

  OperationEntry rec;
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
  if (g_records == nullptr) {
    g_records = (OperationEntry *)calloc(kMaxRecords, sizeof(OperationEntry));
    if (g_records == nullptr) {
      // the audit log is best effort: dropping a record must never fail a hook
      pthread_mutex_unlock(&g_lock);
      return;
    }
  }
  g_records[g_next] = rec;
  g_next = (g_next + 1) % kMaxRecords;
  if (g_count < kMaxRecords)
    g_count++;
  pthread_mutex_unlock(&g_lock);
}

} // namespace dobby

// Resolve outside the log lock. Use dladdr for host tests and builds without
// the optional Android resolver. Unresolved names stay empty.
static void ResolveSymbol(void *address, char *module, size_t module_size, char *symbol, size_t symbol_size) {
  module[0] = '\0';
  symbol[0] = '\0';

#if defined(__ANDROID__) && defined(DOBBY_HAS_SYMBOL_RESOLVER)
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
  if (capacity == 0)
    return 0;
  if (records == nullptr)
    return -1;

  // snapshot the matching records (oldest first) under the log lock; resolve
  // module/symbol after releasing it
  uint32_t written = 0;
  {
    pthread_mutex_lock(&dobby::g_lock);
    // walk the ring oldest first
    uint32_t start = (dobby::g_next + dobby::kMaxRecords - dobby::g_count) % dobby::kMaxRecords;
    for (uint32_t i = 0; i < dobby::g_count && written < capacity; ++i) {
      const auto &entry = dobby::g_records[(start + i) % dobby::kMaxRecords];
      if (entry.address != address)
        continue;
      auto &out = records[written++];
      memset(&out, 0, sizeof(out));
      out.type = entry.type;
      out.address = entry.address;
      out.replace_func = entry.replace_func;
      out.origin_func = entry.origin_func;
      out.handle = entry.handle;
      out.result = entry.result;
      out.timestamp_us = entry.timestamp_us;
      out.thread_id = entry.thread_id;
    }
    pthread_mutex_unlock(&dobby::g_lock);
  }

  // the header contract is "*count receives the number of entries written", so a
  // caller can iterate records[0 .. *count) safely; a small capacity simply
  // truncates the visible history instead of reporting a length the buffer lacks
  *count = written;
  if (written > 0) {
    // All records in this snapshot refer to the same address.
    auto &first = records[0];
    ResolveSymbol(address, first.module, sizeof(first.module), first.symbol, sizeof(first.symbol));
    for (uint32_t i = 1; i < written; ++i) {
      memcpy(records[i].module, first.module, sizeof(first.module));
      memcpy(records[i].symbol, first.symbol, sizeof(first.symbol));
    }
  }
  return 0;
}
