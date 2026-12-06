#include "dobby/dobby_internal.h"

#include "InterceptRouting/Routing/InstructionInstrument/InstructionInstrumentRouting.h"
#include "InterceptRouting/Routing/InstructionInstrument/instrument_routing_handler.h"

#include "TrampolineBridge/ClosureTrampolineBridge/common_bridge_handler.h"

void instrument_forward_handler(InterceptEntry *entry, DobbyRegisterContext *ctx) {
  auto routing = static_cast<InstructionInstrumentRouting *>(entry->routing);
  if (routing->pre_handler) {
    auto handler = (dobby_instrument_callback_t)routing->pre_handler;
    (*handler)((void *)entry->patched_addr, ctx);
  }

  // set prologue bridge next hop address as relocated instructions
  set_routing_bridge_next_hop(ctx, (void *)entry->relocated_addr);
}

void instrument_leave_handler(InterceptEntry *entry, DobbyRegisterContext *ctx) {
  auto routing = static_cast<InstructionInstrumentRouting *>(entry->routing);
  // The leave closure is entered by a direct branch from the relocated code,
  // so x30 (pushed at the closure entry, readable at [ctx->sp - 8]) is the
  // real caller's return address.
  uintptr_t caller = *(uintptr_t *)(ctx->sp - 8);
  if (routing->post_handler) {
    auto handler = (dobby_instrument_callback_t)routing->post_handler;
    uintptr_t ret_into_tramp = ctx->lr;  // blr return address: back into the leave epilogue
    ctx->lr = caller;                    // expose the real caller to the callback
    (*handler)((void *)entry->patched_addr, ctx);
    ctx->lr = ret_into_tramp;            // the bridge returns into the leave epilogue
  }
  // epilogue: ldr x30; add sp; br x16 -> back to the caller, stack balanced
  set_routing_bridge_next_hop(ctx, (void *)caller);
}

void instrument_routing_dispatch(InterceptEntry *entry, DobbyRegisterContext *ctx) {
  instrument_forward_handler(entry, ctx);
}
