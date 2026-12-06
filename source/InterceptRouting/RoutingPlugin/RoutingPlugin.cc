#include "InterceptRouting/RoutingPlugin/RoutingPlugin.h"

dobby::vector<RoutingPluginInterface *> RoutingPluginManager::plugins;

RoutingPluginInterface *RoutingPluginManager::near_branch_trampoline = NULL;

void RoutingPluginManager::registerPlugin(const char *name, RoutingPluginInterface *plugin) {
  PLOGD.printf("register %s plugin", name);

  RoutingPluginManager::plugins.push_back(plugin);
}
