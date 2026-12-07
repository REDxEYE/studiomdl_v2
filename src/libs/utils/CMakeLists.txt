cmake_minimum_required(VERSION 3.22)
project(utils)

set(CMAKE_CXX_STANDARD 23)
if (CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(PLATFORM_DEFINES COMPILER_MSVC64 COMPILER_MSVC)
elseif (CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(PLATFORM_DEFINES COMPILER_MSVC32 COMPILER_MSVC _X86_)
endif ()

add_library(utils
        cmdlib.cpp
        filesystem_tools.cpp
        scriplib.cpp
        studio.cpp
        studiohdr_host.cpp
        studio_virtualmodel.cpp
        interpolatortypes.cpp
)
target_include_directories(utils PUBLIC ../../../include)
target_include_directories(utils PRIVATE ../../../include/common)
target_compile_definitions(utils PRIVATE -DSTATIC_TIER0)
target_link_libraries(utils PRIVATE tier0 filesystem_stdfile)
