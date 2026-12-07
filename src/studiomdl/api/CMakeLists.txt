# The model builder and QC API. Only the C/C++ API headers are exposed to consumers, not the rest of the SDK.
file(GLOB SMDL_API_SOURCES CONFIGURE_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/apply/*.cpp)
file(GLOB SMDL_API_HEADERS CONFIGURE_DEPENDS RELATIVE ${PROJECT_SOURCE_DIR}/include
        ${PROJECT_SOURCE_DIR}/include/studiomdl/c/*.h
        ${PROJECT_SOURCE_DIR}/include/studiomdl/cpp/*.hpp
        ${PROJECT_SOURCE_DIR}/include/studiomdl/studiomdl.hpp
        ${PROJECT_SOURCE_DIR}/include/studiomdl/studiomdl_api.h)
set(SMDL_API_INCLUDE_DIR ${CMAKE_CURRENT_BINARY_DIR}/include)
foreach (header IN LISTS SMDL_API_HEADERS)
    configure_file(${PROJECT_SOURCE_DIR}/include/${header} ${SMDL_API_INCLUDE_DIR}/${header} COPYONLY)
endforeach ()

# The same API sources, with dllexport for the Windows DLL and no explicit exports for static hosts.
foreach (target IN ITEMS studiomdl_api studiomdl_api_static)
    add_library(${target} OBJECT ${SMDL_API_SOURCES})
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include/smdl_api)
    target_link_libraries(${target} PUBLIC studiomdl_core)
endforeach ()
target_compile_definitions(studiomdl_api PRIVATE SMDL_BUILDING)
target_compile_definitions(studiomdl_api_static PUBLIC SMDL_STATIC)

# studiomdl as a library (studiomdl.dll / libstudiomdl.so): the compiler plus the API, only smdl_* exported
# (hidden visibility by default, --exclude-libs for the static libraries, a version script on Linux).
add_library(studiomdl_shared SHARED)
target_link_libraries(studiomdl_shared PRIVATE studiomdl_api studiomdl_core)
target_include_directories(studiomdl_shared PUBLIC ${SMDL_API_INCLUDE_DIR})
set_target_properties(studiomdl_shared PROPERTIES
        OUTPUT_NAME studiomdl
        LIBRARY_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}
        RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})
if (WIN32)
    set_target_properties(studiomdl_shared PROPERTIES PREFIX "")  # studiomdl.dll, also with MinGW
endif ()
if (NOT MSVC AND NOT APPLE)
    # Every symbol must resolve inside the library (shared libraries allow undefined ones by default on Linux; the
    # Apple linker reports them by default and MSVC always does)
    target_link_options(studiomdl_shared PRIVATE LINKER:--no-undefined)
endif ()
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(studiomdl_shared PRIVATE LINKER:--exclude-libs,ALL
            LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/smdl_exports.map)
    set_property(TARGET studiomdl_shared APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/smdl_exports.map)
endif ()

# The same library as a static archive (libstudiomdl.a / studiomdl.lib) for another CMake project. Built from the same
# compiler objects as the shared library (the API objects are recompiled with SMDL_STATIC). Linking it gives the host:
# - SMDL_STATIC (SMDL_API expands to nothing) and the include directory of the C/C++ API headers, nothing else of ours
#   (the Valve include directories stay private);
# - every object of studiomdl_core and studiomdl_api_static, not only the ones the host's calls reference: element factories
#   and other self-registering objects would be dropped from a static archive, which changes the output silently;
# - the bundled static libraries (tier0 ... vphys_lite, meshoptimizer) through the link interface.
add_library(studiomdl_static STATIC)
target_link_libraries(studiomdl_static
        PRIVATE studiomdl_api_static studiomdl_core
        INTERFACE $<TARGET_OBJECTS:studiomdl_api_static> $<TARGET_OBJECTS:studiomdl_core>)
target_compile_definitions(studiomdl_static PUBLIC SMDL_STATIC)
target_include_directories(studiomdl_static PUBLIC ${SMDL_API_INCLUDE_DIR})
set_target_properties(studiomdl_static PROPERTIES
        # studiomdl.lib is the import library of studiomdl.dll with MSVC
        OUTPUT_NAME $<IF:$<BOOL:${MSVC}>,studiomdl_static,studiomdl>
        ARCHIVE_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})

add_library(studiomdl::studiomdl ALIAS studiomdl_shared)
add_library(studiomdl::static ALIAS studiomdl_static)

if (NOT PROJECT_IS_TOP_LEVEL)
    # A host that links studiomdl::static doesn't need the shared library built with `all`
    set_target_properties(studiomdl_shared PROPERTIES EXCLUDE_FROM_ALL ON)
endif ()

# Usage examples of the C++ API (built at top level only, so they keep compiling and IDEs know their flags)
if (PROJECT_IS_TOP_LEVEL)
    foreach (example IN ITEMS cube many_flexes)
        add_executable(smdl_example_${example} examples/${example}.cpp)
        target_link_libraries(smdl_example_${example} PRIVATE studiomdl_static)
        set_target_properties(smdl_example_${example} PROPERTIES
                CXX_STANDARD 20 RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})
    endforeach ()
endif ()
