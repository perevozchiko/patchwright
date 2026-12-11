# Use an installed GoogleTest when there is one, otherwise download it.
find_package(GTest 1.14 CONFIG QUIET)
if(NOT GTest_FOUND)
    include(FetchContent)
    FetchContent_Declare(googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.15.2
        GIT_SHALLOW ON)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
endif()

add_executable(patchwright-tests
    byte_io_test.cpp
    chunker_test.cpp
    directory_test.cpp
    hash_test.cpp
    patch_test.cpp)
target_link_libraries(patchwright-tests PRIVATE patchwright::patchwright GTest::gtest_main)
target_include_directories(patchwright-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
patchwright_set_warnings(patchwright-tests)

include(GoogleTest)
gtest_discover_tests(patchwright-tests DISCOVERY_TIMEOUT 60)
