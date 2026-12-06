#include "Interceptor.h"

Interceptor *Interceptor::instance = nullptr;
pthread_once_t Interceptor::once_control_ = PTHREAD_ONCE_INIT;

void Interceptor::initInstance() {
  Interceptor::instance = new Interceptor();
}

Interceptor *Interceptor::SharedInstance() {
  pthread_once(&once_control_, initInstance);
  return Interceptor::instance;
}

Interceptor::Interceptor() {
  pthread_mutexattr_t attr;
  pthread_mutexattr_init(&attr);
  pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
  pthread_mutex_init(&mutex_, &attr);
  pthread_mutexattr_destroy(&attr);
}

InterceptEntry *Interceptor::find(addr_t addr) {
  ScopedLock lock;
  auto it = entry_index.find(addr);
  return (it != entry_index.end()) ? it->second : nullptr;
}

InterceptEntry *Interceptor::findByChainLink(ChainLink *link) {
  ScopedLock lock;
  auto it = link_index.find(link);
  return (it != link_index.end()) ? it->second : nullptr;
}

// live handles are ChainLink pointers; keyed by pointer so membership tests
// are O(1) instead of a linear scan of every outstanding hook.
static dobby::unordered_map<void *, bool> live_handles;

void Interceptor::registerHandle(void *handle) {
  ScopedLock lock;
  live_handles[handle] = true;
}

bool Interceptor::isRegisteredHandle(void *handle) {
  ScopedLock lock;
  return live_handles.count(handle) != 0;
}

void Interceptor::unregisterHandle(void *handle) {
  ScopedLock lock;
  live_handles.erase(handle);
  // a live ChainLink always owns an entry index slot; drop it with the handle
  // so a stale handle can never resolve to an entry via findByChainLink
  Interceptor::SharedInstance()->link_index.erase((ChainLink *)handle);
}

void Interceptor::indexChainLink(ChainLink *link, InterceptEntry *entry) {
  ScopedLock lock;
  if (link != nullptr) Interceptor::SharedInstance()->link_index[link] = entry;
}

void Interceptor::add(InterceptEntry *entry) {
  ScopedLock lock;
  entries.push_back(entry);
  entry_index[entry->patched_addr] = entry;
  for (auto *l : entry->replace_chain) {
    if (l != nullptr) link_index[l] = entry;
  }
}

void Interceptor::remove(addr_t addr) {
  ScopedLock lock;
  entry_index.erase(addr);
  for (auto iter = entries.begin(); iter != entries.end(); iter++) {
    if ((*iter)->patched_addr == addr) {
      entries.erase(iter);
      break;
    }
  }
}

const InterceptEntry *Interceptor::getEntry(int i) {
  ScopedLock lock;
  return entries[i];
}

int Interceptor::count() {
  ScopedLock lock;
  return entries.size();
}
