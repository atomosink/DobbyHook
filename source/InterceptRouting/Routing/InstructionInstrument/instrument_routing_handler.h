#pragma once

#include "dobby/dobby_internal.h"

extern "C" {
void instrument_routing_dispatch(InterceptEntry *entry, DobbyRegisterContext *ctx);
void instrument_leave_handler(InterceptEntry *entry, DobbyRegisterContext *ctx);
}