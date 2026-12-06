#pragma once

#include "MemoryAllocator/CodeBuffer/CodeBufferBase.h"

#include "AssemblerPseudoLabel.h"

class CodeBuffer;

namespace dobby {

class ExternalReference {
public:
  explicit ExternalReference(void *address) : address_(address) {
  }

  const void *address();

private:
  const void *address_;
};

class AssemblerBase {
public:
  explicit AssemblerBase(void *address);

  ~AssemblerBase();

  size_t pc_offset() const;

  CodeBuffer *GetCodeBuffer();

  void PseudoBind(AssemblerPseudoLabel *label);

  void RelocBind();

  void AppendRelocLabel(RelocLabel *label);

protected:
  dobby::vector<RelocLabel *> data_labels_;

public:
  virtual void *GetRealizedAddress();

  virtual void SetRealizedAddress(void *address);

  static void FlushICache(addr_t start, int size);

  static void FlushICache(addr_t start, addr_t end);

protected:
  CodeBuffer *buffer_;

  void *realized_addr_;
};

} // namespace dobby