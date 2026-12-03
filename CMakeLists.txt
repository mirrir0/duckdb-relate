cmake_minimum_required(VERSION 3.5)

# Extension name
set(TARGET_NAME relate)

set(EXTENSION_NAME ${TARGET_NAME}_extension)
set(LOADABLE_EXTENSION_NAME ${TARGET_NAME}_loadable_extension)

project(${TARGET_NAME})

set(CMAKE_CXX_STANDARD "17" CACHE STRING "C++ standard to enforce")
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include_directories(src/include)

# Relate's typed C ABI v2. The static library beside it is built by
# scripts/build-relate.sh out of the `relate` submodule.
include_directories(${CMAKE_CURRENT_LIST_DIR}/relate/surfaces/relate-ffi/include)

# A remote graph answers with the engine's JSON envelope, and JSON is not
# something to parse by hand: yyjson is the parser DuckDB already vendors, so
# this is the same code the engine itself trusts, with no new dependency.
include_directories(SYSTEM ${CMAKE_CURRENT_LIST_DIR}/duckdb/third_party/yyjson/include)
# `cypher()` posts, and DuckDB's own HTTP client is GET-only, so the transport
# is the vendored httplib — the same library, one layer down.
include_directories(SYSTEM ${CMAKE_CURRENT_LIST_DIR}/duckdb/third_party/httplib)

set(EXTENSION_SOURCES
    src/relate_extension.cpp
    src/relate_ffi.cpp
    src/relate_cache.cpp
    src/relate_types.cpp
    src/relate_remote.cpp
    src/relate_secret.cpp
    src/relate_scan.cpp)

# yyjson is a separate static library when the json extension is in the build.
# When it is not — the default here — this extension compiles the one file.
if(TARGET duckdb_yyjson)
  set(RELATE_JSON_LIB duckdb_yyjson)
else()
  list(APPEND EXTENSION_SOURCES ${CMAKE_CURRENT_LIST_DIR}/duckdb/third_party/yyjson/yyjson.cpp)
  set(RELATE_JSON_LIB "")
endif()

# TLS. A deployed graph is `https://`, so a build without it can only reach a
# server on this machine — which is still useful, and is why the failure is a
# clear refusal at bind rather than a missing feature at build time.
find_package(OpenSSL QUIET)

build_static_extension(${TARGET_NAME} ${EXTENSION_SOURCES})
build_loadable_extension(${TARGET_NAME} " " ${EXTENSION_SOURCES})

# Link Relate's Rust staticlib into both the statically linked and the loadable
# artifact, so the extension is self-contained: no shared library, no INSTALL
# dance, no soname.
set(RELATE_STATICLIB "${CMAKE_CURRENT_LIST_DIR}/relate/target/release/librelate_ffi.a")
if(NOT EXISTS "${RELATE_STATICLIB}")
  message(FATAL_ERROR
      "Relate's static library is missing: ${RELATE_STATICLIB}\n"
      "Build it first:  ./scripts/build-relate.sh")
endif()

foreach(EXTENSION_TARGET ${EXTENSION_NAME} ${LOADABLE_EXTENSION_NAME})
  target_link_libraries(${EXTENSION_TARGET} "${RELATE_STATICLIB}")
  if(RELATE_JSON_LIB)
    target_link_libraries(${EXTENSION_TARGET} ${RELATE_JSON_LIB})
  endif()
  if(OpenSSL_FOUND)
    target_compile_definitions(${EXTENSION_TARGET} PRIVATE CPPHTTPLIB_OPENSSL_SUPPORT)
    target_link_libraries(${EXTENSION_TARGET} OpenSSL::SSL OpenSSL::Crypto)
  endif()
  if(APPLE)
    # Rust's std pulls getrandom/security-framework on darwin.
    target_link_libraries(${EXTENSION_TARGET} "-framework Security" "-framework CoreFoundation"
                                             "-framework SystemConfiguration")
  else()
    target_link_libraries(${EXTENSION_TARGET} pthread dl m)
  endif()
endforeach()

if(OpenSSL_FOUND)
  message(STATUS "relate: TLS through OpenSSL ${OPENSSL_VERSION} — https:// graphs are supported")
else()
  message(WARNING
      "relate: OpenSSL not found — this build speaks plain HTTP only, so an https:// graph is refused. "
      "Install OpenSSL (brew install openssl@3) and rebuild to reach a deployed host.")
endif()

install(
  TARGETS ${EXTENSION_NAME}
  EXPORT "${DUCKDB_EXPORT_SET}"
  LIBRARY DESTINATION "${INSTALL_LIB_DIR}"
  ARCHIVE DESTINATION "${INSTALL_LIB_DIR}")
