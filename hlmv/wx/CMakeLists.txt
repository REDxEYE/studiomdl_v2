# Require an installed wxWidgets build configured with wxBUILD_SHARED=OFF and wxUSE_OPENGL=ON.
find_package(wxWidgets 3.2 REQUIRED CONFIG COMPONENTS core base gl)
foreach (component IN ITEMS core base gl)
    get_target_property(wx_type wx::${component} TYPE)
    if (NOT wx_type STREQUAL "STATIC_LIBRARY")
        message(FATAL_ERROR "hlmv_wx needs static wxWidgets; set wxWidgets_DIR to its static CMake package")
    endif ()
endforeach ()

add_executable(hlmv_wx WIN32 main.cpp)
set_target_properties(hlmv_wx PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/..")
target_link_libraries(hlmv_wx PRIVATE hlmv_gui OpenGL::GL wx::gl wx::core wx::base)

if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(OpenGL REQUIRED OPTIONAL_COMPONENTS EGL)
    if (TARGET OpenGL::EGL)
        target_link_libraries(hlmv_wx PRIVATE OpenGL::EGL)
    endif ()
endif ()
