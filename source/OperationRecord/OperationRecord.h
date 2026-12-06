#pragma once

#include <pthread.h>
#include <stdint.h>

#include "dobby.h"

namespace dobby {

// Hook operation audit log: one record per DobbyHook*/DobbyUnhook/DobbyDestroy/
// DobbyInstrument call against a valid address, kept even after the entry is
// fully restored. Recording happens inside the interceptor lock (call sites
// already hold it); queries only take the log lock and never touch entries, so
// no lock-order interaction with the interceptor table. Module/symbol names
// are resolved lazily by the query API (outside the interceptor lock), keeping
// the recording path free of dl_iterate_phdr's linker lock.
class OperationLogger {
public:
  static void Record(int type, void *address, dobby_func_ptr_t replace_func, dobby_func_ptr_t origin_func,
                     dobby_hook_handle_t handle, int result);
};

} // namespace dobby