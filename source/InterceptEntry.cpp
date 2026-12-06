#include "InterceptEntry.h"
#include "Interceptor.h"

InterceptEntry::InterceptEntry(InterceptEntryType type, addr_t address) {
  this->type = type;
  this->routing = nullptr;
  this->patched_size = 0;
  this->relocated_addr = 0;
  this->relocated_size = 0;
  this->origin_insn_size = 0;
  this->chain_mode = false;
  this->gate_head_block = nullptr;
  this->gate_head_slot_addr = 0;
  this->enter_stub_block = nullptr;
  this->rec_guard_target_cache = 0;

  this->patched_addr = address;
  this->id = Interceptor::SharedInstance()->count();
}