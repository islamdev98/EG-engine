cmake_minimum_required(VERSION 3.24)

project(EGEngine VERSION 0.1.0 LANGUAGES CXX)
enable_language(C)

if(NOT WIN32)
    message(FATAL_ERROR "EG Engine currently requires Windows; the editor and Diligent backends are mandatory.")
endif()

include(CTest)

set(EG_ENGINE_AR "" CACHE FILEPATH "Optional archiver executable, such as Zig's ar wrapper")
set(EG_ENGINE_RANLIB "" CACHE FILEPATH "Optional archive indexer, such as Zig's ranlib wrapper")
if(EG_ENGINE_AR)
    set(CMAKE_AR "${EG_ENGINE_AR}")
endif()
if(EG_ENGINE_RANLIB)
    set(CMAKE_RANLIB "${EG_ENGINE_RANLIB}")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

function(eg_engine_enable_strict_warnings target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4)
    else()
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

if(WIN32 AND MSVC)
    configure_file(resources/EGEngineIcon.rc.in
                   "${CMAKE_CURRENT_BINARY_DIR}/EGEngineIcon.rc" @ONLY)
    function(eg_engine_set_app_icon target_name)
        if(NOT TARGET ${target_name})
            message(FATAL_ERROR "eg_engine_set_app_icon: target '${target_name}' does not exist")
        endif()
        target_sources(${target_name} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/EGEngineIcon.rc")
    endfunction()
endif()

include(FetchContent)

# Jolt Physics: no AVX so the editor runs on older CPUs, and the same MSVC runtime as the rest.
foreach(jolt_option USE_STATIC_MSVC_RUNTIME_LIBRARY OVERRIDE_CXX_FLAGS INTERPROCEDURAL_OPTIMIZATION
        ENABLE_ALL_WARNINGS DEBUG_RENDERER_IN_DEBUG_AND_RELEASE PROFILER_IN_DEBUG_AND_RELEASE
        USE_AVX USE_AVX2 USE_AVX512 USE_LZCNT USE_TZCNT USE_F16C USE_FMADD
        # GPU compute backends, install rules and extras the editor does not use.
        JPH_USE_DX12 JPH_USE_VK JPH_USE_MTL JPH_USE_CPU_COMPUTE ENABLE_INSTALL
        FLOATING_POINT_EXCEPTIONS_ENABLED GENERATE_DEBUG_SYMBOLS)
    set(${jolt_option} OFF CACHE BOOL "" FORCE)
endforeach()
FetchContent_Declare(
    JoltPhysics
    GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
    GIT_TAG v5.6.0
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR Build
)
FetchContent_MakeAvailable(JoltPhysics)

add_library(eg_engine_core
    src/engine/PhysicsWorld.cpp
    src/engine/Scene.cpp
    src/engine/SceneSerializer.cpp
    src/engine/MeshGeometry.cpp
    src/engine/ImageData.cpp
    src/engine/ModelImporter.cpp
)
target_include_directories(eg_engine_core PUBLIC include)
target_link_libraries(eg_engine_core PRIVATE Jolt)
eg_engine_enable_strict_warnings(eg_engine_core)

add_library(eg_renderer_interface INTERFACE)
target_include_directories(eg_renderer_interface INTERFACE include)
target_link_libraries(eg_renderer_interface INTERFACE eg_engine_core)

# Optional embedded Python for ar-language scripts (see cmake/EGScripting.cmake).
include(cmake/EGScripting.cmake)

# Python installs on Windows (and the GitHub Actions runners) ship only the Release import
# library (python3xx.lib); there is no python3xx_d.lib. FindPython3 declares Python3::Python as a
# SHARED IMPORTED target, so the multi-config Visual Studio generator fails its Generate step with
# "IMPORTED_IMPLIB not set for imported target Python3::Python configuration Debug/MinSizeRel/
# RelWithDebInfo". Fix: every configuration that lacks its own library uses the Release one.
function(eg_engine_fix_imported_python_configs)
    set(py_configs RELEASE DEBUG MINSIZEREL RELWITHDEBINFO)
    foreach(py_target IN ITEMS Python3::Python Python3::Module Python3::SABIModule)
        if(NOT TARGET ${py_target})
            continue()
        endif()
        get_target_property(py_type ${py_target} TYPE)
        if(py_type STREQUAL "INTERFACE_LIBRARY")
            continue()
        endif()

        # Find a usable import library / runtime library to reuse for every configuration.
        set(py_implib "")
        set(py_loc "")
        foreach(py_config IN ITEMS RELEASE "" RELWITHDEBINFO MINSIZEREL DEBUG)
            if(py_config STREQUAL "")
                set(py_suffix "")
            else()
                set(py_suffix "_${py_config}")
            endif()
            if(NOT py_implib)
                get_target_property(py_value ${py_target} IMPORTED_IMPLIB${py_suffix})
                if(py_value)
                    set(py_implib "${py_value}")
                endif()
            endif()
            if(NOT py_loc)
                get_target_property(py_value ${py_target} IMPORTED_LOCATION${py_suffix})
                if(py_value)
                    set(py_loc "${py_value}")
                endif()
            endif()
        endforeach()
        if(NOT py_implib AND Python3_LIBRARY_RELEASE)
            set(py_implib "${Python3_LIBRARY_RELEASE}")
        endif()
        if(NOT py_implib AND Python3_LIBRARY)
            set(py_implib "${Python3_LIBRARY}")
        endif()
        if(NOT py_loc AND Python3_RUNTIME_LIBRARY_RELEASE)
            set(py_loc "${Python3_RUNTIME_LIBRARY_RELEASE}")
        endif()
        if(NOT py_implib)
            message(WARNING "${py_target}: no Python import library found; cannot repair its configurations.")
            continue()
        endif()

        get_target_property(py_known_configs ${py_target} IMPORTED_CONFIGURATIONS)
        foreach(py_config IN LISTS py_configs)
            get_target_property(py_implib_cfg ${py_target} IMPORTED_IMPLIB_${py_config})
            if(NOT py_implib_cfg)
                set_property(TARGET ${py_target} PROPERTY IMPORTED_IMPLIB_${py_config} "${py_implib}")
            endif()
            if(py_loc)
                get_target_property(py_loc_cfg ${py_target} IMPORTED_LOCATION_${py_config})
                if(NOT py_loc_cfg)
                    set_property(TARGET ${py_target} PROPERTY IMPORTED_LOCATION_${py_config} "${py_loc}")
                endif()
            endif()
            if(py_known_configs AND NOT "${py_config}" IN_LIST py_known_configs)
                set_property(TARGET ${py_target} APPEND PROPERTY IMPORTED_CONFIGURATIONS ${py_config})
            endif()
        endforeach()
        get_target_property(py_implib_generic ${py_target} IMPORTED_IMPLIB)
        if(NOT py_implib_generic)
            set_property(TARGET ${py_target} PROPERTY IMPORTED_IMPLIB "${py_implib}")
        endif()
    endforeach()
endfunction()
eg_engine_fix_imported_python_configs()

if(BUILD_TESTING)
    add_executable(eg_engine_smoke_tests
        tests/SceneSmokeTests.cpp
        src/editor/EditorCamera.cpp
        src/editor/EditorHistory.cpp
        src/editor/SceneViewportRenderer.cpp
    )
    target_link_libraries(eg_engine_smoke_tests PRIVATE eg_engine_core eg_renderer_interface)
    target_include_directories(eg_engine_smoke_tests PRIVATE include)
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/assets" EG_ENGINE_TEST_ASSET_DIR)
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/tests" EG_ENGINE_TEST_DATA_DIR)
    target_compile_definitions(eg_engine_smoke_tests PRIVATE
        EG_ENGINE_TEST_ASSET_DIR="${EG_ENGINE_TEST_ASSET_DIR}"
        EG_ENGINE_TEST_DATA_DIR="${EG_ENGINE_TEST_DATA_DIR}")
    eg_engine_enable_strict_warnings(eg_engine_smoke_tests)
    add_test(NAME eg_engine_smoke_tests COMMAND eg_engine_smoke_tests)
endif()

include(FetchContent)

FetchContent_Declare(
    stb_image_source
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG 6b5799bae8a1fe3792691ef4b72ae26434c3e799
    GIT_SHALLOW FALSE
)
FetchContent_GetProperties(stb_image_source)
if(NOT stb_image_source_POPULATED)
    FetchContent_Populate(stb_image_source)
endif()
target_include_directories(eg_engine_core PRIVATE "${stb_image_source_SOURCE_DIR}")

FetchContent_Declare(
    ufbx
    GIT_REPOSITORY https://github.com/ufbx/ufbx.git
    GIT_TAG 11d3539f95bd65216549f2a961fb3f087c6df800
    GIT_SHALLOW FALSE
)
FetchContent_GetProperties(ufbx)
if(NOT ufbx_POPULATED)
    FetchContent_Populate(ufbx)
endif()
add_library(ufbx STATIC ${ufbx_SOURCE_DIR}/ufbx.c)
target_include_directories(ufbx PUBLIC ${ufbx_SOURCE_DIR})
target_link_libraries(eg_engine_core PRIVATE ufbx)

set(DILIGENT_BUILD_TOOLS ON CACHE BOOL "Build DiligentTools for the editor integration" FORCE)
set(DILIGENT_BUILD_FX OFF CACHE BOOL "Do not build unused DiligentFX" FORCE)
set(DILIGENT_BUILD_SAMPLES OFF CACHE BOOL "Do not build Diligent samples" FORCE)
set(DILIGENT_BUILD_TESTS OFF CACHE BOOL "Do not build Diligent tests" FORCE)
set(DILIGENT_NO_DIRECT3D11 OFF CACHE BOOL "Build the Diligent D3D11 backend" FORCE)
set(DILIGENT_NO_DIRECT3D12 OFF CACHE BOOL "Build the Diligent D3D12 backend" FORCE)
set(DILIGENT_NO_OPENGL ON CACHE BOOL "Do not build the unused OpenGL backend" FORCE)
set(DILIGENT_NO_VULKAN ON CACHE BOOL "Do not build the unused Vulkan backend" FORCE)
set(DILIGENT_NO_WEBGPU ON CACHE BOOL "Do not build the unused WebGPU backend" FORCE)
set(DILIGENT_NO_ARCHIVER ON CACHE BOOL "Do not build the unused Diligent archiver" FORCE)
set(DILIGENT_NO_RENDER_STATE_PACKAGER ON CACHE BOOL "Do not build the unused render-state packager" FORCE)
set(DILIGENT_INSTALL_CORE OFF CACHE BOOL "Do not install fetched DiligentCore" FORCE)
set(DILIGENT_INSTALL_TOOLS OFF CACHE BOOL "Do not install fetched DiligentTools" FORCE)
FetchContent_Declare(
    DiligentEngine
    GIT_REPOSITORY https://github.com/DiligentGraphics/DiligentEngine.git
    GIT_TAG 5301bfd3bb36fe231fee31ae2a28a4e5175a7551
    GIT_SUBMODULES_RECURSE TRUE
    GIT_SHALLOW FALSE
)

# Diligent's default Release flags enable AVX2, which is unavailable on some supported x64 CPUs.
# Keep its normal /O2 optimization while building the renderer for the baseline x64 instruction set.
set(DILIGENT_MSVC_RELEASE_COMPILE_OPTIONS "" CACHE STRING
    "Additional Diligent MSVC Release options (AVX2 is disabled for CPU compatibility)" FORCE)

FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.8
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR cmake-unused
)
FetchContent_MakeAvailable(imgui)

