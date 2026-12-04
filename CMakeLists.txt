cmake_minimum_required(VERSION 3.25)
project(SharpCam VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# Static CRT on Windows: sharpcam.dll is loaded into other people's processes and must not need a redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(SHARPCAM_BUILD_TESTS "Build the unit tests" ON)
option(SHARPCAM_BUILD_EXAMPLES "Build the C++ example" ON)

set(SC_NATIVE_DIR "${CMAKE_SOURCE_DIR}/src/Native")

# One version: project(VERSION) and the macro in the public header must agree.
file(STRINGS "${SC_NATIVE_DIR}/include/sharpcam/sharpcam.h" SC_HEADER_VERSION_LINE REGEX "^#define SHARPCAM_VERSION_STRING")
if(NOT SC_HEADER_VERSION_LINE MATCHES "\"${PROJECT_VERSION}\"")
  message(FATAL_ERROR "SHARPCAM_VERSION_STRING in src/Native/include/sharpcam/sharpcam.h (${SC_HEADER_VERSION_LINE}) does not match project version ${PROJECT_VERSION}")
endif()

# Must come before the targets are created: the library, the tests and the examples land side by side.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8 /Zc:__cplusplus /Zi)
  add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
  add_link_options(/DEBUG /OPT:REF /OPT:ICF)
else()
  add_compile_options(-Wall -Wextra -Wno-unused-parameter)
  # debug info in release builds; CI/packaging splits it into a separate file
  string(APPEND CMAKE_CXX_FLAGS_RELEASE " -g")
endif()

# ---- code shared by the library and the tests ---------------------------------------------------------------------
set(SC_COMMON_SOURCES
  ${SC_NATIVE_DIR}/common/error.cpp
  ${SC_NATIVE_DIR}/common/pixel.cpp)
if(WIN32)
  list(APPEND SC_COMMON_SOURCES
    ${SC_NATIVE_DIR}/common/shm.cpp
    ${SC_NATIVE_DIR}/common/winutil.cpp)
endif()
add_library(sharpcam_common STATIC ${SC_COMMON_SOURCES})
target_include_directories(sharpcam_common PUBLIC ${SC_NATIVE_DIR}/include ${SC_NATIVE_DIR}/common)

# ---- the library --------------------------------------------------------------------------------------------------
if(WIN32)
  set(SC_PLATFORM_SOURCES
    ${SC_NATIVE_DIR}/api/win_platform.cpp
    ${SC_NATIVE_DIR}/api/win_com.cpp
    ${SC_NATIVE_DIR}/api/sharpcam.def
    ${SC_NATIVE_DIR}/backends/win_common/win_producer.cpp
    ${SC_NATIVE_DIR}/backends/win_common/frame_feeder.cpp
    ${SC_NATIVE_DIR}/backends/win_mf/mf_backend.cpp
    ${SC_NATIVE_DIR}/backends/win_mf/mf_source.cpp
    ${SC_NATIVE_DIR}/backends/win_dshow/dshow_backend.cpp
    ${SC_NATIVE_DIR}/backends/win_dshow/dshow_filter.cpp)
  set(SC_INCLUDES
    ${SC_NATIVE_DIR}/api
    ${SC_NATIVE_DIR}/backends/win_common
    ${SC_NATIVE_DIR}/backends/win_mf
    ${SC_NATIVE_DIR}/backends/win_dshow)
else()
  set(SC_PLATFORM_SOURCES
    ${SC_NATIVE_DIR}/api/linux_platform.cpp
    ${SC_NATIVE_DIR}/backends/linux_pipewire/pw_backend.cpp)
  set(SC_INCLUDES
    ${SC_NATIVE_DIR}/api
    ${SC_NATIVE_DIR}/backends/linux_pipewire)
endif()

add_library(sharpcam SHARED ${SC_NATIVE_DIR}/api/api.cpp ${SC_PLATFORM_SOURCES})
target_compile_definitions(sharpcam PRIVATE SHARPCAM_BUILD)
target_include_directories(sharpcam PRIVATE ${SC_INCLUDES})
target_link_libraries(sharpcam PRIVATE sharpcam_common)

if(WIN32)
  # Only what every process already has loaded; Media Foundation is delay loaded so the DirectShow side of the DLL
  # (which lands in Chrome, Zoom, OBS, ...) never pulls it in.
  target_link_libraries(sharpcam PRIVATE advapi32 ole32 uuid mfplat mfuuid delayimp)
  target_link_options(sharpcam PRIVATE /DELAYLOAD:mfplat.dll)
  if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set_target_properties(sharpcam PROPERTIES OUTPUT_NAME sharpcam_x86)
  endif()
else()
  # Headers only: libpipewire is loaded with dlopen at runtime, so nothing links against it.
  set(SHARPCAM_PIPEWIRE_PREFIX "" CACHE PATH "Prefix that contains include/pipewire-0.3 and include/spa-0.2")
  find_path(SC_PIPEWIRE_INCLUDE pipewire/pipewire.h
    HINTS "${SHARPCAM_PIPEWIRE_PREFIX}/include" "${SHARPCAM_PIPEWIRE_PREFIX}/usr/include"
    PATH_SUFFIXES pipewire-0.3)
  find_path(SC_SPA_INCLUDE spa/utils/defs.h
    HINTS "${SHARPCAM_PIPEWIRE_PREFIX}/include" "${SHARPCAM_PIPEWIRE_PREFIX}/usr/include"
    PATH_SUFFIXES spa-0.2)
  if(NOT SC_PIPEWIRE_INCLUDE OR NOT SC_SPA_INCLUDE)
    message(FATAL_ERROR "PipeWire headers not found. Install libpipewire-0.3-dev and libspa-0.2-dev "
                        "or set -DSHARPCAM_PIPEWIRE_PREFIX=<prefix>.")
  endif()
  target_include_directories(sharpcam SYSTEM PRIVATE ${SC_PIPEWIRE_INCLUDE} ${SC_SPA_INCLUDE})
  find_package(Threads REQUIRED)
  target_link_libraries(sharpcam PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
  target_link_options(sharpcam PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -Wl,-z,relro,-z,now)
  set_target_properties(sharpcam PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION 1)
endif()

# `cmake --build --preset <preset> --target stage` copies the library to <stage dir>/<rid>/, where src/DotNet picks it up.
if(CMAKE_BUILD_TYPE)
  string(TOLOWER "${CMAKE_BUILD_TYPE}" SC_BUILD_TIER)
else()
  set(SC_BUILD_TIER "release")
endif()
set(SHARPCAM_STAGE_DIR "${CMAKE_SOURCE_DIR}/.temp/native/${SC_BUILD_TIER}" CACHE PATH "Where the 'stage' target puts the library for the .NET package")
if(WIN32)
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(SC_RID win-x64)
  else()
    set(SC_RID win-x86)
  endif()
  set(SC_STAGED_NAME "$<TARGET_FILE_NAME:sharpcam>")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
  set(SC_RID linux-arm64)
  set(SC_STAGED_NAME libsharpcam.so)
else()
  set(SC_RID linux-x64)
  set(SC_STAGED_NAME libsharpcam.so)
endif()
add_custom_target(stage
  COMMAND ${CMAKE_COMMAND} -E make_directory "${SHARPCAM_STAGE_DIR}/${SC_RID}"
  COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:sharpcam>" "${SHARPCAM_STAGE_DIR}/${SC_RID}/${SC_STAGED_NAME}"
  DEPENDS sharpcam
  COMMENT "Staging ${SC_RID} library in ${SHARPCAM_STAGE_DIR}")

install(TARGETS sharpcam RUNTIME DESTINATION bin LIBRARY DESTINATION lib ARCHIVE DESTINATION lib)
install(FILES ${SC_NATIVE_DIR}/include/sharpcam/sharpcam.h DESTINATION include/sharpcam)
if(MSVC)
  install(FILES $<TARGET_PDB_FILE:sharpcam> DESTINATION symbols OPTIONAL)
endif()

if(SHARPCAM_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
if(SHARPCAM_BUILD_EXAMPLES)
  add_subdirectory(examples/CppColorBar)
endif()
