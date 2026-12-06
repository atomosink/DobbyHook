#pragma once

#include "InterceptEntry.h"
#include "MemoryAllocator/AssemblyCodeBuilder.h"
#include "InstructionRelocation/InstructionRelocation.h"
#include "TrampolineBridge/Trampoline/Trampoline.h"

class InterceptRouting {
public:
  explicit InterceptRouting(InterceptEntry *entry) : entry_(entry) {
    entry->routing = this;

    origin_ = nullptr;
    relocated_ = nullptr;

    trampoline_ = nullptr;
    trampoline_buffer_ = nullptr;
    trampoline_target_ = 0;
    last_error_ = DOBBY_ERR_PATCH;
  }

  virtual void DispatchRouting() = 0;

  // frees the pending trampoline buffer and this routing's block descriptors;
  // exec memory is retired via deallocateExecBlock (delayed reclamation),
  // which only captures the address range, so deleting the descriptors right
  // after is safe. origin_ is pure metadata describing the patched address
  // range at the target.
  virtual ~InterceptRouting() {
    if (trampoline_buffer_)
      delete trampoline_buffer_;
    if (origin_)
      delete origin_;
    if (relocated_) {
      MemoryAllocator::SharedAllocator()->deallocateExecBlock(relocated_);
      delete relocated_;
      relocated_ = nullptr;
    }
    if (trampoline_) {
      MemoryAllocator::SharedAllocator()->deallocateExecBlock(trampoline_);
      delete trampoline_;
      trampoline_ = nullptr;
    }
  }

  virtual void Prepare();

  // 0 on success, -1 if the prologue patch failed (caller must roll back).
  // on failure the fine-grained cause is available via LastError():
  // DOBBY_ERR_SHORT_FUNC / DOBBY_ERR_MEMORY / DOBBY_ERR_PATCH
  virtual int Active();

  int Commit();

  // fine-grained error code of the last failed step (DOBBY_ERR_*); valid once
  // Prepare/DispatchRouting/Commit reported failure
  int LastError() const {
    return last_error_;
  }

  void SetLastError(int code) {
    last_error_ = code;
  }

  InterceptEntry *GetInterceptEntry();

  void SetTrampolineBuffer(CodeBufferBase *buffer) {
    trampoline_buffer_ = buffer;
  }

  CodeBufferBase *GetTrampolineBuffer() {
    return trampoline_buffer_;
  }

  // transfer buffer ownership out (the destructor would otherwise free it);
  // used when a temporary routing generates a buffer that outlives it
  CodeBufferBase *ReleaseTrampolineBuffer() {
    auto *buffer = trampoline_buffer_;
    trampoline_buffer_ = nullptr;
    return buffer;
  }

  CodeMemBlock *GetRelocatedBlock() { return relocated_; }

  void SetTrampolineTarget(addr_t address) {
    trampoline_target_ = address;
  }

  addr_t GetTrampolineTarget() {
    return trampoline_target_;
  }

protected:
  bool GenerateRelocatedCode();

  bool GenerateTrampolineBuffer(addr_t src, addr_t dst);

protected:
  InterceptEntry *entry_;

  CodeMemBlock *origin_;
  CodeMemBlock *relocated_;

  CodeMemBlock *trampoline_;
  // trampoline buffer before active
  CodeBufferBase *trampoline_buffer_;
  addr_t trampoline_target_;

  // fine-grained failure cause of the last step (DOBBY_ERR_*); consulted by
  // the public API entry points when an operation fails inside the routing
  int last_error_;
};
