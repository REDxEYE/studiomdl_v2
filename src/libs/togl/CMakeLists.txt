# The D3D9 shader bytecode to GLSL translator from the CS:GO togl (the GL runtime itself is not ported)
add_library(togl_translator STATIC
        dx9asmtogl2.cpp
        glsl_temporaries.cpp
        shader_ast.cpp
        vcs.cpp
        ../../../include/togl/dx9asmtogl2.h
        ../../../include/togl/d3d9_shader_tokens.h
)
target_include_directories(togl_translator PUBLIC ../../../include)
target_link_libraries(togl_translator PUBLIC tier0 tier1 PRIVATE LibLZMA::LibLZMA)

option(STUDIOMDL_BUILD_VCS_LEGACY_GLSL "Enable MojoShader for legacy VCS shader export" OFF)
if (STUDIOMDL_BUILD_VCS_LEGACY_GLSL)
    include(FetchContent)
    FetchContent_Declare(mojoshader
        GIT_REPOSITORY https://github.com/icculus/mojoshader.git
        GIT_TAG d4b40d87737d770fd62f256f9e718a65d223504f
    )
    FetchContent_MakeAvailable(mojoshader)
    target_include_directories(togl_translator PRIVATE "${mojoshader_SOURCE_DIR}")
    target_compile_definitions(togl_translator PRIVATE TOGL_VCS_MOJOSHADER)
    target_link_libraries(togl_translator PRIVATE mojoshader)
endif ()

if (STUDIOMDL_BUILD_TESTS)
    add_executable(togl_shader_ast_test shader_ast_test.cpp)
    target_link_libraries(togl_shader_ast_test PRIVATE togl_translator)
    if (MINGW)
        target_link_libraries(togl_shader_ast_test PRIVATE stdc++exp)
    endif ()
endif ()