FetchContent_Declare(
    directxmath
    GIT_REPOSITORY https://github.com/microsoft/DirectXMath.git
    GIT_TAG oct2024
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(directxmath)
if(BUILD_TESTING)
    target_link_libraries(eg_engine_smoke_tests PRIVATE DirectXMath)
endif()

FetchContent_Declare(
    imguizmo
    GIT_REPOSITORY https://github.com/CedricGuillemet/ImGuizmo.git
    GIT_TAG 1.10
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(imguizmo)

target_link_libraries(imguizmo PUBLIC eg_imgui)

add_library(eg_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
)
target_include_directories(eg_imgui PUBLIC ${imgui_SOURCE_DIR})
# DiligentTools v2.5.6 expects ImTextureID to be a pointer type.
target_compile_definitions(eg_imgui PUBLIC ImTextureID=void*)
add_library(imgui ALIAS eg_imgui)
if(BUILD_TESTING)
    # SceneViewportRenderer.cpp (used by smoke tests) needs ImGui/ImGuizmo.
    target_link_libraries(eg_engine_smoke_tests PRIVATE eg_imgui imguizmo)
endif()
FetchContent_MakeAvailable(DiligentEngine)

add_library(eg_editor_panels STATIC
    src/editor/EditorCamera.cpp
    src/editor/EditorHistory.cpp
    src/editor/EditorPanels.cpp
    src/editor/ModelCache.cpp
    src/editor/ModelImportDialog.cpp
    src/editor/SceneViewportRenderer.cpp
)
target_include_directories(eg_editor_panels PUBLIC include)
target_link_libraries(eg_editor_panels PUBLIC eg_engine_core eg_scripting eg_imgui imguizmo DirectXMath)
eg_engine_enable_strict_warnings(eg_editor_panels)

add_library(eg_diligent_renderer STATIC src/render/DiligentRenderer.cpp)
target_include_directories(eg_diligent_renderer
    PUBLIC include
    PRIVATE
        ${DiligentEngine_SOURCE_DIR}/DiligentCore/Platforms/Win32/interface
        ${DiligentEngine_SOURCE_DIR}/DiligentCore/Common/interface
)
target_link_libraries(eg_diligent_renderer
    PUBLIC eg_renderer_interface
    PRIVATE
        Diligent-GraphicsEngineD3D11-static
        Diligent-GraphicsEngineD3D12-static
        Diligent-Imgui
        DirectXMath
)
eg_engine_enable_strict_warnings(eg_diligent_renderer)

add_executable(eg_engine_editor WIN32
    src/editor/WinMain.cpp
    src/editor/NativeFileDialog_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
)
target_include_directories(eg_engine_editor PRIVATE ${imgui_SOURCE_DIR})
target_link_libraries(eg_engine_editor PRIVATE
    eg_editor_panels
    eg_diligent_renderer
    imm32
    ole32
    shell32
)
target_compile_definitions(eg_diligent_renderer PRIVATE ImTextureID=void*)
target_compile_definitions(eg_engine_editor PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
eg_engine_enable_strict_warnings(eg_engine_editor)
set_target_properties(eg_engine_editor PROPERTIES OUTPUT_NAME "EGEngine")
if(COMMAND eg_install_scripting)
    eg_install_scripting(eg_engine_editor)
endif()
file(GLOB EG_ENGINE_SHADER_FILES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/shaders/*")
add_custom_command(TARGET eg_engine_editor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eg_engine_editor>/assets/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/shaders"
        "$<TARGET_FILE_DIR:eg_engine_editor>/assets/shaders"
    VERBATIM
)
if(NOT MSVC)
    target_link_options(eg_engine_editor PRIVATE -municode)
endif()

if(MSVC)
    eg_engine_set_app_icon(eg_engine_editor)
endif()


foreach(required_target IN ITEMS
    Diligent-GraphicsEngineD3D11-static
    Diligent-GraphicsEngineD3D12-static
    Diligent-Imgui
    eg_diligent_renderer
)
    if(NOT TARGET ${required_target})
        message(FATAL_ERROR "Required Diligent renderer target '${required_target}' is missing.")
    endif()
endforeach()

get_target_property(renderer_links eg_diligent_renderer LINK_LIBRARIES)
foreach(required_link IN ITEMS
    Diligent-GraphicsEngineD3D11-static
    Diligent-GraphicsEngineD3D12-static
    Diligent-Imgui
)
    if(NOT required_link IN_LIST renderer_links)
        message(FATAL_ERROR "The Diligent renderer is missing required link '${required_link}'.")
    endif()
endforeach()

get_target_property(editor_links eg_engine_editor LINK_LIBRARIES)
if(NOT "eg_diligent_renderer" IN_LIST editor_links)
    message(FATAL_ERROR "The Windows editor must link the sole Diligent renderer.")
endif()

if(BUILD_TESTING)
    add_executable(eg_engine_renderer_guard_tests tests/RendererGuardTests.cpp)
    target_include_directories(eg_engine_renderer_guard_tests PRIVATE include)
    eg_engine_enable_strict_warnings(eg_engine_renderer_guard_tests)
    add_test(NAME eg_engine_renderer_guard_tests COMMAND eg_engine_renderer_guard_tests)
endif()

if(NOT EG_ENGINE_SHADER_FILES)
    message(FATAL_ERROR "No runtime shader sources were found under assets/shaders.")
endif()
