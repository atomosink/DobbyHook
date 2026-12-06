set(linker_flags "")
if (NOT DOBBY_DEBUG)
  set(linker_flags "${linker_flags} -Wl,-x -Wl,-S")
endif ()

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -fno-rtti -fno-exceptions -fPIC -fno-common -fno-zero-initialized-in-bss")

# Map the absolute source tree path to a relative one so __FILE__ strings
# embedded in the binary (log location, asserts) carry no absolute path
# info and builds are reproducible.
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -ffile-prefix-map=${CMAKE_SOURCE_DIR}=.")

if (SYSTEM.Android)
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -fomit-frame-pointer")
  if (NOT DOBBY_DEBUG)
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -ffunction-sections -fdata-sections")
    set(linker_flags "${linker_flags} -Wl,--gc-sections -Wl,--exclude-libs,ALL")
  endif ()
endif ()

if (NOT DOBBY_DEBUG)
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -O3")
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -fno-rtti -fvisibility=hidden -fvisibility-inlines-hidden")
  # Release: no DWARF in the static lib's objects, so embedded include paths
  # (NDK sysroot, clang headers) don't leak into the shipped .a
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -g0")
endif ()

if (PROCESSOR.AARCH64)
  set(CMAKE_ASM_FLAGS "${CMAKE_ASM_FLAGS} -arch arm64 -x assembler-with-cpp")
endif ()

# sync cxx with c flags
set(CMAKE_CXX_FLAGS "${CMAKE_C_FLAGS} ${CMAKE_CXX_FLAGS}")

# Release: kill the NDK default -g (it lands at the END of CMAKE_CXX_FLAGS via
# the toolchain, so appending -g0 inside the C block above gets overridden).
# Must be the last -g* flag on the command line; otherwise the static lib's
# objects carry DWARF with absolute include paths (NDK sysroot, clang headers).
if (NOT DOBBY_DEBUG)
  string(APPEND CMAKE_C_FLAGS " -g0")
  string(APPEND CMAKE_CXX_FLAGS " -g0")
endif ()

message(STATUS "CMAKE_C_COMPILER: ${CMAKE_C_COMPILER}")
message(STATUS "CMAKE_CXX_COMPILER: ${CMAKE_CXX_COMPILER}")
message(STATUS "CMAKE_C_FLAGS: ${CMAKE_C_FLAGS}")
message(STATUS "CMAKE_CXX_FLAGS: ${CMAKE_CXX_FLAGS}")
message(STATUS "CMAKE_SHARED_LINKER_FLAGS: ${CMAKE_SHARED_LINKER_FLAGS}")
