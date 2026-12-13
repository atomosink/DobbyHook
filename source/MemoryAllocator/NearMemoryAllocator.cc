#include "NearMemoryAllocator.h"

#include <pthread.h>

#include "dobby/dobby_internal.h"

#include "PlatformUtil/ProcessRuntimeUtility.h"

using namespace dobby;

#define KB (1024uLL)
#define MB (1024uLL * KB)

#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))

NearMemoryAllocator *NearMemoryAllocator::shared_allocator = nullptr;
static pthread_once_t near_allocator_once_ = PTHREAD_ONCE_INIT;

void NearMemoryAllocator::initInstance() {
  NearMemoryAllocator::shared_allocator = new NearMemoryAllocator();
}

NearMemoryAllocator *NearMemoryAllocator::SharedAllocator() {
  // pthread_once so a concurrent first call can never double-new the singleton:
  // two racing allocators would each register their own arenas and hand out
  // overlapping near blocks
  pthread_once(&near_allocator_once_, NearMemoryAllocator::initInstance);
  return NearMemoryAllocator::shared_allocator;
}

MemBlock *NearMemoryAllocator::allocateNearBlockFromDefaultAllocator(uint32_t size, addr_t pos, size_t search_range,
                                                                     bool executable) {
  addr_t min_valid_addr, max_valid_addr;
  min_valid_addr = pos - search_range;
  max_valid_addr = pos + search_range;

  // reuse a freed block first: without this, chain gate-heads allocated near
  // an entry are retired to free_blocks on unhook but never handed out again,
  // so hook/unhook cycles keep mmap-ing fresh arenas
  auto allocateFromFreeList = [&](MemoryArena *arena, uint32_t size) -> MemBlock * {
    for (auto iter = arena->free_blocks.begin(); iter != arena->free_blocks.end(); iter++) {
      auto block = *iter;
      if (block->size < size)
        continue;
      if (block->addr < min_valid_addr || block->addr + size > max_valid_addr)
        continue;
      arena->free_blocks.erase(iter);
      block->reset(block->addr, size);
      PLOGD.printf("[near memory allocator] reuse freed block %p(%p)", block->addr, size);
      return block;
    }
    return nullptr;
  };

  auto allocateFromDefaultArena = [&](MemoryArena *arena, uint32_t size) -> addr_t {
    addr_t unused_mem_start = arena->cursor_addr;
    addr_t unused_mem_end = arena->addr + arena->size;

    // check if unused region total out of search range
    if (unused_mem_end < min_valid_addr || unused_mem_start > max_valid_addr)
      return 0;

    unused_mem_start = max(unused_mem_start, min_valid_addr);
    unused_mem_end = min(unused_mem_end, max_valid_addr);

    // check if invalid
    if (unused_mem_start >= unused_mem_end)
      return 0;

    // check if has sufficient memory
    if (unused_mem_end - unused_mem_start < size)
      return 0;

    PLOGD.printf(
        "[near memory allocator] unused memory from default allocator %p(%p), within pos: %p, serach_range: %p",
        unused_mem_start, size, pos, search_range);
    return unused_mem_start;
  };

  MemoryArena *arena = nullptr;
  addr_t unused_mem = 0;
  if (executable) {
    // freed blocks first, then the unused arena tail
    for (auto iter = default_allocator->code_arenas.begin(); iter != default_allocator->code_arenas.end(); iter++) {
      auto block = allocateFromFreeList(*iter, size);
      if (block)
        return block;
    }
    for (auto iter = default_allocator->code_arenas.begin(); iter != default_allocator->code_arenas.end(); iter++) {
      arena = *iter;
      unused_mem = allocateFromDefaultArena(arena, size);
      if (!unused_mem)
        continue;

      break;
    }
  } else {
    for (auto iter = default_allocator->data_arenas.begin(); iter != default_allocator->data_arenas.end(); iter++) {
      arena = *iter;
      unused_mem = allocateFromDefaultArena(arena, size);
      if (!unused_mem)
        continue;
      break;
    }
  }

  if (!unused_mem)
    return nullptr;

  // skip the gap between the arena cursor and the near window. Both the
  // placeholder and the block itself must bump-allocate: a recycled free block
  // can live anywhere in the arena (outside the search window), and a zero-size
  // placeholder would pop an arbitrary free block off the list and shrink it to
  // 0, losing that range for good.
  // FIXME: return the placeholder to the free-list instead of burning it
  auto placeholder_block_size = unused_mem - arena->cursor_addr;
  if (placeholder_block_size != 0)
    arena->bumpAllocMemBlock(placeholder_block_size);

  auto block = arena->bumpAllocMemBlock(size);
  return block;
}

