cmake_minimum_required(VERSION 3.16)
if(NOT CMAKE_OSX_DEPLOYMENT_TARGET) # only macOS looks at it: let the program run on older ones too
  set(CMAKE_OSX_DEPLOYMENT_TARGET 11.0 CACHE STRING "The oldest macOS" FORCE)
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded) # one file that needs nothing installed
project(bright CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

# The standard library is part of the program, so that it works without the file too
file(READ prelude.bri PRELUDE)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS prelude.bri)
file(CONFIGURE OUTPUT prelude.cpp CONTENT "#include \"compiler.h\"\nconst char* const PRELUDE = R\"prelude(@PRELUDE@)prelude\";\n" @ONLY)

add_executable(bright
  src/base.cpp src/ast.cpp src/parser.cpp src/z80asm.cpp src/compiler.cpp src/checks.cpp src/pictures.cpp
  src/codegen.cpp src/statements.cpp src/layout.cpp src/timing.cpp src/output.cpp src/main.cpp ${CMAKE_CURRENT_BINARY_DIR}/prelude.cpp)
target_include_directories(bright PRIVATE src)

if(MSVC)
  target_compile_options(bright PRIVATE /W3 /utf-8 /fp:precise)
else()
  # the search for registers compares costs: every computer has to round them the same way
  target_compile_options(bright PRIVATE -Wall -Wextra -ffp-contract=off)
endif()
if(MSVC)
  target_sources(bright PRIVATE src/windows.manifest)
elseif(MINGW)
  target_sources(bright PRIVATE src/windows.rc)
  target_link_options(bright PRIVATE -static)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL Linux)
  target_link_options(bright PRIVATE -static-libstdc++ -static-libgcc)
endif()

# cmake --build build --target vsix: the extension for VS Code, with this compiler in it
set(ARCH ${CMAKE_SYSTEM_PROCESSOR})
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
  set(ARCH ${CMAKE_OSX_ARCHITECTURES})
endif()
if(ARCH MATCHES "^(arm64|aarch64|ARM64)$")
  set(ARCH arm64)
else()
  set(ARCH x64)
endif()
if(APPLE)
  set(PLATFORM darwin-${ARCH})
elseif(WIN32)
  set(PLATFORM win32-${ARCH})
else()
  set(PLATFORM linux-${ARCH})
endif()
add_custom_target(vsix COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_CURRENT_SOURCE_DIR} -DCOMPILER=$<TARGET_FILE:bright>
  -DPLATFORM=${PLATFORM} -DOUT=${CMAKE_CURRENT_BINARY_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/vsix.cmake VERBATIM)
add_dependencies(vsix bright)

install(TARGETS bright)
install(FILES prelude.bri DESTINATION share/bright)
