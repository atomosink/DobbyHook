#pragma once

#include <pthread.h>

#include "dobby/dobby_internal.h"
#include "dobby/unordered_map.h"
#include "InterceptEntry.h"

class Interceptor {
public:
  // Serializes all hook/instrument/destroy mutations. Recursive because the
  // public entry points hold it across the whole operation while find/add/
  // remove also take it. This protects the entry table and the code-patching
  // sequence from concurrent API calls (Dobby issue #265 class of races); it
  // does not wait for threads already executing inside a trampoline.
  class ScopedLock {
  public:
    ScopedLock() {
      pthread_mutex_lock(&SharedInstance()->mutex_);
    }
    ~ScopedLock() {
      pthread_mutex_unlock(&SharedInstance()->mutex_);
    }
  };

  static Interceptor *SharedInstance();

public:
  // Chain-link handle registry: tracks every ChainLink handed out by
  // DobbyHookEx so DobbyUnhook can validate a stale (already unhooked /
  // fully restored) handle by membership only, without dereferencing freed
  // memory. Guarded by the same recursive mutex.
  static void registerHandle(void *handle);
  static bool isRegisteredHandle(void *handle);
  static void unregisterHandle(void *handle);
  // O(1) chain-link -> owning entry index; call when appending a link to an
  // already-registered entry's chain (ChainHook) so DobbyUnhook can resolve
  // the entry without scanning the whole table. First-hook links are indexed
  // by add().
  static void indexChainLink(ChainLink *link, InterceptEntry *entry);

public:
  InterceptEntry *find(addr_t addr);
  InterceptEntry *findByChainLink(ChainLink *link);

  void remove(addr_t addr);

  void add(InterceptEntry *entry);

  const InterceptEntry *getEntry(int i);

  int count();

private:
  Interceptor();

  static void initInstance();

  static Interceptor *instance;
  static pthread_once_t once_control_;

  pthread_mutex_t mutex_;
  // ordered container for count()/getEntry(i)
  dobby::vector<InterceptEntry *> entries;
  // O(1) lookups kept in sync with `entries` under the recursive mutex:
  //   patched_addr -> entry           (find)
  //   live chain link -> owning entry (findByChainLink)
  dobby::unordered_map<addr_t, InterceptEntry *> entry_index;
  dobby::unordered_map<ChainLink *, InterceptEntry *> link_index;
};