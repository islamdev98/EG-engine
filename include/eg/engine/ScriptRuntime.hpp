#pragma once

#include <eg/engine/Scene.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace eg {

enum class ScriptLogLevel : std::uint8_t { Info, Warning, Error };

struct ScriptMessage {
    ScriptLogLevel level = ScriptLogLevel::Info;
    std::string text; // UTF-8
};

struct ScriptRuntimeConfig {
    // Folder that contains eg_host.py (and, unless libraryDirectory is set, the ar_lang package).
    std::filesystem::path scriptingDirectory;
    // Parent folder of the ar_lang package. Empty means scriptingDirectory.
    std::filesystem::path libraryDirectory;
    // Bundled Python home (contains Lib/ and DLLs/). Empty uses the Python installation
    // found on this machine, which is what development builds and the tests use.
    std::filesystem::path pythonHome;
    // Longest one script call may run before it is interrupted and its script disabled.
    double callBudgetSeconds = 2.0;
};

// Runs the scripts attached to scene objects while the editor is in Play mode.
// Not thread-safe: use it from the thread that created it. The scene passed to
// Begin and Tick must be the runtime copy, never the scene being edited.
class ScriptRuntime {
public:
    virtual ~ScriptRuntime() = default;

    // Loads every object's script and runs their start hooks. Relative script paths
    // are resolved against baseDirectory (the scene file's folder). A script that fails
    // to load or run is disabled and reported through TakeMessages; the others keep
    // running. Returns false only when the session itself could not start.
    virtual bool Begin(Scene& scene, const std::filesystem::path& baseDirectory) = 0;
    // One fixed step. Call it before the physics step.
    virtual void Tick(Scene& scene, double stepSeconds) = 0;
    // Ends the session and releases every script. Safe to call repeatedly.
    virtual void End() = 0;
    virtual bool IsRunning() const = 0;
    // Messages produced since the last call: script output and errors.
    virtual std::vector<ScriptMessage> TakeMessages() = 0;
};

// True when this build embeds the Python runtime (EG_ENGINE_SCRIPTING).
bool ScriptingCompiledIn();

// Creates a runtime and starts the embedded interpreter on first use. The interpreter
// is process-wide and stays loaded until the process exits. Returns nullptr and fills
// `error` when scripting is unavailable.
std::unique_ptr<ScriptRuntime> CreateScriptRuntime(const ScriptRuntimeConfig& config,
                                                   std::string* error);

} // namespace eg
