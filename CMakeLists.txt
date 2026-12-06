cmake_minimum_required(VERSION 3.16)
project(Dobby)
enable_language(ASM)

include(cmake/build_environment_check.cmake)
include(cmake/auto_source_group.cmake)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

auto_source_group("." "auto-source-group" "\\.(cc|cpp|c|h)$")

# --- options

option(DOBBY_DEBUG "Enable debug logging" OFF)

option(NearBranch "Enable near branch trampoline" ON)

option(FullFloatingPointRegisterPack "Save and pack all floating-point registers" ON)

option(Plugin.SymbolResolver "Enable symbol resolver" ON)
option(Plugin.GotHook "Enable GOT/PLT hook" ON)

option(DOBBY_BUILD_EXAMPLE "Build example" OFF)

option(DOBBY_BUILD_TEST "Build test" OFF)

if ((NOT DEFINED CMAKE_BUILD_TYPE) OR (CMAKE_BUILD_TYPE STREQUAL "Debug"))
  set(DOBBY_DEBUG ON)
endif ()


set(compile_definitions "")

# for arm64, allow access q8 - q31
if (FullFloatingPointRegisterPack)
  set(compile_definitions "${compile_definitions} -DFULL_FLOATING_POINT_REGISTER_PACK")
endif ()

if (DOBBY_DEBUG)
  set(compile_definitions "${compile_definitions} -DDOBBY_DEBUG")
else ()
  set(compile_definitions "${compile_definitions} -DPLOG_DISABLE_LOGGING")
endif ()

if (NearBranch)
  set(compile_definitions "${compile_definitions} -DDOBBY_NEAR_BRANCH")
endif ()

if (CMAKE_GENERATOR STREQUAL Xcode)
endif ()

include(cmake/compiler_and_linker.cmake)

message(STATUS "[Dobby] CMAKE_BUILD_TYPE: ${CMAKE_BUILD_TYPE}")
message(STATUS "[Dobby] DOBBY_DEBUG: ${DOBBY_DEBUG}")
message(STATUS "[Dobby] NearBranch: ${NearBranch}")
message(STATUS "[Dobby] FullFloatingPointRegisterPack: ${FullFloatingPointRegisterPack}")
message(STATUS "[Dobby] Plugin.SymbolResolver: ${Plugin.SymbolResolver}")
message(STATUS "[Dobby] Plugin.GotHook: ${Plugin.GotHook}")
message(STATUS "[Dobby] DOBBY_BUILD_EXAMPLE: ${DOBBY_BUILD_EXAMPLE}")
message(STATUS "[Dobby] DOBBY_BUILD_TEST: ${DOBBY_BUILD_TEST}")

# ---

include_directories(
  .
  ./include
  ./source
  source/dobby

  ./external

  ./source/plugin
)

include_directories(
  source/Backend/UserMode
  )

# ---

