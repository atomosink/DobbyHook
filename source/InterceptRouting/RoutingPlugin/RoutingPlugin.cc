#include "InterceptRouting/RoutingPlugin/RoutingPlugin.h"

dobby::vector<RoutingPluginInterface *> RoutingPluginManager::plugins;

RoutingPluginInterface *RoutingPluginManager::near_branch_trampoline = NULL;

void RoutingPluginManager::registerPlugin(const char *name, RoutingPluginInterface *plugin) {
  PLOGD.printf("register %s plugin", name);

  RoutingPluginManager::plugins.push_back(plugin);
}

void RoutingPluginManager::unregisterPlugin(RoutingPluginInterface *plugin) {
  for (auto iter = RoutingPluginManager::plugins.begin(); iter != RoutingPluginManager::plugins.end(); iter++) {
    if (*iter == plugin) {
      RoutingPluginManager::plugins.erase(iter);
      return;
    }
  }
}
