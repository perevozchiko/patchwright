cmake_minimum_required(VERSION 3.25)

project(patchwright
    VERSION 0.1.0
    DESCRIPTION "Content-defined binary delta patches for game assets and firmware updates"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(PATCHWRIGHT_BUILD_TESTS "Build unit tests" ${PROJECT_IS_TOP_LEVEL})
option(PATCHWRIGHT_BUILD_TOOLS "Build the patchwright command-line tool" ${PROJECT_IS_TOP_LEVEL})
option(PATCHWRIGHT_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(PATCHWRIGHT_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

include(cmake/Warnings.cmake)

add_library(patchwright
    src/chunker.cpp
    src/hash.cpp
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
    patchwright_set_warnings(patchwright-cli)
endif()

if(PATCHWRIGHT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

include(GNUInstallDirs)
install(TARGETS patchwright EXPORT patchwrightTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT patchwrightTargets
    NAMESPACE patchwright::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/patchwright)
if(PATCHWRIGHT_BUILD_TOOLS)
    install(TARGETS patchwright-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
