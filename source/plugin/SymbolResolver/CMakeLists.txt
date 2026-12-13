add_library(dobby_symbol_resolver_objects OBJECT
  xdl/xdl.c
  xdl/xdl_iterate.c
  xdl/xdl_linker.c
  xdl/xdl_lzma.c
  xdl/xdl_util.c

  elf/dobby_symbol_resolver.cc

  dobby_xdl.cc
  )
set_target_properties(dobby_symbol_resolver_objects PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_library(dobby_symbol_resolver $<TARGET_OBJECTS:dobby_symbol_resolver_objects>)
target_link_libraries(dobby_symbol_resolver PRIVATE dl)
