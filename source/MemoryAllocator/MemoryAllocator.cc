#include "dobby/dobby_internal.h"

#include "PlatformUnifiedInterface/MemoryAllocator.h"

#include <pthread.h>
#include <time.h>
#include <cstdio>

MemBlock *MemoryArena::takeFreeBlock(size_t size) {
  // keep every block 8-byte aligned so embedded literal pools (chain slots)
  // stay publishable with a single atomic store
  size = ALIGN_CEIL(size, 8);

  for (auto iter = free_blocks.begin(); iter != free_blocks.end(); iter++) {
    auto block = *iter;
    if (block->size >= size) {
      free_blocks.erase(iter);
      block->reset(block->addr, size);
      return block;
    }
  }
  return nullptr;
}

MemBlock *MemoryArena::allocMemBlock(size_t size) {
  // keep every block 8-byte aligned: chain gate blocks embed an 8-byte
  // literal slot that PatchChainSlot publishes with a single atomic store
  size = ALIGN_CEIL(size, 8);

  // reuse a freed block first (first-fit)
  auto *block = takeFreeBlock(size);
  if (block)
    return block;

  return bumpAllocMemBlock(size);
}

MemBlock *MemoryArena::bumpAllocMemBlock(size_t size) {
  size = ALIGN_CEIL(size, 8);

  // insufficient memory
  if (this->end - this->cursor_addr < size) {
    return nullptr;
  }

  auto result = new MemBlock(cursor_addr, size);
  cursor_addr += size;
  return result;
}

void MemoryArena::freeMemBlock(MemBlock *block) {
  free_blocks.push_back(block);
}

uint64_t MemoryAllocator::monotonicUs() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
}

CodeMemoryArena *MemoryAllocator::findCodeArena(addr_t addr) {
  for (auto iter = code_arenas.begin(); iter != code_arenas.end(); iter++) {
    auto arena = static_cast<CodeMemoryArena *>(*iter);
    if (addr >= arena->addr && addr < arena->addr + arena->size)
      return arena;
  }
  return nullptr;
}

void MemoryAllocator::flushRetiredBlocks() {
  auto now = monotonicUs();
  for (auto iter = retired_blocks.begin(); iter != retired_blocks.end();) {
    if (now >= iter->retire_at_us) {
      auto arena = findCodeArena(iter->addr);
      if (arena)
        arena->freeMemBlock(new MemBlock(iter->addr, iter->size));
      iter = retired_blocks.erase(iter);
    } else {
      iter++;
    }
  }
}

MemoryAllocator *MemoryAllocator::shared_allocator = nullptr;
static pthread_once_t allocator_once_ = PTHREAD_ONCE_INIT;

void MemoryAllocator::initInstance() {
  MemoryAllocator::shared_allocator = new MemoryAllocator();
}

MemoryAllocator *MemoryAllocator::SharedAllocator() {
  // pthread_once so a concurrent first call can never double-new the singleton
  // (two threads racing the old null-check would leak one and race the other).
  pthread_once(&allocator_once_, MemoryAllocator::initInstance);
  return MemoryAllocator::shared_allocator;
}

CodeMemoryArena *MemoryAllocator::allocateCodeMemoryArena(uint32_t size) {
  // round up instead of asserting: this runs inside the host process, and an
  // unaligned request from any caller must not take it down
  uint32_t arena_size = ALIGN_CEIL(size, (uint32_t)OSMemory::PageSize());
  auto arena_addr = OSMemory::Allocate(arena_size, kNoAccess);
  // mmap can fail (address space exhausted). Without this check the arena is
  // registered at address 0 and every block carved out of it is patched to 0.
  if (arena_addr == nullptr) {
    PLOGE.printf("[memory allocator] mmap exec arena (%u bytes) failed", arena_size);
    return nullptr;
  }
  if (!OSMemory::SetPermission(arena_addr, arena_size, kReadExecute)) {
    PLOGE.printf("[memory allocator] exec arena (%u bytes) not made RX", arena_size);
    OSMemory::Free(arena_addr, arena_size);
    return nullptr;
  }

  auto result = new CodeMemoryArena((addr_t)arena_addr, (size_t)arena_size);
  code_arenas.push_back(result);
  return result;
}

