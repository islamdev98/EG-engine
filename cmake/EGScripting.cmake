# Optional embedded-Python scripting (ar-language scripts). Included from the top-level
# CMakeLists.txt after eg_engine_core exists; also used standalone by the Linux checks.
#
#   EG_ENGINE_SCRIPTING  AUTO (default) | ON | OFF
#     AUTO  turns scripting on for MSVC builds when Python 3.11+ (with development files) is found.
#           The Zig/Ninja helper build is a MinGW-style ABI that cannot link python3xx.lib, so it
#           needs an explicit ON.
#     ON    requires Python and fails configure without it.
#     OFF   builds the editor with a stub; scripts attached to objects simply do not run.
#   EG_ENGINE_BUNDLE_PYTHON  copy the Python runtime next to the editor (for the CI artifact).

set(EG_ENGINE_SCRIPTING "AUTO" CACHE STRING "Embed Python to run .ar scripts: AUTO, ON or OFF")
set_property(CACHE EG_ENGINE_SCRIPTING PROPERTY STRINGS AUTO ON OFF)
option(EG_ENGINE_BUNDLE_PYTHON "Copy the Python runtime next to EGEngine.exe" OFF)

set(EG_ENGINE_SCRIPTING_ENABLED OFF)
set(_eg_scripting_wanted OFF)
if(EG_ENGINE_SCRIPTING STREQUAL "ON")
    set(_eg_scripting_wanted ON)
elseif(EG_ENGINE_SCRIPTING STREQUAL "AUTO" AND MSVC)
    set(_eg_scripting_wanted ON)
elseif(NOT EG_ENGINE_SCRIPTING MATCHES "^(AUTO|OFF)$")
    message(FATAL_ERROR "EG_ENGINE_SCRIPTING must be AUTO, ON or OFF (got '${EG_ENGINE_SCRIPTING}').")
endif()

if(_eg_scripting_wanted)
    if(EG_ENGINE_SCRIPTING STREQUAL "ON")
        find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter Development.Embed)
    else()
        find_package(Python3 3.11 QUIET COMPONENTS Interpreter Development.Embed)
    endif()
    if(Python3_FOUND AND TARGET Python3::Python)
        set(EG_ENGINE_SCRIPTING_ENABLED ON)
    else()
        message(STATUS "EG Engine scripting: Python 3.11+ development files not found; scripting is disabled.")
    endif()
endif()

add_library(eg_scripting STATIC)
target_include_directories(eg_scripting PUBLIC include)
target_link_libraries(eg_scripting PUBLIC eg_engine_core)
eg_engine_enable_strict_warnings(eg_scripting)

if(NOT EG_ENGINE_SCRIPTING_ENABLED)
    message(STATUS "EG Engine scripting: disabled (scripts attached to objects will not run).")
    target_sources(eg_scripting PRIVATE src/scripting/ScriptRuntimeNull.cpp)
    return()
endif()

execute_process(
    COMMAND "${Python3_EXECUTABLE}" -c "import sys; print(sys.base_prefix)"
    OUTPUT_VARIABLE EG_PYTHON_HOME
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _eg_python_home_result)
if(NOT _eg_python_home_result EQUAL 0 OR EG_PYTHON_HOME STREQUAL "")
    message(FATAL_ERROR "Could not query the Python installation prefix from ${Python3_EXECUTABLE}.")
endif()
file(TO_CMAKE_PATH "${EG_PYTHON_HOME}" EG_PYTHON_HOME)
message(STATUS "EG Engine scripting: enabled with Python ${Python3_VERSION} at ${EG_PYTHON_HOME}")

target_sources(eg_scripting PRIVATE src/scripting/PythonScriptRuntime.cpp)
target_link_libraries(eg_scripting PUBLIC Python3::Python)
# Development builds use the interpreter that was found; a bundled runtime overrides it at run time.
target_compile_definitions(eg_scripting PRIVATE EG_ENGINE_PYTHON_HOME="${EG_PYTHON_HOME}")
if(MSVC)
    # Only the release import library is normally installed; use it for Debug too (see
    # PythonScriptRuntime.cpp, which hides _DEBUG while including Python.h).
    set_target_properties(Python3::Python PROPERTIES MAP_IMPORTED_CONFIG_DEBUG "Release")
endif()

set(EG_ENGINE_SCRIPTING_DIR "${CMAKE_CURRENT_SOURCE_DIR}/scripting")
set(EG_ENGINE_AR_LANG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party")

if(BUILD_TESTING)
    add_executable(eg_engine_script_tests tests/ScriptRuntimeTests.cpp)
    target_link_libraries(eg_engine_script_tests PRIVATE eg_scripting)
    target_compile_definitions(eg_engine_script_tests PRIVATE
        EG_ENGINE_TEST_SCRIPTING_DIR="${EG_ENGINE_SCRIPTING_DIR}"
        EG_ENGINE_TEST_LIBRARY_DIR="${EG_ENGINE_AR_LANG_DIR}"
        EG_ENGINE_TEST_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/scripts")
    eg_engine_enable_strict_warnings(eg_engine_script_tests)
    add_test(NAME eg_engine_script_tests COMMAND eg_engine_script_tests)

    add_test(NAME eg_engine_script_host_python_tests
        COMMAND "${Python3_EXECUTABLE}" -I -m unittest discover -s tests/scripting
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()

# eg_install_scripting(<target>): copy the script host, ar_lang and (optionally) Python next to
# the executable so the editor finds them via the paths WinMain.cpp sets up.
function(eg_install_scripting target)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${EG_ENGINE_SCRIPTING_DIR}" "$<TARGET_FILE_DIR:${target}>/scripting"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${EG_ENGINE_AR_LANG_DIR}/ar_lang" "$<TARGET_FILE_DIR:${target}>/scripting/ar_lang"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/scripts" "$<TARGET_FILE_DIR:${target}>/examples/scripts"
        VERBATIM)
    if(WIN32 AND EG_ENGINE_BUNDLE_PYTHON)
        set(_dll "python${Python3_VERSION_MAJOR}${Python3_VERSION_MINOR}.dll")
        find_file(EG_PYTHON_DLL "${_dll}" HINTS ${Python3_RUNTIME_LIBRARY_DIRS} "${EG_PYTHON_HOME}"
                  NO_DEFAULT_PATH)
        if(NOT EG_PYTHON_DLL)
            message(FATAL_ERROR "EG_ENGINE_BUNDLE_PYTHON is ON but ${_dll} was not found.")
        endif()
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${EG_PYTHON_DLL}" "$<TARGET_FILE_DIR:${target}>"
            COMMAND ${CMAKE_COMMAND}
                -DPY_HOME=${EG_PYTHON_HOME}
                "-DDEST=$<TARGET_FILE_DIR:${target}>/python"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BundlePython.cmake"
            VERBATIM)
    endif()
endfunction()
