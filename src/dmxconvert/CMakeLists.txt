add_executable(dmxconvert
        dmxconvert.cpp
        ../libs/filesystem/filesystem_init.cpp
        ../studiomdl/processing.cpp
        ../studiomdl/studiomdl_errors.cpp
        ../studiomdl/studiomdl_helpers.cpp)
target_compile_definitions(dmxconvert PRIVATE STATIC_TIER0)
target_include_directories(dmxconvert PRIVATE ${PROJECT_SOURCE_DIR}/include ../studiomdl/include)
target_link_libraries(dmxconvert PRIVATE
        tier0 tier1 tier2 appframework datamodel dmserializers mathlib filesystem_stdio_v2_static)
set_target_properties(dmxconvert PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})
if (MINGW)
    target_link_libraries(dmxconvert PRIVATE stdc++exp)
endif ()
