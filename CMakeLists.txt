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

set(EXTENSION_SOURCES
    src/relate_extension.cpp
    src/relate_ffi.cpp
    src/relate_cache.cpp
    src/relate_types.cpp
    src/relate_scan.cpp)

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
  if(APPLE)
    # Rust's std pulls getrandom/security-framework on darwin.
    target_link_libraries(${EXTENSION_TARGET} "-framework Security" "-framework CoreFoundation"
                                             "-framework SystemConfiguration")
  else()
    target_link_libraries(${EXTENSION_TARGET} pthread dl m)
  endif()
endforeach()

install(
  TARGETS ${EXTENSION_NAME}
  EXPORT "${DUCKDB_EXPORT_SET}"
  LIBRARY DESTINATION "${INSTALL_LIB_DIR}"
  ARCHIVE DESTINATION "${INSTALL_LIB_DIR}")
