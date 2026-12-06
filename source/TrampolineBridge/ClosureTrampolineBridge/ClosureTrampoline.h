#pragma once

#include "dobby/dobby_internal.h"

#ifdef __cplusplus
extern "C" {
#endif //__cplusplus

typedef struct {
  void *address;
  int size;
  void *carry_handler;
  void *carry_data;
} ClosureTrampolineEntry;

// pointer to runtime-generated machine code entry (closure bridge)
typedef void *asm_func_t;

asm_func_t get_closure_bridge();

#ifdef __cplusplus
}
#endif //__cplusplus

class ClosureTrampoline {
private:
  static dobby::vector<ClosureTrampolineEntry> *trampolines_;

public:
  static ClosureTrampolineEntry *CreateClosureTrampoline(void *carry_data, void *carry_handler);
};
