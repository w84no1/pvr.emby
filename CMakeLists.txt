cmake_minimum_required(VERSION 3.16)
project(pvr.emby LANGUAGES CXX)

if(APPLE AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
  if(CMAKE_OSX_ARCHITECTURES MATCHES "arm64" OR CMAKE_SYSTEM_PROCESSOR MATCHES "arm64")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS deployment version")
  else()
    set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15" CACHE STRING "Minimum macOS deployment version")
  endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BUILD_KODI_ADDON "Build Kodi binary PVR addon" ON)
option(BUILD_TESTING "Build standalone core unit tests" OFF)

set(EMBY_CORE_SOURCES
  src/core/ChannelManager.cpp
  src/core/DvrManager.cpp
  src/core/EmbyApiClient.cpp
  src/core/EmbyAuth.cpp
  src/core/GenreMapper.cpp
  src/core/IdMapper.cpp
  src/core/TimeUtils.cpp
  src/core/TimeshiftBuffer.cpp
)

set(EMBY_CORE_HEADERS
  src/core/ChannelManager.h
  src/core/DvrManager.h
  src/core/EmbyApiClient.h
  src/core/EmbyAuth.h
  src/core/EmbyConfig.h
  src/core/EmbyModels.h
  src/core/GenreMapper.h
  src/core/IHttpClient.h
  src/core/ILogger.h
  src/core/IdMapper.h
  src/core/TimeUtils.h
  src/core/TimeshiftBuffer.h
)

add_library(emby_core STATIC ${EMBY_CORE_SOURCES} ${EMBY_CORE_HEADERS})
set_target_properties(emby_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(emby_core
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/lib
)

if(WIN32 OR MSVC)
  target_compile_definitions(emby_core PUBLIC NOMINMAX _CRT_SECURE_NO_WARNINGS)
endif()

if(CMAKE_SIZEOF_VOID_P EQUAL 4 AND NOT WIN32 AND NOT ANDROID)
  target_compile_definitions(emby_core PUBLIC _FILE_OFFSET_BITS=64)
endif()

if(MSVC)
  target_compile_options(emby_core PRIVATE /W4 /permissive-)
else()
  target_compile_options(emby_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(BUILD_KODI_ADDON)
  find_package(Kodi REQUIRED)

  include_directories(
    ${KODI_INCLUDE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/lib
  )

  set(EMBY_ADDON_VERSION "0.2.0")
  if(EXISTS "${KODI_INCLUDE_DIR}/versions.h")
    file(STRINGS "${KODI_INCLUDE_DIR}/versions.h" _pvr_ver_line
      REGEX "#define ADDON_INSTANCE_VERSION_PVR[ \t]+\"")
    if(_pvr_ver_line MATCHES "\"([0-9]+)\\.")
      if(CMAKE_MATCH_1 GREATER_EQUAL 9)
        add_compile_definitions(KODI_PVR_PIERS)
      endif()
    endif()
  endif()
  add_compile_definitions(PVR_EMBY_VERSION=${EMBY_ADDON_VERSION})

  if(WIN32 OR MSVC)
    add_compile_definitions(NOMINMAX _CRT_SECURE_NO_WARNINGS)
  endif()
  if(CMAKE_SIZEOF_VOID_P EQUAL 4 AND NOT WIN32 AND NOT ANDROID)
    add_compile_definitions(_FILE_OFFSET_BITS=64)
  endif()

  set(EMBY_SOURCES
    ${EMBY_CORE_SOURCES}
    src/kodi/AddonEntry.cpp
    src/kodi/EmbyPVRClient.cpp
    src/kodi/KodiHttpClient.cpp
    src/kodi/KodiLogger.cpp
    src/kodi/LiveStreamSession.cpp
    src/kodi/RecordedStreamSession.cpp
  )

  set(EMBY_HEADERS
    ${EMBY_CORE_HEADERS}
    src/kodi/EmbyPVRClient.h
    src/kodi/KodiHttpClient.h
    src/kodi/KodiLogger.h
    src/kodi/LiveStreamSession.h
    src/kodi/RecordedStreamSession.h
  )

  build_addon(pvr.emby EMBY DEPLIBS)
endif()

if(BUILD_TESTING)
  enable_testing()
  find_package(Threads REQUIRED)

  add_executable(pvr_emby_tests
    tests/TestEmbyCore.cpp
    tests/MockHttpClient.h
    tests/TestFramework.h
  )
  target_include_directories(pvr_emby_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(pvr_emby_tests PRIVATE emby_core Threads::Threads)
  if(MSVC)
    target_compile_options(pvr_emby_tests PRIVATE /W4 /permissive-)
  else()
    target_compile_options(pvr_emby_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME pvr_emby_tests COMMAND pvr_emby_tests)
endif()
