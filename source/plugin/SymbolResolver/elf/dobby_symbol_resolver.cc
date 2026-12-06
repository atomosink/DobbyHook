#include "SymbolResolver/dobby_symbol_resolver.h"
#include "dobby/common.h"

#include <dlfcn.h>
#include <link.h>

#include "SymbolResolver/xdl/xdl.h"

// DobbySymbolResolver is backed by xDL (https://github.com/hexhacking/xDL, MIT,
// vendored under xdl/), an enhanced Android dynamic linker. Compared to a plain
// dlsym + ELF section scan this resolves:
//  - symbols from the compressed .symtab inside .gnu_debugdata of stripped
//    system libraries (e.g. libart.so on newer Android);
//  - symbols regardless of the Android 7.0+ linker namespace restrictions
//    (e.g. libart shipped in the com.android.art APEX).

static void *xdl_resolve_symbol(void *handle, const char *symbol_name) {
  // xdl_dsym: .symtab + .symtab in .gnu_debugdata (debug symbols, from disk)
  // xdl_sym:  .dynsym (dynamic link symbols, from memory)
  void *result = xdl_dsym(handle, symbol_name, NULL);
  if (result == NULL)
    result = xdl_sym(handle, symbol_name, NULL);
  return result;
}

typedef struct {
  const char *symbol_name;
  void *result;
} resolve_ctx_t;

PUBLIC void *DobbySymbolResolver(const char *image_name, const char *symbol_name) {
  void *result = NULL;

  // resolve in the specified image first
  if (image_name != NULL) {
    void *handle = xdl_open(image_name, XDL_TRY_FORCE_LOAD);
    if (handle != NULL) {
      result = xdl_resolve_symbol(handle, symbol_name);
      xdl_close(handle);
      if (result)
        return result;
    }
  }

  // fallback: dlsym, then scan every loaded module
  result = dlsym(RTLD_DEFAULT, symbol_name);
  if (result)
    return result;

  resolve_ctx_t ctx;
  ctx.symbol_name = symbol_name;
  ctx.result = NULL;
  xdl_iterate_phdr(
      [](dl_phdr_info *info, size_t size, void *data) -> int {
        (void)size;
        resolve_ctx_t *ctx = (resolve_ctx_t *)data;
        void *handle = xdl_open2(info);
        if (handle != NULL) {
          void *sym = xdl_resolve_symbol(handle, ctx->symbol_name);
          xdl_close(handle);
          if (sym != NULL) {
            ctx->result = sym;
            return 1;
          }
        }
        return 0;
      },
      &ctx, XDL_DEFAULT);

  return ctx.result;
}
