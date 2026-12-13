
#include "dobby/dobby_internal.h"
#include "core/arch/Cpu.h"

#include "dobby/sig_forward.h"
#include "Interceptor.h"

#include <errno.h>
#include <setjmp.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {

// ---------------------------------------------------------------------------
// SIGSEGV/SIGBUS protection for the patch write (bytesig-style, thread-local)
// ---------------------------------------------------------------------------
//
// The write below can fault if the target page is concurrently unmapped (e.g. a
// dlclose racing the patch) or made inaccessible between the mprotect and the
// store. A fault is recovered with siglongjmp back to the protected region and
// reported as an error instead of killing the process.
//
// The handler chain is shared with DobbyGotHook: whoever installs later saves
// the earlier handler(s) as its predecessor and forwards any signal that does
// not belong to it (dobby::ForwardSignalToPrevious). Signals inside a protected
// region (thread-local jbuf set) never reach the predecessor.

static __thread sigjmp_buf *g_patch_sig_jbuf = nullptr;
static struct sigaction g_patch_prev_sa[2]; // [0] = SIGSEGV, [1] = SIGBUS
static bool g_patch_prev_valid[2] = {false, false};
static bool g_patch_sig_installed = false;

void patch_sig_handler(int sig, siginfo_t *si, void *ctx) {
  if (g_patch_sig_jbuf != nullptr) {
    siglongjmp(*g_patch_sig_jbuf, 1);
  }
  // forward: not ours, hand it to the previous handler
  int idx = (sig == SIGSEGV) ? 0 : 1;
  dobby::ForwardSignalToPrevious(sig, si, ctx, &g_patch_prev_sa[idx], g_patch_prev_valid[idx]);
}

void install_patch_sig() {
  if (g_patch_sig_installed) return;
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = patch_sig_handler;
  sa.sa_flags = SA_SIGINFO | SA_RESTART;
  sigemptyset(&sa.sa_mask);
  if (sigaction(SIGSEGV, &sa, &g_patch_prev_sa[0]) == 0) g_patch_prev_valid[0] = true;
  if (sigaction(SIGBUS, &sa, &g_patch_prev_sa[1]) == 0) g_patch_prev_valid[1] = true;
  g_patch_sig_installed = true;
}

// Publish the patched bytes with an atomic store wherever the width and
// alignment allow, so a thread executing through the region reads either the
// old or the new instructions, never a torn mix. ARM64 guarantees single-copy
// atomicity for aligned stores of up to 16 bytes (ldxp/stxp for 16). Falls
// back to memcpy for unaligned or odd sizes.
void patch_atomic_write(void *address, const uint8_t *buffer, uint32_t buffer_size) {
  uintptr_t addr = (uintptr_t)address;
  if (buffer_size == 4 && (addr & 3u) == 0) {
    uint32_t value;
    memcpy(&value, buffer, sizeof(value));
    __atomic_store_n((uint32_t *)addr, value, __ATOMIC_SEQ_CST);
  } else if (buffer_size == 8 && (addr & 7u) == 0) {
    uint64_t value;
    memcpy(&value, buffer, sizeof(value));
    __atomic_store_n((uint64_t *)addr, value, __ATOMIC_SEQ_CST);
  } else if (buffer_size == 16 && (addr & 15u) == 0) {
    __int128_t value;
    memcpy(&value, buffer, sizeof(value));
    __atomic_store_n((__int128_t *)addr, value, __ATOMIC_SEQ_CST);
  } else {
    memcpy((void *)addr, buffer, buffer_size);
  }
}

} // namespace

int DobbyCodePatch(void *address, uint8_t *buffer, uint32_t buffer_size) {
  // Serialize against concurrent hook/instrument/destroy (which patch code while
  // holding the same recursive lock): a bare mprotect + write + icache flush
  // racing another patch on the same or adjacent code is a torn-instruction /
  // stale-cache window. The recursive mutex makes the internal (already-locked)
  // call sites below safe. Direct callers get mutual exclusion with all hook ops.
  Interceptor::ScopedLock patch_lock;

#if defined(__ANDROID__) || defined(__linux__)
  int page_size = (int)sysconf(_SC_PAGESIZE);
  uintptr_t start = (uintptr_t)address;
  // page of the last patched byte; never touch the page beyond the range
  // (when the range ends exactly on a page boundary, ALIGN_FLOOR(start+size)
  // would point at the next, possibly unmapped, page and mprotect fails ENOMEM)
  uintptr_t patch_page = ALIGN_FLOOR(start, page_size);
  uintptr_t patch_end_page = ALIGN_FLOOR(start + buffer_size - 1, page_size);

  // original protections, captured before the pages are made writable. A patch
  // may land on a page the owner still needs writable (a data-resident
  // trampoline, a GOT page) or non-executable; restoring a hardcoded r-x would
  // silently take PROT_WRITE away and fault the owner's next store.
  int page_prot = PROT_READ | PROT_EXEC;
  bool page_known = OSMemory::QueryProt((void *)patch_page, &page_prot);
  int end_page_prot = PROT_READ | PROT_EXEC;
  bool end_page_known = true;
  if (patch_page != patch_end_page)
    end_page_known = OSMemory::QueryProt((void *)patch_end_page, &end_page_prot);

  // change page permission as rwx
  if (mprotect((void *)patch_page, page_size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
    PLOGE.printf("DobbyCodePatch: mprotect(+w) failed on %p: %s", (void *)patch_page, strerror(errno));
    return -1;
  }
  if (patch_page != patch_end_page &&
      mprotect((void *)patch_end_page, page_size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
    PLOGE.printf("DobbyCodePatch: mprotect(+w) failed on %p: %s", (void *)patch_end_page, strerror(errno));
    mprotect((void *)patch_page, page_size, page_prot);
    return -1;
  }

  // publish the patched bytes, guarded against a fault (e.g. the page being
  // concurrently unmapped between the mprotect and the store)
  install_patch_sig();
  sigjmp_buf jbuf;
  g_patch_sig_jbuf = &jbuf;
  int faulted = sigsetjmp(jbuf, 1);
  if (faulted == 0) {
    patch_atomic_write(address, buffer, buffer_size);
  }
  g_patch_sig_jbuf = nullptr;

  // restore page permission. The bytes are already published, so a failed
  // restore is reported (the page would stay writable) rather than returned as
  // a patch error, which would make callers roll back an applied patch.
  if (!page_known) {
    PLOGE.printf("DobbyCodePatch: %p protection unknown, restored as r-x", (void *)patch_page);
    page_prot = PROT_READ | PROT_EXEC;
  }
  if (!end_page_known) {
    PLOGE.printf("DobbyCodePatch: %p protection unknown, restored as r-x", (void *)patch_end_page);
    end_page_prot = PROT_READ | PROT_EXEC;
  }
  if (mprotect((void *)patch_page, page_size, page_prot) != 0) {
    PLOGE.printf("DobbyCodePatch: restore failed on %p: %s", (void *)patch_page, strerror(errno));
  }
  if (patch_page != patch_end_page &&
      mprotect((void *)patch_end_page, page_size, end_page_prot) != 0) {
    PLOGE.printf("DobbyCodePatch: restore failed on %p: %s", (void *)patch_end_page, strerror(errno));
  }

  addr_t clear_start_ = (addr_t)address;
  ClearCache((void *)clear_start_, (void *)(clear_start_ + buffer_size));

  if (faulted != 0) {
    PLOGE.printf("DobbyCodePatch: write faulted at %p (page likely unmapped)", address);
    return -1;
  }
#endif
  return 0;
}