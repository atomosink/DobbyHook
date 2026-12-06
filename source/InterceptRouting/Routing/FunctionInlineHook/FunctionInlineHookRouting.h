#pragma once

#include "dobby/dobby_internal.h"

#include "InterceptRouting/InterceptRouting.h"

#include "TrampolineBridge/ClosureTrampolineBridge/ClosureTrampoline.h"

class FunctionInlineHookRouting : public InterceptRouting {
public:
  FunctionInlineHookRouting(InterceptEntry *entry, dobby_func_ptr_t replace_func) : InterceptRouting(entry) {
    this->replace_func = replace_func;
  }

  void DispatchRouting() override;

private:
  void BuildRouting();

private:
  dobby_func_ptr_t replace_func;
};
