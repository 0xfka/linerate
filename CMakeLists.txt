cmake_minimum_required(VERSION 3.24)

# Default to Clang while allowing explicit compiler or toolchain overrides.

if(NOT DEFINED CMAKE_CXX_COMPILER AND "$ENV{CXX}" STREQUAL "")
    find_program(CMAKE_CXX_COMPILER NAMES clang++ REQUIRED)
endif()

project(linerate LANGUAGES CXX)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_CXX_FLAGS_DEBUG "-O0 -ggdb -fsanitize=address,undefined")
set(CMAKE_CXX_FLAGS_RELEASE
    "-O2 -DNDEBUG -march=native -flto=full -mtune=native -funroll-loops")

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build configuration" FORCE)
endif()
set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release)

file(GLOB SOURCES CONFIGURE_DEPENDS

    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
)
add_executable(binary ${SOURCES})
set_target_properties(binary PROPERTIES

    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBURING REQUIRED IMPORTED_TARGET liburing)

target_link_libraries(binary PRIVATE PkgConfig::LIBURING)

include(FetchContent)
FetchContent_Declare(
  googletest
  URL https://github.com/google/googletest/archive/refs/tags/v1.18.0.zip
)
FetchContent_MakeAvailable(googletest)

set(BOOST_INCLUDE_LIBRARIES align)
FetchContent_Declare(
  Boost
  URL https://github.com/boostorg/boost/releases/download/boost-1.90.0/boost-1.90.0-cmake.tar.xz
  URL_HASH SHA256=aca59f889f0f32028ad88ba6764582b63c916ce5f77b31289ad19421a96c555f
  FIND_PACKAGE_ARGS CONFIG
)
FetchContent_MakeAvailable(Boost)
if(TARGET Boost::align)
  set(BOOST_ALIGN Boost::align)
else()
  set(BOOST_ALIGN Boost::headers)
endif()
target_link_libraries(binary PRIVATE ${BOOST_ALIGN})

enable_testing()
include(GoogleTest)
# One test target per tests/test_<name>.cpp, named <name>
# `unit_tests` builds all of them.
add_custom_target(unit_tests)
file(GLOB TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_*.cpp")
foreach(test_src IN LISTS TEST_SOURCES)
    get_filename_component(test_name ${test_src} NAME_WE)
    string(REGEX REPLACE "^test_" "" test_name ${test_name})
    add_executable(${test_name} ${test_src})
    set_target_properties(${test_name} PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
    target_link_libraries(${test_name} PRIVATE GTest::gtest_main ${BOOST_ALIGN} PkgConfig::LIBURING)
    target_link_options(${test_name} PRIVATE -fuse-ld=mold -flto)
    add_test(NAME ${test_name} COMMAND ${test_name})
    gtest_discover_tests(${test_name})
    add_dependencies(unit_tests ${test_name})
endforeach()


target_compile_options(binary PRIVATE
    -Wall -Wextra -g -fno-omit-frame-pointer -flto -fno-rtti -fno-exceptions
)
target_link_options(binary PRIVATE -fuse-ld=mold -flto)

