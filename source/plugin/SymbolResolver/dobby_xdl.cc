#include "dobby.h"

#include "dobby/common.h"

#include "SymbolResolver/xdl/xdl.h"

// The public DobbyXdlInfo must stay layout-identical to xDL's xdl_info_t;
// the addr/info wrappers cast between the two. Size and every field offset are
// pinned at compile time so a vendored-xDL bump that reorders fields fails the
// build instead of corrupting callers.
static_assert(sizeof(DobbyXdlInfo) == sizeof(xdl_info_t), "DobbyXdlInfo layout must match xdl_info_t");
static_assert(offsetof(DobbyXdlInfo, dli_fname) == offsetof(xdl_info_t, dli_fname), "dli_fname offset mismatch");
static_assert(offsetof(DobbyXdlInfo, dli_fbase) == offsetof(xdl_info_t, dli_fbase), "dli_fbase offset mismatch");
static_assert(offsetof(DobbyXdlInfo, dli_sname) == offsetof(xdl_info_t, dli_sname), "dli_sname offset mismatch");
static_assert(offsetof(DobbyXdlInfo, dli_saddr) == offsetof(xdl_info_t, dli_saddr), "dli_saddr offset mismatch");
static_assert(offsetof(DobbyXdlInfo, dli_ssize) == offsetof(xdl_info_t, dli_ssize), "dli_ssize offset mismatch");
static_assert(offsetof(DobbyXdlInfo, dlpi_phdr) == offsetof(xdl_info_t, dlpi_phdr), "dlpi_phdr offset mismatch");
static_assert(offsetof(DobbyXdlInfo, dlpi_phnum) == offsetof(xdl_info_t, dlpi_phnum), "dlpi_phnum offset mismatch");

PUBLIC void *DobbyXdlOpen(const char *filename, int flags) { return xdl_open(filename, flags); }

PUBLIC void *DobbyXdlOpen2(struct dl_phdr_info *info) { return xdl_open2(info); }

PUBLIC void *DobbyXdlClose(void *handle) { return xdl_close(handle); }

PUBLIC void *DobbyXdlSym(void *handle, const char *symbol, size_t *symbol_size) {
  return xdl_sym(handle, symbol, symbol_size);
}

PUBLIC void *DobbyXdlDsym(void *handle, const char *symbol, size_t *symbol_size) {
  return xdl_dsym(handle, symbol, symbol_size);
}

PUBLIC int DobbyXdlAddr(void *addr, DobbyXdlInfo *info, void **cache) {
  return xdl_addr(addr, (xdl_info_t *)info, cache);
}

PUBLIC int DobbyXdlAddr4(void *addr, DobbyXdlInfo *info, void **cache, int flags) {
  return xdl_addr4(addr, (xdl_info_t *)info, cache, flags);
}

PUBLIC void DobbyXdlAddrClean(void **cache) { xdl_addr_clean(cache); }

PUBLIC int DobbyXdlIteratePhdr(int (*callback)(struct dl_phdr_info *, size_t, void *), void *data, int flags) {
  return xdl_iterate_phdr(callback, data, flags);
}

PUBLIC int DobbyXdlDlinfo(void *handle, int request, void *info) { return xdl_info(handle, request, info); }
