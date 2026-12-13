add_library(dobby_got_hook_objects OBJECT
  GotHook.cc
  GotElf.cc
  GotMemory.cc
  )
set_target_properties(dobby_got_hook_objects PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_library(dobby_got_hook $<TARGET_OBJECTS:dobby_got_hook_objects>)
