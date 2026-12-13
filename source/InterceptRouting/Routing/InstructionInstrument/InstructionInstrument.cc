#include "dobby/dobby_internal.h"

#include "Interceptor.h"
#include "InterceptRouting/InterceptRouting.h"
#include "InterceptRouting/Routing/InstructionInstrument/InstructionInstrumentRouting.h"
#include "OperationRecord/OperationRecord.h"

PUBLIC int DobbyInstrument(void *address, dobby_instrument_callback_t pre_handler) {
  return DobbyInstrumentEx(address, pre_handler, nullptr);
}

PUBLIC int DobbyInstrumentEx(void *address, dobby_instrument_callback_t pre_handler, dobby_instrument_callback_t post_handler) {
  if (!address) {
    PLOGE.printf("address is 0x0.\n");
    return DOBBY_ERR_BAD_ARG;
  }
  if (pre_handler == nullptr && post_handler == nullptr) {
    PLOGE.printf("both pre_handler and post_handler are null.\n");
    return DOBBY_ERR_BAD_ARG;
  }

  addr_t hook_addr = (addr_t)address;
  addr_t lookup_addr = hook_addr;

#if defined(ANDROID)
  void *page_align_address = (void *)ALIGN_FLOOR(lookup_addr, OSMemory::PageSize());
  if (!OSMemory::SetPermission(page_align_address, OSMemory::PageSize(), kReadExecute)) {
    return DOBBY_ERR_PATCH;
  }
#endif

  PLOGD.printf("\n\n----- [DobbyInstrument:%p] -----", (void *)lookup_addr);

  Interceptor::ScopedLock hook_lock;

  auto entry = Interceptor::SharedInstance()->find(lookup_addr);
  if (entry) {
    if (entry->type == kFunctionInlineHook)
      PLOGE.printf("%p already inline-hooked, can't instrument.", (void *)lookup_addr);
    else
      PLOGE.printf("%p already been instrumented.", (void *)lookup_addr);
    dobby::OperationLogger::Record(kDobbyOpInstrument, (void *)lookup_addr, 0, 0, 0, DOBBY_ERR_CONFLICT);
    return DOBBY_ERR_CONFLICT;
  }

  entry = new InterceptEntry(kInstructionInstrument, hook_addr);

  auto routing = new InstructionInstrumentRouting(entry, pre_handler, post_handler);
  routing->Prepare();
  routing->DispatchRouting();
  if (routing->Commit() == -1) {
    int rc = routing->LastError(); // fine-grained cause (short fn / memory / patch)
    delete routing;
    delete entry;
    dobby::OperationLogger::Record(kDobbyOpInstrument, (void *)lookup_addr, 0, 0, 0, rc);
    return rc;
  }

  Interceptor::SharedInstance()->add(entry);

  dobby::OperationLogger::Record(kDobbyOpInstrument, (void *)lookup_addr, 0, 0, 0, 0);
  return 0;
}
