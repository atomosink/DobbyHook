#pragma once

#include "dobby/common.h"

struct MemRange {
  addr_t start;
  addr_t end;
  size_t size;

  MemRange(addr_t start, size_t size) : start(start), end(0), size(size) {
    end = start + size;
  }

  void reset(addr_t start, size_t size) {
    this->start = start;
    this->size = size;
    end = start + size;
  }
};

struct MemBlock : MemRange {
  addr_t addr;

  MemBlock() : MemRange(0, 0), addr(0) {
  }

  MemBlock(addr_t addr, size_t size) : MemRange(addr, size), addr(addr) {
  }

  void reset(addr_t addr, size_t size) {
    MemRange::reset(addr, size);
    this->addr = addr;
  }
};

struct MemoryArena : MemRange {
  addr_t addr;
  addr_t cursor_addr;

  dobby::vector<MemBlock *> memory_blocks;
  // blocks returned via freeMemBlock, reused by allocMemBlock (first-fit)
  dobby::vector<MemBlock *> free_blocks;

  MemoryArena(addr_t addr, size_t size) : MemRange(addr, size), addr(addr), cursor_addr(addr) {
  }

  // pop a freed block big enough for `size` (first-fit), or nullptr. Callers
  // that must prefer recycled blocks across ALL arenas before bump-allocating
  // from any arena tail use this (see MemoryAllocator::allocateExecBlock).
  MemBlock *takeFreeBlock(size_t size);

  virtual MemBlock *allocMemBlock(size_t size);
  // bump-allocate from the unused tail, ignoring the free-list. The near
  // allocator needs this: a recycled block can sit anywhere in the arena,
  // outside the ±128MB window the entry `b` patch has to reach.
  MemBlock *bumpAllocMemBlock(size_t size);
  void freeMemBlock(MemBlock *block);
};

using CodeMemBlock = MemBlock;
using CodeMemoryArena = MemoryArena;

#if 0
struct CodeMemoryArena : MemoryArena {
  CodeMemoryArena(addr_t addr, size_t size) : MemoryArena(addr, size) {
  }

  CodeMemBlock *allocateCodeMemBlock(size_t size) {
    return allocMemBlock(size);
  }
};
#endif

using DataMemBlock = MemBlock;
using DataMemoryArena = MemoryArena;

#if 0
struct DataMemoryArena : MemoryArena {
public:
  DataMemoryArena(addr_t addr, size_t size) : MemoryArena(addr, size) {
  }

  DataMemBlock *allocateDataMemBlock(size_t size) {
    return allocMemBlock(size);
  }
};
#endif

class NearMemoryAllocator;
class MemoryAllocator {
  friend class NearMemoryAllocator;

private:
  dobby::vector<CodeMemoryArena *> code_arenas;
  dobby::vector<DataMemoryArena *> data_arenas;

  // delayed reclamation: deallocated code blocks are held for RETIRE_DELAY_US
  // before returning to the arena free-list, so threads already executing
  // inside a small gate block finish before its memory can be reused (mirrors
  // shadowhook's 15s delayed free). Only touched under the Interceptor lock.
  static constexpr uint64_t RETIRE_DELAY_US = 15 * 1000 * 1000;
  struct RetiredBlock {
    addr_t addr;
    uint32_t size;
    uint64_t retire_at_us;
  };
  dobby::vector<RetiredBlock> retired_blocks;

  static uint64_t monotonicUs();
  CodeMemoryArena *findCodeArena(addr_t addr);
  void flushRetiredBlocks();

private:
  static MemoryAllocator *shared_allocator;
  static void initInstance();

public:
  static MemoryAllocator *SharedAllocator();

public:
  // nullptr when the arena mmap / permission change failed
  CodeMemoryArena *allocateCodeMemoryArena(uint32_t size);
  // Callers own the returned CodeMemBlock structs: after retiring the block
  // via deallocateExecBlock they may delete the struct. The allocator only
  // tracks the address range for delayed reuse. nullptr on allocation failure
  // (callers must report DOBBY_ERR_MEMORY, never abort the host process).
  CodeMemBlock *allocateExecBlock(uint32_t size);
  // retire a code block for delayed reuse (only addr/size are captured; the
  // caller may free its descriptor right after). The exec memory must not be
  // touched until it is handed out again. Safe under the Interceptor lock.
  void deallocateExecBlock(CodeMemBlock *block);
  // raw-pointer forms: the block descriptor is released here, nullptr on failure
  uint8_t *allocateExecMemory(uint32_t size);
  uint8_t *allocateExecMemory(uint8_t *buffer, uint32_t buffer_size);

  // data side mirrors the exec contract: RW arenas, nullptr when the mmap /
  // permission change failed (callers must not dereference the result blindly)
  DataMemoryArena *allocateDataMemoryArena(uint32_t size);
  DataMemBlock *allocateDataBlock(uint32_t size);
  uint8_t *allocateDataMemory(uint32_t size);
  uint8_t *allocateDataMemory(uint8_t *buffer, uint32_t buffer_size);
};