set(DOBBY_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(dobby.SOURCE_FILE_LIST ${dobby.SOURCE_FILE_LIST}
  # assembler
  source/core/assembler/assembler.cc
  source/core/assembler/assembler-arm64.cc

  # codegen
  source/core/codegen/codegen-arm64.cc

  # memory kit
  source/MemoryAllocator/CodeBuffer/CodeBufferBase.cc
  source/MemoryAllocator/AssemblyCodeBuilder.cc
  source/MemoryAllocator/MemoryAllocator.cc

  # instruction relocation
  source/InstructionRelocation/arm64/InstructionRelocationARM64.cc

  # intercept routing
  source/InterceptRouting/InterceptRouting.cpp

  # intercept routing trampoline
  source/TrampolineBridge/Trampoline/arm64/trampoline_arm64.cc
  source/TrampolineBridge/Trampoline/trampoline_chain.cc

  # closure trampoline bridge - arm64
  source/TrampolineBridge/ClosureTrampolineBridge/common_bridge_handler.cc
  source/TrampolineBridge/ClosureTrampolineBridge/arm64/helper_arm64.cc
  source/TrampolineBridge/ClosureTrampolineBridge/arm64/closure_bridge_arm64.cc
  source/TrampolineBridge/ClosureTrampolineBridge/arm64/ClosureTrampolineARM64.cc

  source/InterceptRouting/Routing/InstructionInstrument/InstructionInstrument.cc
  source/InterceptRouting/Routing/InstructionInstrument/RoutingImpl.cc
  source/InterceptRouting/Routing/InstructionInstrument/instrument_routing_handler.cc

  source/InterceptRouting/Routing/FunctionInlineHook/FunctionInlineHook.cc
  source/InterceptRouting/Routing/FunctionInlineHook/RoutingImpl.cc

  # plugin register
  source/InterceptRouting/RoutingPlugin/RoutingPlugin.cc

  # main
  source/dobby.cpp
  source/Interceptor.cpp
  source/InterceptEntry.cpp

  # recursion guard (per-thread TLS frame stack + enter/pop stubs)
  source/RecursionGuard/RecursionGuard.cc

  # hook operation audit log + queries
  source/OperationRecord/OperationRecord.cc
  )

# Android user mode - platform interface and executable memory
set(dobby.SOURCE_FILE_LIST ${dobby.SOURCE_FILE_LIST}
  # platform util
  source/Backend/UserMode/PlatformUtil/Linux/ProcessRuntimeUtility.cc

  # user mode - platform interface
  source/Backend/UserMode/UnifiedInterface/platform-posix.cc

  # user mode - executable memory
  source/Backend/UserMode/ExecMemory/code-patch-tool-posix.cc
  source/Backend/UserMode/ExecMemory/clear-cache-tool-all.c
  )

# ----- instrument -----

# ---

if (NearBranch)
  set(dobby.SOURCE_FILE_LIST ${dobby.SOURCE_FILE_LIST}
    source/InterceptRouting/RoutingPlugin/NearBranchTrampoline/near_trampoline_arm64.cc
    source/InterceptRouting/RoutingPlugin/NearBranchTrampoline/NearBranchTrampoline.cc
    source/MemoryAllocator/NearMemoryAllocator.cc)
endif ()

# ---

# ---

if (Plugin.SymbolResolver)
  include_directories(source/plugin/SymbolResolver)
  add_subdirectory(source/plugin/SymbolResolver)
  get_target_property(symbol_resolver.SOURCE_FILE_LIST dobby_symbol_resolver SOURCES)
  set(dobby.plugin.SOURCE_FILE_LIST ${dobby.plugin.SOURCE_FILE_LIST}
    ${symbol_resolver.SOURCE_FILE_LIST}
    )
endif ()

if (Plugin.GotHook)
  include_directories(source/plugin/GotHook)
  add_subdirectory(source/plugin/GotHook)
  get_target_property(got_hook.SOURCE_FILE_LIST dobby_got_hook SOURCES)
  set(dobby.plugin.SOURCE_FILE_LIST ${dobby.plugin.SOURCE_FILE_LIST}
    ${got_hook.SOURCE_FILE_LIST}
    )
endif ()

# ---

set(dobby.HEADER_FILE_LIST
  include/dobby.h
  )

# ---

# add build version
string(TIMESTAMP TODAY "%Y%m%d")
set(VERSION_REVISION "-${TODAY}")
if (EXISTS "${CMAKE_SOURCE_DIR}/.git")
  execute_process(
    COMMAND git rev-parse --short --verify HEAD
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE VERSION_COMMIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
  )
  if (VERSION_COMMIT_HASH)
    set(VERSION_REVISION "${VERSION_REVISION}-${VERSION_COMMIT_HASH}")
  endif ()
endif ()
set(DOBBY_BUILD_VERSION "Dobby${VERSION_REVISION}")
message(STATUS "[Dobby] ${DOBBY_BUILD_VERSION}")

# ---

add_library(dobby SHARED
  ${dobby.HEADER_FILE_LIST}
  ${dobby.SOURCE_FILE_LIST}
  ${dobby.plugin.SOURCE_FILE_LIST}
  )

target_include_directories(dobby PUBLIC
  include
  )

# ---

add_library(dobby_static STATIC
  ${dobby.HEADER_FILE_LIST}
  ${dobby.SOURCE_FILE_LIST}
  ${dobby.plugin.SOURCE_FILE_LIST}
  )

target_include_directories(dobby_static PUBLIC
  include
  )

set_target_properties(dobby_static
  PROPERTIES OUTPUT_NAME "dobby"
  )

# ---

# Shared library gets the version script (only the public API stays exported)
# plus -Wl,-s in non-Debug builds so the shipped .so carries no .symtab
# internals (xDL, Dobby-internal symbols) for tools like r2/nm. The static
# lib keeps its full symbol table (archives need it for relocation).
set(_dobby_link_flags "${linker_flags} -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/dobby.map.txt")
if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
  string(APPEND _dobby_link_flags " -Wl,-s")
endif()
set_target_properties(dobby
  PROPERTIES
  LINK_FLAGS "${_dobby_link_flags}"
  COMPILE_FLAGS "${compiler_flags}"
  )

set_target_properties(dobby_static
  PROPERTIES
  COMPILE_FLAGS "${compiler_flags}"
  )

target_compile_definitions(dobby PRIVATE
  "COMPILE_DEFINITIONS ${compile_definitions}"
  )
target_compile_definitions(dobby_static PRIVATE
  "COMPILE_DEFINITIONS ${compile_definitions}"
  )

# ---

if (SYSTEM.Android)
  target_link_libraries(dobby log)
endif ()

# ---

if (DOBBY_BUILD_EXAMPLE)
  add_subdirectory(examples)
endif ()

if (DOBBY_BUILD_TEST)
  add_subdirectory(tests)
endif ()