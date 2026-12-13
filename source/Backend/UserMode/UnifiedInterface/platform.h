#pragma once

#include <stdarg.h>
#include <stdint.h>

namespace base {

class ThreadLocalStorageInterface {
  using LocalStorageKey = int32_t;

  static LocalStorageKey CreateThreadLocalKey();

  static void DeleteThreadLocalKey(LocalStorageKey key);

  static void *GetThreadLocal(LocalStorageKey key);

  static int GetThreadLocalInt(LocalStorageKey key) {
    return static_cast<int>(reinterpret_cast<intptr_t>(GetThreadLocal(key)));
  }

  static void SetThreadLocal(LocalStorageKey key, void *value);

  static void SetThreadLocalInt(LocalStorageKey key, int value) {
    SetThreadLocal(key, reinterpret_cast<void *>(static_cast<intptr_t>(value)));
  }

  static bool HasThreadLocal(LocalStorageKey key) {
    return GetThreadLocal(key) != nullptr;
  }
};

typedef void *ThreadHandle;

class ThreadInterface {
public:
  class Delegate {
  public:
    virtual void ThreadMain() = 0;
  };

public:
  static bool Create(Delegate *delegate, ThreadHandle *handle);

  static int CurrentId();

  static void SetName(const char *);
};
} // namespace base

class OSThread : public base::ThreadInterface, public base::ThreadInterface::Delegate {
  base::ThreadHandle handle_;

  char name_[256];

public:
  OSThread(const char *name);

  bool Start();
};

enum MemoryPermission { kNoAccess, kRead, kReadWrite, kReadWriteExecute, kReadExecute };

class OSMemory {
public:
  static int PageSize();

  static void *Allocate(size_t size, MemoryPermission access);

  static void *Allocate(size_t size, MemoryPermission access, void *fixed_address);

  static bool Free(void *address, size_t size);

  static bool Release(void *address, size_t size);

  static bool SetPermission(void *address, size_t size, MemoryPermission access);

  // exact PROT_* bits of the mapping containing `address`, read from
  // /proc/self/maps. Returns false when the mapping cannot be found or parsed.
  // Used to put a page back the way it was after a patch instead of assuming
  // r-x: a caller patching a writable page through the public DobbyCodePatch
  // API must not have its write permission dropped.
  static bool QueryProt(void *address, int *prot);
};

class OSPrint {
public:
  static void Print(const char *format, ...);

  static void VPrint(const char *format, va_list args);
};