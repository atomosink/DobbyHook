#include "GotHookInternal.h"
#include "dobby/sig_forward.h"
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
namespace dobby_got {
namespace {
thread_local sigjmp_buf *jump = nullptr;
pthread_once_t once = PTHREAD_ONCE_INIT;
struct sigaction previous[2];
bool valid[2] = {}, ready = false;
void handler(int sig, siginfo_t *info, void *context) {
  if (jump) siglongjmp(*jump, 1);
  unsigned index = sig == SIGSEGV ? 0 : 1;
  dobby::ForwardSignalToPrevious(sig, info, context, &previous[index], valid[index]);
}
void initialize() {
  struct sigaction action{};
  action.sa_sigaction = handler; action.sa_flags = SA_SIGINFO | SA_RESTART;
  sigemptyset(&action.sa_mask);
  valid[0] = sigaction(SIGSEGV, &action, &previous[0]) == 0;
  valid[1] = sigaction(SIGBUS, &action, &previous[1]) == 0;
  ready = valid[0] && valid[1];
}
int load(void *, uintptr_t address, uintptr_t *value) {
  pthread_once(&once, initialize);
  if (!ready || address % sizeof(uintptr_t)) return kWrite;
  sigjmp_buf buffer; auto old = jump;
  if (sigsetjmp(buffer, 1)) { jump = old; return kWrite; }
  jump = &buffer;
  *value = __atomic_load_n((uintptr_t *)address, __ATOMIC_ACQUIRE);
  jump = old; return 0;
}
int cas(void *, uintptr_t address, uintptr_t *expected, uintptr_t desired) {
  pthread_once(&once, initialize);
  if (!ready || address % sizeof(uintptr_t)) return kWrite;
  sigjmp_buf buffer; auto old = jump;
  if (sigsetjmp(buffer, 1)) { jump = old; return kWrite; }
  jump = &buffer;
  bool swapped = __atomic_compare_exchange_n((uintptr_t *)address, expected, desired, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  jump = old; return swapped ? 0 : kConflict;
}
int permission(void *, uintptr_t address, size_t size, int prot) { return mprotect((void *)address, size, prot) ? kWrite : 0; }
int maps(void *, dobby::vector<Range> *out) {
  FILE *fp = fopen("/proc/self/maps", "r");
  if (!fp) return kWrite;
  char *line = nullptr; size_t capacity = 0;
  while (getline(&line, &capacity, fp) >= 0) {
    unsigned long begin, end; char perms[5];
    if (sscanf(line, "%lx-%lx %4s", &begin, &end, perms) != 3 || begin >= end) { free(line); fclose(fp); return kWrite; }
    int prot = (perms[0] == 'r' ? PROT_READ : 0) | (perms[1] == 'w' ? PROT_WRITE : 0) | (perms[2] == 'x' ? PROT_EXEC : 0);
    out->push_back({begin, end, prot});
  }
  bool error = ferror(fp); free(line); fclose(fp); return error ? kWrite : 0;
}
int restore_pages(Entry *entry, const MemoryOps &ops) {
  int result = 0;
  for (size_t i = entry->pages.size(); i-- > 0;) {
    auto &p = entry->pages[i];
    if (!p.raised) continue;
    if (ops.permission(ops.context, p.address, ops.page_size, p.original)) result = kRecovery;
    else p.raised = false;
  }
  return result;
}
int raise_pages(Entry *entry, const MemoryOps &ops) {
  dobby::vector<Range> ranges;
  if (ops.maps(ops.context, &ranges)) return kWrite;
  for (auto &p : entry->pages) {
    bool seen = false;
    for (auto range : ranges) if (p.address >= range.begin && p.address <= range.end && ops.page_size <= range.end - p.address) {
      seen = true;
      if (!(range.prot & PROT_READ) || (range.prot != p.original && (!p.raised || range.prot != (p.original | PROT_WRITE)))) return kConflict;
      break;
    }
    if (!seen) return kWrite;
  }
  for (auto &p : entry->pages) {
    if (p.original & PROT_WRITE || p.raised) continue;
    if (ops.permission(ops.context, p.address, ops.page_size, p.original | PROT_WRITE)) {
      return restore_pages(entry, ops) ? kRecovery : kWrite;
    }
    p.raised = true;
  }
  return 0;
}
}
bool read_memory(uintptr_t address, void *out, size_t size) {
  pthread_once(&once, initialize);
  if (!ready || !address || !out || !size) return false;
  sigjmp_buf buffer; auto old = jump;
  if (sigsetjmp(buffer, 1)) { jump = old; return false; }
  jump = &buffer; memcpy(out, (void *)address, size); jump = old; return true;
}
MemoryOps system_ops() { return {nullptr, permission, load, cas, maps, (size_t)sysconf(_SC_PAGESIZE)}; }
bool Entry::pending() const {
  for (auto s : slots) if (s.owned) return true;
  for (auto p : pages) if (p.raised) return true;
  return false;
}
bool valid_output(dobby_func_ptr_t *output, const dobby::vector<uintptr_t> &slots) {
  if (!output) return true;
  if ((uintptr_t)output % alignof(void *)) return false;
  for (auto addr : slots) if ((uintptr_t)output == addr) return false;
  return true;
}
int prepare_entry(Entry *entry, const MemoryOps &ops, const dobby::vector<uintptr_t> &addresses) {
  if (!ops.page_size || (ops.page_size & (ops.page_size - 1)) || addresses.empty()) return kBadArg;
  dobby::vector<Range> ranges;
  if (ops.maps(ops.context, &ranges)) return kWrite;
  for (auto addr : addresses) {
    if (addr % sizeof(uintptr_t)) return kElf;
    for (auto s : entry->slots) if (s.address == addr) return kElf;
    uintptr_t value;
    if (ops.load(ops.context, addr, &value)) return kWrite;
    entry->slots.push_back({addr, value, false});
    uintptr_t page = addr & ~(ops.page_size - 1);
    bool exists = false;
    for (auto p : entry->pages) if (p.address == page) exists = true;
    if (exists) continue;
    bool found = false;
    for (auto r : ranges) if (page >= r.begin && page <= r.end && ops.page_size <= r.end - page && (r.prot & PROT_READ)) {
      entry->pages.push_back({page, r.prot, false}); found = true; break;
    }
    if (!found) return kWrite;
  }
  std::sort(entry->pages.begin(), entry->pages.end(), [](const Page &a, const Page &b) { return a.address < b.address; });
  return 0;
}
int restore_entry(Entry *entry, const MemoryOps &ops) {
  if (!entry->pending()) { entry->active = false; return 0; }
  int rc = raise_pages(entry, ops);
  if (rc) return rc;
  int failure = 0;
  for (size_t i = entry->slots.size(); i-- > 0;) {
    auto &s = entry->slots[i];
    if (!s.owned) continue;
    uintptr_t expected = entry->replacement;
    int result = ops.cas(ops.context, s.address, &expected, s.original);
    if (!result || (result == kConflict && expected == s.original)) s.owned = false;
    else if (!failure) failure = result;
  }
  if (restore_pages(entry, ops)) failure = kRecovery;
  if (!entry->pending()) entry->active = false;
  return failure;
}
int install_entry(Entry *entry, const MemoryOps &ops, dobby_func_ptr_t *origin, bool *published) {
  for (const auto &s : entry->slots)
    if (origin && ((uintptr_t)origin % alignof(void *) || (uintptr_t)origin == s.address)) return kBadArg;
  if (entry->slots.empty() || entry->active || entry->pending()) return kBadArg;
  uintptr_t original = entry->slots[0].original;
  if (origin) {
    for (auto s : entry->slots) if (!s.original || s.original != original) return kConflict;
    if (*published && (uintptr_t)__atomic_load_n(origin, __ATOMIC_ACQUIRE) != original) return kConflict;
  }
  int rc = raise_pages(entry, ops);
  if (rc) return rc;
  if (origin && !*published) { __atomic_store_n(origin, (void *)original, __ATOMIC_RELEASE); *published = true; }
  int failure = 0;
  for (auto &s : entry->slots) {
    uintptr_t expected = s.original;
    int result = ops.cas(ops.context, s.address, &expected, entry->replacement);
    if (result) { failure = result; break; }
    s.owned = true;
  }
  if (restore_pages(entry, ops)) failure = kRecovery;
  if (failure) {
    int rollback = restore_entry(entry, ops);
    return rollback || entry->pending() ? kRecovery : failure;
  }
  entry->active = true; return 0;
}
}