CodeMemBlock *MemoryAllocator::allocateExecBlock(uint32_t size) {
  flushRetiredBlocks();

  CodeMemBlock *block = nullptr;
  // pass 1: recycled blocks across ALL arenas first. Without this global
  // pass an early arena with tail space always satisfies the request from
  // its cursor and freed blocks in later arenas are never handed out again,
  // so hook/unhook cycles keep opening new arenas.
  for (auto iter = code_arenas.begin(); iter != code_arenas.end(); iter++) {
    auto arena = static_cast<CodeMemoryArena *>(*iter);
    block = arena->takeFreeBlock(size);
    if (block)
      break;
  }
  // pass 2: bump-allocate from unused arena tails
  if (!block) {
    for (auto iter = code_arenas.begin(); iter != code_arenas.end(); iter++) {
      auto arena = static_cast<CodeMemoryArena *>(*iter);
      block = arena->allocMemBlock(size);
      if (block)
        break;
    }
  }
  if (!block) {
    // allocate new arena
    auto arena_size = ALIGN_CEIL(size, OSMemory::PageSize());
    auto arena = allocateCodeMemoryArena(arena_size);
    // report the failure instead of aborting: this library runs inside someone
    // else's process, so an exhausted address space must surface as a hook
    // error (DOBBY_ERR_MEMORY), not as a SIGABRT of the host app
    if (arena == nullptr)
      return nullptr;
    block = arena->allocMemBlock(size);
    if (block == nullptr)
      return nullptr;
  }

  PLOGD.printf("[memory allocator] allocate exec memory at: %p, size: %p", block->addr, block->size);
  return block;
}

uint8_t *MemoryAllocator::allocateExecMemory(uint32_t size) {
  auto block = allocateExecBlock(size);
  if (block == nullptr)
    return nullptr;
  auto addr = block->addr;
  delete block;
  return (uint8_t *)addr;
}
uint8_t *MemoryAllocator::allocateExecMemory(uint8_t *buffer, uint32_t buffer_size) {
  auto mem = allocateExecMemory(buffer_size);
  if (mem == nullptr)
    return nullptr;
  if (DobbyCodePatch(mem, buffer, buffer_size) == -1) {
    CodeMemBlock block((addr_t)mem, buffer_size);
    deallocateExecBlock(&block);
    return nullptr;
  }
  return mem;
}

DataMemoryArena *MemoryAllocator::allocateDataMemoryArena(uint32_t size) {
  uint32_t buffer_size = ALIGN_CEIL(size, OSMemory::PageSize());
  void *buffer = OSMemory::Allocate(buffer_size, kNoAccess);
  if (buffer == nullptr) {
    PLOGE.printf("[memory allocator] mmap data arena (%u bytes) failed", buffer_size);
    return nullptr;
  }
  if (!OSMemory::SetPermission(buffer, buffer_size, kReadWrite)) {
    PLOGE.printf("[memory allocator] data arena (%u bytes) not made RW", buffer_size);
    OSMemory::Free(buffer, buffer_size);
    return nullptr;
  }

  auto result = new DataMemoryArena((addr_t)buffer, (size_t)buffer_size);
  data_arenas.push_back(result);
  return result;
}

DataMemBlock *MemoryAllocator::allocateDataBlock(uint32_t size) {
  DataMemBlock *block = nullptr;
  for (auto iter = data_arenas.begin(); iter != data_arenas.end(); iter++) {
    auto arena = static_cast<DataMemoryArena *>(*iter);
    block = arena->allocMemBlock(size);
    if (block)
      break;
  }
  if (!block) {
    // a DATA arena: the old fallback carved the block out of a freshly
    // mprotected r-x code arena, so the first write to it faulted
    auto arena = allocateDataMemoryArena(ALIGN_CEIL(size, OSMemory::PageSize()));
    if (arena == nullptr)
      return nullptr;
    block = arena->allocMemBlock(size);
    if (block == nullptr)
      return nullptr;
  }

  PLOGD.printf("[memory allocator] allocate data memory at: %p, size: %p", block->addr, block->size);
  return block;
}

uint8_t *MemoryAllocator::allocateDataMemory(uint32_t size) {
  auto block = allocateDataBlock(size);
  if (block == nullptr)
    return nullptr;
  auto addr = block->addr;
  delete block;
  return (uint8_t *)addr;
}

uint8_t *MemoryAllocator::allocateDataMemory(uint8_t *buffer, uint32_t buffer_size) {
  auto mem = allocateDataMemory(buffer_size);
  if (mem == nullptr)
    return nullptr;
  memcpy(mem, buffer, buffer_size);
  return mem;
}

void MemoryAllocator::deallocateExecBlock(CodeMemBlock *block) {
  if (block == nullptr || block->addr == 0)
    return;
  flushRetiredBlocks();
  // capture the range by value (the caller keeps or frees its descriptor; a
  // fresh MemBlock is created when the range returns to the free-list). The
  // size is rounded up exactly like allocMemBlock does, so a recycled block
  // can satisfy the next same-shape request.
  retired_blocks.push_back(
      RetiredBlock{block->addr, (uint32_t)ALIGN_CEIL(block->size, 8), monotonicUs() + RETIRE_DELAY_US});
}
