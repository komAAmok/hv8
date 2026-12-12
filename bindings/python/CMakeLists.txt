# Copyright 2026 The hv8 Authors
#
# Builds the nanobind extension against a prebuilt libhv8.
#
# WHAT THE EXTENSION LINKS, AND WHY NOTHING ELSE
# -----------------------------------------------
# Only libhv8. The extension forwards to the hv8_* C ABI and touches neither V8
# nor BoringSSL:
#
#   * libhv8.so exports exactly the hv8_* symbols; every V8 C++ symbol is hidden
#     by -fvisibility=hidden plus the version script. Calling V8 from here would
#     therefore fail at load time with "undefined symbol", not at build time.
#   * v8_monolith.a carries no v8::* symbols at all (symbol_level = 0 strips
#     them), so it cannot be linked as a fallback either.
#   * BoringSSL lives inside libhv8 as well. crypto.subtle reaches it through
#     hv8_sha256_hex / hv8_hmac_sha256 / hv8_aes_gcm_*, so linking a second copy
#     here would duplicate crypto state. Measured: Chromium ships libboringssl.a
#     as a THIN archive, which a plain -l cannot consume at all.
#
# The Web IDL factory also lives in libhv8 (core/source/interface_factory.cc),
# for the same reason: building v8::FunctionTemplate requires the V8 C++ API.
# An earlier revision of this file compiled those sources here, which was wrong
# and is why this comment exists.

cmake_minimum_required(VERSION 3.20)
project(hv8_ext LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# V8 13.x headers require C++20 (v8config.h errors out on C++17).
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(Python 3.9 COMPONENTS Interpreter Development.Module REQUIRED)

execute_process(
  COMMAND "${Python_EXECUTABLE}" -m nanobind --cmake_dir
  OUTPUT_STRIP_TRAILING_WHITESPACE
  OUTPUT_VARIABLE nanobind_ROOT
  RESULT_VARIABLE nanobind_result
)
if(NOT nanobind_result EQUAL 0 OR NOT nanobind_ROOT)
  message(FATAL_ERROR "nanobind is not installed for ${Python_EXECUTABLE}")
endif()
find_package(nanobind CONFIG REQUIRED)

# Paths come from the environment so the build works on any machine with a
# Chromium checkout.
set(HV8_CORE_DIR "$ENV{HV8_CORE_DIR}" CACHE PATH "Directory holding libhv8")
if(NOT HV8_CORE_DIR)
  message(FATAL_ERROR "Set HV8_CORE_DIR to the directory containing libhv8.so")
endif()

if(NOT EXISTS "${HV8_CORE_DIR}/libhv8.so" AND NOT EXISTS "${HV8_CORE_DIR}/hv8.dll")
  message(FATAL_ERROR "No libhv8 found under ${HV8_CORE_DIR}")
endif()

nanobind_add_module(_hv8 NB_STATIC
  ${CMAKE_CURRENT_SOURCE_DIR}/module.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/extras.cc
)

target_include_directories(_hv8 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

# The core is linked by full path: there is no -lhv8 lookup, so a wrong
# HV8_CORE_DIR fails here rather than silently picking up a system library.
target_link_libraries(_hv8 PRIVATE "${HV8_CORE_DIR}/libhv8.so")

# Only PyInit_* may be exported. Without hidden visibility a --enable-shared
# Python can resolve another module symbol against this one.
set_target_properties(_hv8 PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
  INTERPROCEDURAL_OPTIMIZATION_RELEASE ON
  BUILD_RPATH "$ORIGIN"
  INSTALL_RPATH "$ORIGIN"
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(_hv8 PRIVATE
    -O3 -fvisibility=hidden -fvisibility-inlines-hidden)
  target_link_options(_hv8 PRIVATE -Wl,--exclude-libs,ALL -Wl,-z,defs)
endif()

# Stage the core next to the extension. $ORIGIN resolves to this directory, so a
# wheel that records an absolute build path would work here and nowhere else.
add_custom_command(TARGET _hv8 POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${HV8_CORE_DIR}/libhv8.so"
          "$<TARGET_FILE_DIR:_hv8>/libhv8.so"
  COMMENT "Staging libhv8.so next to the extension"
)
