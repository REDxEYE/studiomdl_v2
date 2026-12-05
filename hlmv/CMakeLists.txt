# qt6/ and wx/ share model code in mdl/, materials and textures in vmt/, and the OpenGL backend in render/gl/.
# upstream/ holds the original Win32 viewer for reference.
if (NOT TARGET hlmv_model)
    add_subdirectory(mdl)
endif ()

add_library(hlmv_render STATIC
        game_filesystem.cpp
        mdl/mdl_jiggle.cpp
        mdl/mdl_jiggle_axis.cpp
        mdl/model_session.cpp
        mdl/studio_anim.cpp
        vmt/material_proxies.cpp
        vmt/material_system.cpp
        vmt/texture_upload.cpp
        vmt/vmt_patch.cpp
        render/viewer_logic.cpp
        render/gl/hardware_flex.cpp
        render/gl/render_gl.cpp
        render/gl/sfm_shaders.cpp
        render/gl/viewport.cpp
        ${PROJECT_SOURCE_DIR}/studiomdl/filesystem_init.cpp)
target_include_directories(hlmv_render PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/mdl
        ${CMAKE_CURRENT_SOURCE_DIR}/render
        ${CMAKE_CURRENT_SOURCE_DIR}/vmt
        ${PROJECT_SOURCE_DIR}/include)
target_compile_definitions(hlmv_render PUBLIC STATIC_TIER0) # consumers include SDK headers through mdl_mesh.h
# bonesetup/utils/mathlib: the engine's animation code (IBoneSetup, CIKContext, CStudioHdr) used by studio_anim.cpp
target_include_directories(hlmv_render SYSTEM PUBLIC ${OPENGL_INCLUDE_DIR})
if (WIN32)
    # The Microsoft SDK has GL/gl.h but not the Khronos extension header.
    find_path(HLMV_GL_EXT_INCLUDE_DIR NAMES GL/glext.h
              DOC "Khronos OpenGL headers (vcpkg port: opengl-registry)" REQUIRED)
    target_include_directories(hlmv_render SYSTEM PUBLIC "${HLMV_GL_EXT_INCLUDE_DIR}")
endif ()
target_link_libraries(hlmv_render PUBLIC hlmv_model PRIVATE bonesetup utils filesystem_stdio_v2_static tier2 togl_translator)
if (MINGW)
    target_link_libraries(hlmv_render PRIVATE stdc++exp)
endif ()

if (STUDIOMDL_BUILD_HLMV OR STUDIOMDL_BUILD_HLMV_WX)
    add_library(hlmv_gui STATIC gui/flex_panel.cpp gui/jiggle_panel.cpp gui/material_panel.cpp gui/model_panel.cpp
                gui/qc_panel.cpp gui/render_panel.cpp gui/sequence_panel.cpp)
    target_include_directories(hlmv_gui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/gui)
    target_link_libraries(hlmv_gui PUBLIC hlmv_render)
endif ()

# Embeddable offscreen viewer: own GL context (EGL loaded at runtime on Linux, hidden WGL window on Windows).
if (STUDIOMDL_BUILD_HEADLESS_VIEWER)
    find_package(Threads REQUIRED)
    add_library(hlmv_headless STATIC headless/headless_viewer.cpp)
    target_include_directories(hlmv_headless PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/headless)
    target_link_libraries(hlmv_headless PUBLIC hlmv_render PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    target_compile_features(hlmv_headless PUBLIC cxx_std_23)
    if (WIN32)
        target_link_libraries(hlmv_headless PRIVATE opengl32 gdi32 user32)
    endif ()
    if (MINGW)
        target_link_libraries(hlmv_headless PRIVATE stdc++exp)
    endif ()
    add_library(studiomdl::headless_viewer ALIAS hlmv_headless)
endif ()

if (STUDIOMDL_BUILD_HLMV OR STUDIOMDL_BUILD_SFM_GL_PROBE)
    add_subdirectory(qt6)
endif ()

if (STUDIOMDL_BUILD_HLMV_WX)
    add_subdirectory(wx)
endif ()
