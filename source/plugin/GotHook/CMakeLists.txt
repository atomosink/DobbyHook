set(SOURCE_FILE_LIST)

if (NOT DEFINED DOBBY_DIR)
  message(FATAL_ERROR "DOBBY_DIR must be set!")
endif ()

set(SOURCE_FILE_LIST ${SOURCE_FILE_LIST}
  ${CMAKE_CURRENT_SOURCE_DIR}/GotHook.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/GotElf.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/GotMemory.cc
  )

add_library(dobby_got_hook
  ${SOURCE_FILE_LIST}
  )

include_directories(
  .
)
