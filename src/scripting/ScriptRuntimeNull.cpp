#include <eg/engine/ScriptRuntime.hpp>

// Compiled instead of PythonScriptRuntime.cpp when scripting is disabled, so the
// editor links either way and can tell the user why scripts will not run.
namespace eg {

bool ScriptingCompiledIn()
{
    return false;
}

std::unique_ptr<ScriptRuntime> CreateScriptRuntime(const ScriptRuntimeConfig&, std::string* error)
{
    if (error != nullptr)
        *error = "This build of EG Engine was compiled without scripting support "
                 "(configure with -DEG_ENGINE_SCRIPTING=ON and a Python 3.11+ development install).";
    return nullptr;
}

} // namespace eg