MemBlock *NearMemoryAllocator::allocateNearBlockFromUnusedRegion(uint32_t size, addr_t pos, size_t search_range,
                                                                 bool executable) {

  addr_t min_valid_addr, max_valid_addr;
  min_valid_addr = pos - search_range;
  max_valid_addr = pos + search_range;

  auto check_has_sufficient_memory_between_region = [&](MemRegion region, MemRegion next_region,
                                                        uint32_t size) -> addr_t {
    addr_t unused_mem_start = region.start + region.size;
    addr_t unused_mem_end = next_region.start;

    // check if unused region total out of search range
    if (unused_mem_end < min_valid_addr || unused_mem_start > max_valid_addr)
      return 0;

    // align
    unused_mem_start = ALIGN_FLOOR(unused_mem_start, 4);

    unused_mem_start = max(unused_mem_start, min_valid_addr);
    unused_mem_end = min(unused_mem_end, max_valid_addr);

    // check if invalid
    if (unused_mem_start >= unused_mem_end)
      return 0;

    // check if has sufficient memory
    if (unused_mem_end - unused_mem_start < size)
      return 0;

    PLOGD.printf("[near memory allocator] unused memory from unused region %p(%p), within pos: %p, serach_range: %p",
                 unused_mem_start, size, pos, search_range);
    return unused_mem_start;
  };

  addr_t unused_mem = 0;
  auto regions = ProcessRuntimeUtility::GetProcessMemoryLayout();
  for (size_t i = 0; i + 1 < regions.size(); i++) {
    unused_mem = check_has_sufficient_memory_between_region(regions[i], regions[i + 1], size);
    if (unused_mem == 0)
      continue;
    break;
  }

  if (!unused_mem)
    return nullptr;

  auto unused_arena_first_page_addr = (addr_t)ALIGN_FLOOR(unused_mem, OSMemory::PageSize());
  auto unused_arena_end_page_addr = ALIGN_FLOOR(unused_mem + size, OSMemory::PageSize());
  auto unused_arena_size = unused_arena_end_page_addr - unused_arena_first_page_addr + OSMemory::PageSize();
  auto unused_arena_addr = unused_arena_first_page_addr;

  if (OSMemory::Allocate(unused_arena_size, kNoAccess, (void *)unused_arena_addr) == nullptr) {
    PLOGE.printf("[near memory allocator] allocate fixed page failed %p", unused_arena_addr);
    return nullptr;
  }

  auto register_near_arena = [&](addr_t arena_addr, size_t arena_size) -> MemoryArena * {
    MemoryArena *arena = nullptr;
    if (executable) {
      arena = new CodeMemoryArena(arena_addr, arena_size);
      default_allocator->code_arenas.push_back(arena);
    } else {
      arena = new DataMemoryArena(arena_addr, arena_size);
      default_allocator->data_arenas.push_back(arena);
    }
    OSMemory::SetPermission((void *)arena->addr, arena->size, executable ? kReadExecute : kReadWrite);
    return arena;
  };

  auto unused_arena = register_near_arena(unused_arena_addr, unused_arena_size);

  // skip the gap between the arena start and the near window (see the default
  // allocator path: bump-allocate, and never allocate a zero-size placeholder)
  // FIXME: return the placeholder to the free-list instead of burning it
  auto placeholder_block_size = unused_mem - unused_arena->cursor_addr;
  if (placeholder_block_size != 0)
    unused_arena->bumpAllocMemBlock(placeholder_block_size);

  auto block = unused_arena->bumpAllocMemBlock(size);
  return block;
}

MemBlock *NearMemoryAllocator::allocateNearBlock(uint32_t size, addr_t pos, size_t search_range, bool executable) {
  MemBlock *result = nullptr;
  result = allocateNearBlockFromDefaultAllocator(size, pos, search_range, executable);
  if (!result) {
    result = allocateNearBlockFromUnusedRegion(size, pos, search_range, executable);
  }

  if (!result) {
    PLOGE.printf("[near memory allocator] allocate near block failed (%p, %p, %p)", size, pos, search_range);
  }
  return result;
}

uint8_t *NearMemoryAllocator::allocateNearExecMemory(uint32_t size, addr_t pos, size_t search_range) {
  auto block = allocateNearBlock(size, pos, search_range, true);
  if (!block)
    return nullptr;

  PLOGD.printf("[near memory allocator] allocate exec memory at: %p, size: %p", block->addr, block->size);
  return (uint8_t *)block->addr;
}

uint8_t *NearMemoryAllocator::allocateNearExecMemory(uint8_t *buffer, uint32_t buffer_size, addr_t pos,
                                                     size_t search_range) {
  auto mem = allocateNearExecMemory(buffer_size, pos, search_range);
  // no near block available (or the patch failed): report it to the caller,
  // which turns it into DOBBY_ERR_MEMORY. Patching through a null pointer or
  // aborting here would take the host process down with it.
  if (mem == nullptr)
    return nullptr;
  if (DobbyCodePatch(mem, buffer, buffer_size) == -1) {
    CodeMemBlock block((addr_t)mem, buffer_size);
    MemoryAllocator::SharedAllocator()->deallocateExecBlock(&block);
    return nullptr;
  }
  return mem;
}

uint8_t *NearMemoryAllocator::allocateNearDataMemory(uint32_t size, addr_t pos, size_t search_range) {
  auto block = allocateNearBlock(size, pos, search_range, false);
  if (!block)
    return nullptr;

  PLOGD.printf("[near memory allocator] allocate data memory at: %p, size: %p", block->addr, block->size);
  return (uint8_t *)block->addr;
}

uint8_t *NearMemoryAllocator::allocateNearDataMemory(uint8_t *buffer, uint32_t buffer_size, addr_t pos,
                                                     size_t search_range) {
  // the data variant: allocateNearExecMemory hands out an r-x block, so copying
  // the buffer into it faulted. A null block must not be copied into either.
  auto mem = allocateNearDataMemory(buffer_size, pos, search_range);
  if (mem == nullptr)
    return nullptr;
  memcpy(mem, buffer, buffer_size);
  return mem;
}
