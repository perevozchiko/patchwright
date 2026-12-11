# Finds zstd for patch compression and sets PATCHWRIGHT_ZSTD_TARGET.
# Order: an installed zstd CMake package (apt, Homebrew, vcpkg), then
# pkg-config, then building zstd from source with FetchContent.
# PATCHWRIGHT_VENDOR_ZSTD skips the system lookup and always builds a static
# zstd from source, which is what the release binaries use.

set(PATCHWRIGHT_ZSTD_TARGET "")
if(NOT PATCHWRIGHT_WITH_ZSTD)
    message(STATUS "patchwright: zstd support disabled")
    return()
endif()

if(NOT PATCHWRIGHT_VENDOR_ZSTD)
    find_package(zstd CONFIG QUIET)
    if(TARGET zstd::libzstd_static)
        set(PATCHWRIGHT_ZSTD_TARGET zstd::libzstd_static)
    elseif(TARGET zstd::libzstd_shared)
        set(PATCHWRIGHT_ZSTD_TARGET zstd::libzstd_shared)
    elseif(TARGET zstd::libzstd)
        set(PATCHWRIGHT_ZSTD_TARGET zstd::libzstd)
    endif()
endif()

if(NOT PATCHWRIGHT_ZSTD_TARGET AND NOT PATCHWRIGHT_VENDOR_ZSTD)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(PW_ZSTD QUIET IMPORTED_TARGET libzstd)
        if(PW_ZSTD_FOUND)
            set(PATCHWRIGHT_ZSTD_TARGET PkgConfig::PW_ZSTD)
        endif()
    endif()
endif()

if(NOT PATCHWRIGHT_ZSTD_TARGET AND (PATCHWRIGHT_FETCH_ZSTD OR PATCHWRIGHT_VENDOR_ZSTD))
    include(FetchContent)
    set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
    set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(zstd
        GIT_REPOSITORY https://github.com/facebook/zstd.git
        GIT_TAG v1.5.6
        GIT_SHALLOW ON
        SOURCE_SUBDIR build/cmake)
    FetchContent_MakeAvailable(zstd)
    target_include_directories(libzstd_static INTERFACE $<BUILD_INTERFACE:${zstd_SOURCE_DIR}/lib>)
    set(PATCHWRIGHT_ZSTD_TARGET libzstd_static)
endif()

if(PATCHWRIGHT_ZSTD_TARGET)
    message(STATUS "patchwright: zstd support via ${PATCHWRIGHT_ZSTD_TARGET}")
else()
    message(WARNING "patchwright: zstd not found, building without compression support")
endif()
