add_library(hlmv_model STATIC
        ../asset_file.cpp
        ../render/render_math.cpp
        ../vmt/vmt_patch.cpp
        mdl_flex.cpp
        mdl_mesh.cpp)
target_include_directories(hlmv_model
        PUBLIC ${PROJECT_SOURCE_DIR}/include/hlmv ${PROJECT_SOURCE_DIR}/include
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_compile_definitions(hlmv_model PUBLIC STATIC_TIER0)
target_link_libraries(hlmv_model PRIVATE mathlib filesystem_stdfile tier1 tier0)
if (MINGW)
    target_link_libraries(hlmv_model PRIVATE stdc++exp)
endif ()

if (STUDIOMDL_BUILD_COMPILED_PREVIEW)
    add_library(hlmv_compiled_preview STATIC compiled_preview.cpp sfm_preview_material.cpp)
    target_include_directories(hlmv_compiled_preview PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
    target_link_libraries(hlmv_compiled_preview PUBLIC hlmv_model)
    target_compile_features(hlmv_compiled_preview PUBLIC cxx_std_23)
    target_compile_definitions(hlmv_compiled_preview INTERFACE ${PLATFORM_DEFINES})
    add_library(studiomdl::compiled_preview ALIAS hlmv_compiled_preview)
endif ()
