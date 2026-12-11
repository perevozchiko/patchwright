cmake_minimum_required(VERSION 3.25)

project(patchwright
    VERSION 0.3.0
    DESCRIPTION "Content-defined binary delta patches for game assets and firmware updates"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(PATCHWRIGHT_BUILD_TESTS "Build unit tests" ${PROJECT_IS_TOP_LEVEL})
option(PATCHWRIGHT_BUILD_TOOLS "Build the patchwright command-line tool" ${PROJECT_IS_TOP_LEVEL})
option(PATCHWRIGHT_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(PATCHWRIGHT_WITH_ZSTD "Support zstd-compressed patches" ON)
option(PATCHWRIGHT_FETCH_ZSTD "Download and build zstd if it is not installed" ON)
option(PATCHWRIGHT_VENDOR_ZSTD "Always build a static zstd from source" OFF)
option(PATCHWRIGHT_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

include(cmake/Warnings.cmake)

add_library(patchwright
    src/chunker.cpp
    src/compression.cpp
    src/directory.cpp
    src/hash.cpp
    src/mapped_file.cpp
    src/patch.cpp)
add_library(patchwright::patchwright ALIAS patchwright)

target_include_directories(patchwright
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_features(patchwright PUBLIC cxx_std_23)
patchwright_set_warnings(patchwright)

include(cmake/Zstd.cmake)
if(PATCHWRIGHT_ZSTD_TARGET)
    target_link_libraries(patchwright PRIVATE ${PATCHWRIGHT_ZSTD_TARGET})
    target_compile_definitions(patchwright PRIVATE PATCHWRIGHT_HAS_ZSTD=1)
else()
    target_compile_definitions(patchwright PRIVATE PATCHWRIGHT_HAS_ZSTD=0)
endif()

if(PATCHWRIGHT_SANITIZE)
    if(MSVC)
        message(FATAL_ERROR "PATCHWRIGHT_SANITIZE is supported with GCC and Clang only")
    endif()
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    add_link_options(-fsanitize=address,undefined)
    target_compile_options(patchwright PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    target_link_options(patchwright PUBLIC -fsanitize=address,undefined)
endif()

if(PATCHWRIGHT_BUILD_TOOLS)
    add_executable(patchwright-cli tools/main.cpp)
    set_target_properties(patchwright-cli PROPERTIES OUTPUT_NAME patchwright)
    target_link_libraries(patchwright-cli PRIVATE patchwright::patchwright)
    target_compile_definitions(patchwright-cli PRIVATE PATCHWRIGHT_VERSION="${PROJECT_VERSION}")
    patchwright_set_warnings(patchwright-cli)
endif()

if(PATCHWRIGHT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

if(PATCHWRIGHT_ZSTD_TARGET STREQUAL "libzstd_static")
    # zstd was built from source and has no installable package of its own;
    # install the command-line tool only.
    if(PATCHWRIGHT_BUILD_TOOLS)
        install(TARGETS patchwright-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    endif()
    return()
endif()

install(TARGETS patchwright EXPORT patchwrightTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT patchwrightTargets
    NAMESPACE patchwright::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/patchwright)

if(PATCHWRIGHT_ZSTD_TARGET MATCHES "^zstd::")
    set(PATCHWRIGHT_CONFIG_DEPENDENCIES "find_dependency(zstd CONFIG)")
elseif(PATCHWRIGHT_ZSTD_TARGET)
    set(PATCHWRIGHT_CONFIG_DEPENDENCIES "find_dependency(PkgConfig)\npkg_check_modules(PW_ZSTD REQUIRED IMPORTED_TARGET libzstd)")
endif()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/patchwrightConfig.cmake.in [=[
@PACKAGE_INIT@
include(CMakeFindDependencyMacro)
@PATCHWRIGHT_CONFIG_DEPENDENCIES@
include("${CMAKE_CURRENT_LIST_DIR}/patchwrightTargets.cmake")
]=])
configure_package_config_file(
    ${CMAKE_CURRENT_BINARY_DIR}/patchwrightConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/patchwrightConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/patchwright)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/patchwrightConfigVersion.cmake
    COMPATIBILITY SameMinorVersion)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/patchwrightConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/patchwrightConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/patchwright)

if(PATCHWRIGHT_BUILD_TOOLS)
    install(TARGETS patchwright-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
