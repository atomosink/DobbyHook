#define PLOG_OMIT_LOG_DEFINES
#include <plog/Log.h>

#include "TrampolineBridge/ClosureTrampolineBridge/common_bridge_handler.h"

PUBLIC void common_closure_bridge_handler(DobbyRegisterContext *ctx, ClosureTrampolineEntry *entry) {
  PLOGD.printf("common bridge handler: carry data: %p, carry handler: %p", (InterceptEntry *)entry->carry_data,
               entry->carry_handler);

  typedef void (*routing_handler_t)(InterceptEntry *, DobbyRegisterContext *);
  auto routing_handler = (routing_handler_t)entry->carry_handler;

  routing_handler((InterceptEntry *)entry->carry_data, ctx);
}
