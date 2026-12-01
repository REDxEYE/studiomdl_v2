# upstream/ holds the original Win32 viewer for reference; qt6/ is the current frontend.
# render/: toolkit-independent render system (viewport.cpp), SDK filesystem glue, VTF upload, game-agnostic material system and shader
# interface (shader_api.h), and the SFM stdshader_dx9 port (sfm_shaders.cpp); another game's shaders would be a
# sibling of sfm_shaders.cpp. Search paths come from gameinfo.txt through studiomdl's filesystem_init, as dmxconvert does.
add_library(hlmv_render STATIC
        render/viewport.cpp render/mdl_mesh.cpp render/mdl_flex.cpp render/studio_anim.cpp render/game_filesystem.cpp
        render/texture_upload.cpp render/material_system.cpp render/material_proxies.cpp render/vmt_patch.cpp render/sfm_shaders.cpp
        render/mdl_jiggle.cpp
        render/hardware_flex.cpp
        render/render_math.cpp render/render_gl.cpp render/model_session.cpp render/viewer_logic.cpp
        ${PROJECT_SOURCE_DIR}/studiomdl/filesystem_init.cpp)
target_include_directories(hlmv_render PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/render ${PROJECT_SOURCE_DIR}/include)
target_compile_definitions(hlmv_render PUBLIC STATIC_TIER0) # consumers include SDK headers through mdl_mesh.h
# bonesetup/utils/mathlib: the engine's animation code (IBoneSetup, CIKContext, CStudioHdr) used by studio_anim.cpp
target_include_directories(hlmv_render SYSTEM PUBLIC ${OPENGL_INCLUDE_DIR})
if (WIN32)
    # The Microsoft SDK has GL/gl.h but not the Khronos extension header.
    find_path(HLMV_GL_EXT_INCLUDE_DIR NAMES GL/glext.h
              DOC "Khronos OpenGL headers (vcpkg port: opengl-registry)" REQUIRED)
    target_include_directories(hlmv_render SYSTEM PUBLIC "${HLMV_GL_EXT_INCLUDE_DIR}")
endif ()
target_link_libraries(hlmv_render PRIVATE bonesetup utils mathlib filesystem_stdio_v2_static tier2 tier1 tier0 togl_translator)
if (MINGW)
    target_link_libraries(hlmv_render PRIVATE stdc++exp)
endif ()

if (STUDIOMDL_BUILD_HLMV OR STUDIOMDL_BUILD_HLMV_WX)
    add_library(hlmv_gui STATIC gui/flex_panel.cpp gui/jiggle_panel.cpp gui/material_panel.cpp gui/model_panel.cpp
                gui/qc_panel.cpp gui/render_panel.cpp gui/sequence_panel.cpp)
    target_include_directories(hlmv_gui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/gui)
    target_link_libraries(hlmv_gui PUBLIC hlmv_render)
endif ()

if (STUDIOMDL_BUILD_HLMV OR STUDIOMDL_BUILD_SFM_GL_PROBE)
    add_subdirectory(qt6)
endif ()

if (STUDIOMDL_BUILD_HLMV_WX)
    add_subdirectory(wx)
endif ()

if (STUDIOMDL_BUILD_TESTS)
    add_executable(hlmv_render_math_test render/render_math_test.cpp)
    target_link_libraries(hlmv_render_math_test PRIVATE hlmv_render)
    add_test(NAME hlmv_render_math COMMAND hlmv_render_math_test)
    add_executable(hlmv_material_proxies_test render/material_proxies_test.cpp)
    target_link_libraries(hlmv_material_proxies_test PRIVATE hlmv_render)
    add_test(NAME hlmv_material_proxies COMMAND hlmv_material_proxies_test)
    add_executable(hlmv_vmt_patch_test render/vmt_patch_test.cpp)
    target_link_libraries(hlmv_vmt_patch_test PRIVATE hlmv_render)
    add_test(NAME hlmv_vmt_patch COMMAND hlmv_vmt_patch_test)
    add_executable(hlmv_mdl_jiggle_test render/mdl_jiggle_test.cpp)
    target_link_libraries(hlmv_mdl_jiggle_test PRIVATE hlmv_render)
    add_test(NAME hlmv_mdl_jiggle COMMAND hlmv_mdl_jiggle_test)
endif ()
