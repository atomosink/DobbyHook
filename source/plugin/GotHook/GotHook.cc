// GOT/PLT plugin. ELF parsing retains the LSPlt/xHook-derived implementation.
// Lifecycle and transaction design informed by YukiPLT; no YukiPLT dependency.
#include "GotHookInternal.h"
#include "dobby/common.h"
#include <pthread.h>
#include <dlfcn.h>
#include <string.h>
#include <limits.h>

using namespace dobby_got;
namespace {
struct Task {
  uintptr_t token = 0, replacement = 0;
  bool tracked = false, restoring = false, published = false, output_initialized = false;
  dobby_func_ptr_t *origin = nullptr;
  char module[256] = {}, symbol[256] = {};
  dobby::vector<Entry *> entries;
  ~Task() { for (auto entry : entries) delete entry; }
};
pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
// Serialize complete enumeration/pruning cycles, never acquired under `lock`.
pthread_mutex_t scan_lock = PTHREAD_MUTEX_INITIALIZER;
struct ScanLock {
  ScanLock() { pthread_mutex_lock(&scan_lock); }
  ~ScanLock() { pthread_mutex_unlock(&scan_lock); }
};
dobby::vector<Task *> tasks;
uintptr_t next_token = 1;

Task *lookup(uintptr_t token) { for (auto task : tasks) if (task->token == token) return task; return nullptr; }
Task *create(const char *module, const char *symbol, dobby_func_ptr_t replacement, dobby_func_ptr_t *origin) {
  if (!module || !*module || !symbol || !*symbol || !replacement || strlen(module) >= 256 || strlen(symbol) >= 256 ||
      (origin && (uintptr_t)origin % alignof(void *))) return nullptr;
  auto task = new Task;
  task->replacement = (uintptr_t)replacement; task->origin = origin;
  strcpy(task->module, module); strcpy(task->symbol, symbol); return task;
}
bool register_task(Task *task) {
  if (!next_token || next_token > UINTPTR_MAX / 2) return false;
  task->token = next_token++; tasks.push_back(task); return true;
}
void erase(Task *task) {
  for (size_t i = 0; i < tasks.size(); ++i) if (tasks[i] == task) { tasks.erase(tasks.begin() + i); break; }
  delete task;
}
bool pending(Task *task) { for (auto entry : task->entries) if (entry->pending()) return true; return false; }
void invalidate(Task *task, const Image &image) {
  for (size_t i = 0; i < task->entries.size();) {
    auto entry = task->entries[i];
    if (entry->image.bias == image.bias && !entry->image.same(image)) {
      delete entry; task->entries.erase(task->entries.begin() + i);
    } else ++i;
  }
}
// Caller holds the loader enumeration lock, then takes the operation lock.
int apply(Task *task, const Image &image) {
  invalidate(task, image);
  for (auto entry : task->entries) if (entry->image.same(image)) return entry->active ? 0 : kRecovery;
  dobby::vector<uintptr_t> slots;
  int rc = find_slots(image, task->symbol, &slots);
  if (rc) return rc;
  if (!valid_output(task->origin, slots)) return kBadArg;
  if (task->origin && image.contains((uintptr_t)task->origin, sizeof(void *), 0)) return kBadArg;
  for (auto other : tasks) {
    if (other == task) continue;
    if (task->origin && other->origin == task->origin) return kConflict;
    for (auto e : other->entries) for (auto slot : e->slots) {
      if ((uintptr_t)task->origin == slot.address) return kBadArg;
      for (auto address : slots) if ((uintptr_t)other->origin == address) return kBadArg;
    }
  }
  auto entry = new Entry; entry->image = image; entry->replacement = task->replacement;
  MemoryOps ops = system_ops();
  rc = prepare_entry(entry, ops, slots);
  if (!rc && task->origin && task->tracked && !task->output_initialized) {
    __atomic_store_n(task->origin, (void *)nullptr, __ATOMIC_RELEASE);
    task->output_initialized = true;
  }
  if (!rc) rc = install_entry(entry, ops, task->origin, &task->published);
  if (!rc || entry->pending()) task->entries.push_back(entry);
  else delete entry;
  return rc;
}
struct OutputContext { uintptr_t address; const char *module; bool valid = true; };
int output_callback(dl_phdr_info *info, size_t, void *data) {
  auto ctx = (OutputContext *)data;
  if (!info->dlpi_name || !strstr(info->dlpi_name, ctx->module)) return 0;
  for (size_t i = 0; i < info->dlpi_phnum; ++i) {
    const auto &h = info->dlpi_phdr[i];
    uintptr_t begin, end;
    if (h.p_type == PT_LOAD && add(info->dlpi_addr, h.p_vaddr, &begin) && add(begin, h.p_memsz, &end) &&
        ctx->address >= begin && ctx->address < end) { ctx->valid = false; return 1; }
  }
  return 0;
}
struct ApplyContext { uintptr_t token; bool all; int result = 0; bool found = false, complete = true; dobby::vector<Image> seen; };
int apply_callback(dl_phdr_info *info, size_t, void *data) {
  auto ctx = (ApplyContext *)data;
  if (!info->dlpi_name || !*info->dlpi_name) return 0;
  Image image;
  int parsed = init_image(*info, &image);
  pthread_mutex_lock(&lock);
  if (ctx->all) {
    if (!parsed) ctx->seen.push_back(image);
    else ctx->complete = false;
    for (auto task : tasks) {
      if (!task->tracked || task->restoring || !strstr(info->dlpi_name, task->module)) continue;
      int rc = parsed ? parsed : apply(task, image);
      if (rc && !ctx->result) ctx->result = rc;
    }
  } else {
    auto task = lookup(ctx->token);
    if (task && !task->restoring && strstr(info->dlpi_name, task->module)) {
      ctx->found = true; ctx->result = parsed ? parsed : apply(task, image);
    }
  }
  pthread_mutex_unlock(&lock);
  return !ctx->all && ctx->found ? 1 : 0;
}
int refresh() {
  ScanLock scan;
  ApplyContext ctx{0, true};
  dl_iterate_phdr(apply_callback, &ctx);
  pthread_mutex_lock(&lock);
  for (auto task : tasks) {
    if (!task->tracked || task->restoring || !ctx.complete) continue;
    for (size_t i = 0; i < task->entries.size();) {
      bool live = false;
      for (const auto &image : ctx.seen) if (task->entries[i]->image.same(image)) live = true;
      if (live) ++i;
      else { delete task->entries[i]; task->entries.erase(task->entries.begin() + i); }
    }
  }
  pthread_mutex_unlock(&lock);
  return ctx.result;
}
struct RestoreContext { uintptr_t token; int result = 0; bool complete = true; dobby::vector<Image> seen; };
int restore_callback(dl_phdr_info *info, size_t, void *data) {
  auto ctx = (RestoreContext *)data;
  Image image;
  if (init_image(*info, &image)) { ctx->complete = false; if (!ctx->result) ctx->result = kElf; return 0; }
  ctx->seen.push_back(image);
  pthread_mutex_lock(&lock);
  auto task = lookup(ctx->token);
  if (task) for (size_t i = task->entries.size(); i-- > 0;) {
    auto entry = task->entries[i];
    if (!entry->image.same(image)) continue;
    int rc = restore_entry(entry, system_ops());
    if (rc && !ctx->result) ctx->result = rc;
  }
  pthread_mutex_unlock(&lock); return 0;
}

#if !defined(DOBBY_GOT_TEST)
using LoaderOpen = void *(*)(const char *, int, const void *);
using LoaderExt = void *(*)(const char *, int, const void *, const void *);
using Open = void *(*)(const char *, int);
using Ext = void *(*)(const char *, int, const void *);
LoaderOpen orig_loader = nullptr; LoaderExt orig_loader_ext = nullptr;
Open orig_open = nullptr; Ext orig_ext = nullptr;
pthread_mutex_t monitor_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t worker_lock = PTHREAD_MUTEX_INITIALIZER;
bool running = false, requested = false, monitor_open = false, monitor_ext = false;
void async_refresh();
void *proxy_loader(const char *name, int flags, const void *caller) {
  void *h = orig_loader(name, flags, caller); if (h) async_refresh(); return h;
}
void *proxy_loader_ext(const char *name, int flags, const void *ext, const void *caller) {
  void *h = orig_loader_ext(name, flags, ext, caller); if (h) async_refresh(); return h;
}
void *proxy_open(const char *name, int flags) { void *h = orig_open(name, flags); if (h) async_refresh(); return h; }
void *proxy_ext(const char *name, int flags, const void *ext) { void *h = orig_ext(name, flags, ext); if (h) async_refresh(); return h; }
// Resolve only the intended libdl exports; do not force-load or scan unrelated modules.
int init_monitor() {
  pthread_mutex_lock(&monitor_lock);
  void *lib = dlopen("libdl.so", RTLD_NOW | RTLD_NOLOAD);
  if (!lib) { pthread_mutex_unlock(&monitor_lock); return kModule; }
  if (!monitor_open) {
    void *address = dlsym(lib, "__loader_dlopen");
    if (address) monitor_open = DobbyHook(address, (void *)proxy_loader, (void **)&orig_loader) == 0;
    else {
      address = dlsym(lib, "dlopen");
      if (address) monitor_open = DobbyHook(address, (void *)proxy_open, (void **)&orig_open) == 0;
    }
  }
  if (!monitor_ext) {
    void *address = dlsym(lib, "__loader_android_dlopen_ext");
    if (address) monitor_ext = DobbyHook(address, (void *)proxy_loader_ext, (void **)&orig_loader_ext) == 0;
    else {
      address = dlsym(lib, "android_dlopen_ext");
      if (address) monitor_ext = DobbyHook(address, (void *)proxy_ext, (void **)&orig_ext) == 0;
    }
  }
  dlclose(lib);
  int result = monitor_open && monitor_ext ? 0 : kWrite;
  pthread_mutex_unlock(&monitor_lock); return result;
}
void *worker(void *) {
  for (;;) {
    pthread_mutex_lock(&worker_lock); requested = false; pthread_mutex_unlock(&worker_lock);
    refresh();
    pthread_mutex_lock(&worker_lock);
    if (!requested) { running = false; pthread_mutex_unlock(&worker_lock); return nullptr; }
    pthread_mutex_unlock(&worker_lock);
  }
}
void async_refresh() {
  pthread_mutex_lock(&worker_lock); requested = true;
  if (!running) {
    running = true; pthread_t thread;
    if (pthread_create(&thread, nullptr, worker, nullptr)) running = false;
    else pthread_detach(thread);
  }
  pthread_mutex_unlock(&worker_lock);
}
#else
int init_monitor() { return 0; }
#endif
}
PUBLIC int DobbyGotHook(const char *module, const char *symbol, dobby_func_ptr_t replacement,
                        dobby_func_ptr_t *origin, void **handle) {
  if (handle) *handle = nullptr;
  Task *task = create(module, symbol, replacement, origin);
  if (!task) return kBadArg;
  pthread_mutex_lock(&lock);
  bool added = register_task(task); uintptr_t token = task->token;
  pthread_mutex_unlock(&lock);
  if (!added) { delete task; return kWrite; }
  ScanLock scan;
  ApplyContext ctx{token, false}; dl_iterate_phdr(apply_callback, &ctx);
  int result = ctx.found ? ctx.result : kModule;
  pthread_mutex_lock(&lock);
  task = lookup(token);
  if (task) {
    if (result && !pending(task)) erase(task);
    else if (handle) *handle = (void *)token;
  }
  pthread_mutex_unlock(&lock); return result;
}
PUBLIC int DobbyGotUnhook(void *handle) {
  ScanLock scan;
  uintptr_t token = (uintptr_t)handle;
  pthread_mutex_lock(&lock);
  auto task = lookup(token);
  if (!task) { pthread_mutex_unlock(&lock); return kBadArg; }
  task->restoring = true;
  pthread_mutex_unlock(&lock);
  RestoreContext ctx{token}; dl_iterate_phdr(restore_callback, &ctx);
  pthread_mutex_lock(&lock); task = lookup(token);
  if (!task) { pthread_mutex_unlock(&lock); return kBadArg; }
  for (size_t i = 0; i < task->entries.size();) {
    auto entry = task->entries[i]; bool live = false;
    for (auto &image : ctx.seen) if (entry->image.same(image)) live = true;
    if ((!live && ctx.complete) || !entry->pending()) { delete entry; task->entries.erase(task->entries.begin() + i); }
    else ++i;
  }
  if (task->entries.empty()) { erase(task); ctx.result = 0; }
  else { task->restoring = false; if (!ctx.result) ctx.result = kRecovery; }
  pthread_mutex_unlock(&lock); return ctx.result;
}
PUBLIC int DobbyGotRegister(const char *module, const char *symbol, dobby_func_ptr_t replacement,
                            dobby_func_ptr_t *origin, void **handle) {
  if (handle) *handle = nullptr;
  Task *task = create(module, symbol, replacement, origin);
  if (!task) return kBadArg;
  if (origin) {
    ScanLock scan;
    OutputContext ctx{(uintptr_t)origin, module};
    dl_iterate_phdr(output_callback, &ctx);
    if (!ctx.valid) { delete task; return kBadArg; }
  }
  pthread_mutex_lock(&lock);
  if (origin) {
    for (auto other : tasks) {
      if (other->origin == origin) { pthread_mutex_unlock(&lock); delete task; return kConflict; }
      for (auto entry : other->entries) for (auto slot : entry->slots)
        if ((uintptr_t)origin == slot.address) { pthread_mutex_unlock(&lock); delete task; return kBadArg; }
    }
    __atomic_store_n(origin, (void *)nullptr, __ATOMIC_RELEASE);
    task->output_initialized = true;
  }
  task->tracked = true;
  bool added = register_task(task); uintptr_t token = task->token;
  pthread_mutex_unlock(&lock);
  if (!added) { delete task; return kWrite; }
  if (handle) *handle = (void *)token;
  DobbyGotRefresh();
  return 0; // registration succeeds even if a module or monitor cannot be applied
}
PUBLIC int DobbyGotRefresh() {
  int monitor = init_monitor();
  int result = refresh();
  return result ? result : monitor;
}
