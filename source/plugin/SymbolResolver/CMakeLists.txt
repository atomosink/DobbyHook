set(SOURCE_FILE_LIST)

if (NOT DEFINED DOBBY_DIR)
  message(FATAL_ERROR "DOBBY_DIR must be set!")
endif ()

# xDL: enhanced Android dynamic linker (MIT, vendored under xdl/).
# Resolves symbols from .dynsym, .symtab and the compressed .symtab inside
# .gnu_debugdata of stripped system libraries (e.g. libart.so), bypassing the
# Android 7.0+ linker namespace restrictions.
set(SOURCE_FILE_LIST ${SOURCE_FILE_LIST}
  ${CMAKE_CURRENT_SOURCE_DIR}/xdl/xdl.c
  ${CMAKE_CURRENT_SOURCE_DIR}/xdl/xdl_iterate.c
  ${CMAKE_CURRENT_SOURCE_DIR}/xdl/xdl_linker.c
  ${CMAKE_CURRENT_SOURCE_DIR}/xdl/xdl_lzma.c
  ${CMAKE_CURRENT_SOURCE_DIR}/xdl/xdl_util.c

  ${CMAKE_CURRENT_SOURCE_DIR}/elf/dobby_symbol_resolver.cc

  ${CMAKE_CURRENT_SOURCE_DIR}/dobby_xdl.cc
  )

add_library(dobby_symbol_resolver
  ${SOURCE_FILE_LIST}
  )

include_directories(
  .
)
