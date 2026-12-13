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

if ((NOT DEFINED CMAKE_BUILD_TYPE) OR (CMAKE_BUILD_TYPE STREQUAL "Debug"))
  set(DOBBY_DEBUG ON)
endif ()


include(cmake/compiler_and_linker.cmake)

message(STATUS "[Dobby] CMAKE_BUILD_TYPE: ${CMAKE_BUILD_TYPE}")
message(STATUS "[Dobby] DOBBY_DEBUG: ${DOBBY_DEBUG}")
message(STATUS "[Dobby] NearBranch: ${NearBranch}")
message(STATUS "[Dobby] FullFloatingPointRegisterPack: ${FullFloatingPointRegisterPack}")
message(STATUS "[Dobby] Plugin.SymbolResolver: ${Plugin.SymbolResolver}")
message(STATUS "[Dobby] Plugin.GotHook: ${Plugin.GotHook}")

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
  # Core users also require this allocator when the optional plugin is off.
  source/MemoryAllocator/NearMemoryAllocator.cc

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

set(near_branch_exports "")
if (NearBranch)
  set_property(SOURCE source/dobby.cpp APPEND PROPERTY COMPILE_DEFINITIONS DOBBY_NEAR_BRANCH)
  list(APPEND dobby.SOURCE_FILE_LIST
    source/InterceptRouting/RoutingPlugin/NearBranchTrampoline/near_trampoline_arm64.cc
    source/InterceptRouting/RoutingPlugin/NearBranchTrampoline/NearBranchTrampoline.cc)
  set(near_branch_exports "dobby_enable_near_branch_trampoline;
    dobby_disable_near_branch_trampoline;")
endif ()
configure_file(cmake/dobby.map.txt dobby.map.txt @ONLY)

# Reuse PIC objects across both library formats and the standalone plugins.
add_library(dobby_objects OBJECT ${dobby.SOURCE_FILE_LIST})
set_target_properties(dobby_objects PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_definitions(dobby_objects PRIVATE
  $<$<BOOL:${FullFloatingPointRegisterPack}>:FULL_FLOATING_POINT_REGISTER_PACK>
  $<IF:$<BOOL:${DOBBY_DEBUG}>,DOBBY_DEBUG,PLOG_DISABLE_LOGGING>
)

set(dobby_object_files $<TARGET_OBJECTS:dobby_objects>)
if (Plugin.SymbolResolver)
  set_property(SOURCE source/OperationRecord/OperationRecord.cc APPEND PROPERTY
    COMPILE_DEFINITIONS DOBBY_HAS_SYMBOL_RESOLVER)
  add_subdirectory(source/plugin/SymbolResolver)
  list(APPEND dobby_object_files $<TARGET_OBJECTS:dobby_symbol_resolver_objects>)
endif ()
if (Plugin.GotHook)
  add_subdirectory(source/plugin/GotHook)
  list(APPEND dobby_object_files $<TARGET_OBJECTS:dobby_got_hook_objects>)
endif ()

# add build version
string(TIMESTAMP TODAY "%Y%m%d")
set(VERSION_REVISION "-${TODAY}")
if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
  execute_process(
    COMMAND git rev-parse --short --verify HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE VERSION_COMMIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
  )
  if (VERSION_COMMIT_HASH)
    set(VERSION_REVISION "${VERSION_REVISION}-${VERSION_COMMIT_HASH}")
  endif ()
endif ()
set(DOBBY_BUILD_VERSION "Dobby${VERSION_REVISION}")
set_property(SOURCE source/dobby.cpp APPEND PROPERTY COMPILE_DEFINITIONS
  "DOBBY_BUILD_VERSION=\"${DOBBY_BUILD_VERSION}\"")
message(STATUS "[Dobby] ${DOBBY_BUILD_VERSION}")

# ---

add_library(dobby SHARED include/dobby.h ${dobby_object_files})
add_library(dobby_static STATIC include/dobby.h ${dobby_object_files})
set_target_properties(dobby_static PROPERTIES OUTPUT_NAME dobby)

foreach (target IN ITEMS dobby dobby_static)
  target_include_directories(${target} PUBLIC include)
  target_compile_features(${target} INTERFACE cxx_std_17)
  target_link_libraries(${target} PRIVATE log dl)
endforeach ()

# Shared library gets the version script (only the public API stays exported)
# plus -Wl,-s in non-Debug builds so the shipped .so carries no .symtab
# internals (xDL, Dobby-internal symbols) for tools like r2/nm. The static
# lib keeps its full symbol table (archives need it for relocation).
set(_dobby_link_flags "${linker_flags} -Wl,--version-script=${CMAKE_CURRENT_BINARY_DIR}/dobby.map.txt")
if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
  string(APPEND _dobby_link_flags " -Wl,-s")
endif()
set_target_properties(dobby
  PROPERTIES
  LINK_FLAGS "${_dobby_link_flags}"
  LINK_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/dobby.map.txt"
  )
