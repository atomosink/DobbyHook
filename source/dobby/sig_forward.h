#pragma once

#include <signal.h>

namespace dobby {

// Forward a signal that does not belong to the current SIGSEGV/SIGBUS guard to
// the previously installed handler chain. Shared by the code-patch guard
// (code-patch-tool-posix.cc) and the GOT-hook guard (GotHook.cc) so the two
// forwarding paths can never drift: whoever installs later chains to whoever
// was installed earlier, and the chain always ends at the system default.
// Contract: both guards install once, never uninstall, and only claim signals
// raised inside their own thread-local protected regions (the sigjmp check in
// each handler runs before this forward).
inline void ForwardSignalToPrevious(int sig, siginfo_t *si, void *ctx, const struct sigaction *prev,
                                    bool prev_valid) {
  if (prev_valid) {
    if (prev->sa_flags & SA_SIGINFO) {
      if (prev->sa_sigaction != NULL) {
        prev->sa_sigaction(sig, si, ctx);
        return;
      }
    } else if (prev->sa_handler == SIG_DFL) {
      signal(sig, SIG_DFL);
      raise(sig);
      return;
    } else if (prev->sa_handler == SIG_IGN) {
      return;
    } else if (prev->sa_handler != NULL) {
      prev->sa_handler(sig);
      return;
    }
  }
  signal(sig, SIG_DFL);
  raise(sig);
}

} // namespace dobby
