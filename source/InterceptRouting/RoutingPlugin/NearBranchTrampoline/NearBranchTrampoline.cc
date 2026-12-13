#include "InterceptRouting/RoutingPlugin/NearBranchTrampoline/NearBranchTrampoline.h"

#include "dobby/dobby_internal.h"
#include "Interceptor.h"

#include "MemoryAllocator/NearMemoryAllocator.h"

#include "InterceptRouting/RoutingPlugin/RoutingPlugin.h"

using namespace dobby;

PUBLIC void dobby_enable_near_branch_trampoline() {
  // serialize against hook operations, which read the plugin pointer while
  // generating a trampoline
  Interceptor::ScopedLock lock;
  if (RoutingPluginManager::near_branch_trampoline != nullptr)
    return; // already enabled: a second plugin would leak and double-register
  RoutingPluginInterface *plugin = new NearBranchTrampolinePlugin;
  RoutingPluginManager::registerPlugin("near_branch_trampoline", plugin);
  RoutingPluginManager::near_branch_trampoline = plugin;
}

PUBLIC void dobby_disable_near_branch_trampoline() {
  Interceptor::ScopedLock lock;
  auto *plugin = RoutingPluginManager::near_branch_trampoline;
  if (plugin == nullptr)
    return;
  RoutingPluginManager::near_branch_trampoline = nullptr;
  // drop the registry entry too, otherwise `plugins` keeps a dangling pointer
  RoutingPluginManager::unregisterPlugin(plugin);
  delete plugin;
}

extern CodeBufferBase *GenerateNearTrampolineBuffer(InterceptRouting *routing, addr_t from, addr_t to);
bool NearBranchTrampolinePlugin::GenerateTrampolineBuffer(InterceptRouting *routing, addr_t src, addr_t dst) {
  CodeBufferBase *trampoline_buffer;
  trampoline_buffer = GenerateNearTrampolineBuffer(routing, src, dst);
  if (trampoline_buffer == NULL)
    return false;
  routing->SetTrampolineBuffer(trampoline_buffer);
  return true;
}

// generate trampoline, patch the original entry
bool NearBranchTrampolinePlugin::Active(InterceptRouting *routing) {
  addr_t src, dst;
  InterceptEntry *entry = routing->GetInterceptEntry();
  src = (addr_t)entry->patched_addr;
  dst = (addr_t)routing->GetTrampolineTarget();
  return true;
}
