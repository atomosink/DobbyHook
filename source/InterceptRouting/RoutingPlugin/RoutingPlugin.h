#pragma once

#include "dobby/dobby_internal.h"

#include "InterceptRouting/InterceptRouting.h"

class RoutingPluginInterface {
public:
  // plugins are owned and deleted through this base pointer (see the registry)
  virtual ~RoutingPluginInterface() = default;

  // @Return: if false will continue to iter next plugin
  virtual bool Prepare(InterceptRouting *routing) = 0;

  // @Return: if false will continue to iter next plugin
  virtual bool Active(InterceptRouting *routing) = 0;

  // @Return: if false will continue to iter next plugin
  virtual bool GenerateTrampolineBuffer(InterceptRouting *routing, addr_t src, addr_t dst) = 0;

private:
  char name_[256];
};

class RoutingPluginManager {
public:
  static void registerPlugin(const char *name, RoutingPluginInterface *plugin);
  // drop a plugin from the registry (the caller owns and deletes it)
  static void unregisterPlugin(RoutingPluginInterface *plugin);

public:
  static dobby::vector<RoutingPluginInterface *> plugins;

  static RoutingPluginInterface *near_branch_trampoline;
};
