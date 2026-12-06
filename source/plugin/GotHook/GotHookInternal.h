#pragma once

#include "dobby.h"
#include "dobby/vector.h"
#include <elf.h>
#include <link.h>
#include <stdint.h>
#include <stddef.h>

namespace dobby_got {
constexpr int kBadArg = -1, kModule = -2, kElf = -3, kSymbol = -4, kWrite = -5;
constexpr int kConflict = -6, kRecovery = -7;
constexpr size_t kMaxRecords = 1 << 20;

struct Range { uintptr_t begin, end; int prot; };
struct Image {
  uintptr_t bias = 0;
  const Elf64_Phdr *phdr = nullptr;
  dobby::vector<Elf64_Phdr> headers;
  dobby::vector<Range> loads;
  char path[512] = {};
  bool same(const Image &other) const;
  bool contains(uintptr_t addr, size_t size, int prot) const;
};
bool add(uintptr_t a, uintptr_t b, uintptr_t *out);
bool read_memory(uintptr_t address, void *out, size_t size);
int init_image(const dl_phdr_info &info, Image *out);
int find_slots(const Image &image, const char *name, dobby::vector<uintptr_t> *out);
struct Relocation { uint64_t offset, info; int64_t addend; };
int decode_aps2(const uint8_t *data, size_t size, dobby::vector<Relocation> *out);

struct Slot {
  uintptr_t address = 0, original = 0;
  bool owned = false;
};
struct Page {
  uintptr_t address = 0;
  int original = 0;
  bool raised = false;
};
struct Entry {
  Image image;
  dobby::vector<Slot> slots;
  dobby::vector<Page> pages;
  uintptr_t replacement = 0;
  bool active = false;
  bool pending() const;
};
struct MemoryOps {
  void *context;
  int (*permission)(void *, uintptr_t, size_t, int);
  int (*load)(void *, uintptr_t, uintptr_t *);
  // 0 swapped, kConflict observed a different value, kWrite access fault
  int (*cas)(void *, uintptr_t, uintptr_t *, uintptr_t);
  int (*maps)(void *, dobby::vector<Range> *);
  size_t page_size;
};
MemoryOps system_ops();
int prepare_entry(Entry *entry, const MemoryOps &ops, const dobby::vector<uintptr_t> &slots);
int install_entry(Entry *entry, const MemoryOps &ops, dobby_func_ptr_t *origin, bool *published);
int restore_entry(Entry *entry, const MemoryOps &ops);
// An origin output must not overlap slots or metadata used by this image.
bool valid_output(dobby_func_ptr_t *output, const dobby::vector<uintptr_t> &slots);
}
