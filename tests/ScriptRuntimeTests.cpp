// Tests for the embedded Python script host, using real CPython and the real ar_lang.
// Needs EG_ENGINE_TEST_SCRIPTING_DIR (the scripting/ folder) and EG_ENGINE_TEST_LIBRARY_DIR
// (the folder that contains the ar_lang package).

#include <eg/engine/RuntimeSession.hpp>
#include <eg/engine/Scene.hpp>
#include <eg/engine/ScriptRuntime.hpp>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace {

void Check(const bool condition, const std::string_view message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

bool Near(const float a, const float b, const float tolerance = 1.0e-3F)
{
    return std::abs(a - b) <= tolerance;
}

class TempProject {
public:
    TempProject()
    {
        static int counter = 0;
        m_path = fs::temp_directory_path() /
            ("eg-script-test-" + std::to_string(counter++) + "-" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(m_path);
    }
    ~TempProject()
    {
        std::error_code ignored;
        fs::remove_all(m_path, ignored);
    }
    TempProject(const TempProject&) = delete;
    TempProject& operator=(const TempProject&) = delete;

    const fs::path& Path() const { return m_path; }
    void Write(const std::string& relative, const std::string& text) const
    {
        const fs::path file = m_path / fs::path(relative);
        fs::create_directories(file.parent_path());
        std::ofstream stream(file, std::ios::binary);
        stream << text;
    }

private:
    fs::path m_path;
};

std::unique_ptr<eg::ScriptRuntime> MakeRuntime(const double budgetSeconds = 1.0)
{
    eg::ScriptRuntimeConfig config;
    config.scriptingDirectory = EG_ENGINE_TEST_SCRIPTING_DIR;
    config.libraryDirectory = EG_ENGINE_TEST_LIBRARY_DIR;
    config.callBudgetSeconds = budgetSeconds;
    std::string error;
    auto runtime = eg::CreateScriptRuntime(config, &error);
    Check(runtime != nullptr, "script runtime starts: " + error);
    return runtime;
}

bool HasMessage(const std::vector<eg::ScriptMessage>& messages, const eg::ScriptLogLevel level,
                const std::string_view needle)
{
    for (const eg::ScriptMessage& message : messages) {
        if (message.level == level && message.text.find(needle) != std::string::npos) return true;
    }
    return false;
}

std::uint64_t AddScripted(eg::Scene& scene, const std::string& name, const std::string& script)
{
    eg::SceneObject& object = scene.AddObject(eg::ObjectType::Cube);
    object.name = name;
    object.script = script;
    return object.id;
}

void TestBasicLifecycle()
{
    Check(eg::ScriptingCompiledIn(), "this test binary is built with scripting");
    TempProject project;
    project.Write("move.ar",
        "دالة عند_البدء():\n"
        "    الكائن.الموضع.س = 10\n"
        "\n"
        "دالة عند_التحديث(د):\n"
        "    الكائن.الموضع.ص = الكائن.الموضع.ص + د * 60\n");
    eg::Scene scene;
    const std::uint64_t id = AddScripted(scene, "Mover", "move.ar");
    const std::uint64_t plainId = scene.AddObject(eg::ObjectType::Sphere).id;

    auto runtime = MakeRuntime();
    Check(!runtime->IsRunning(), "runtime is idle before Begin");
    Check(runtime->Begin(scene, project.Path()), "Begin succeeds");
    Check(runtime->IsRunning(), "runtime runs after Begin");
    Check(Near(scene.FindObject(id)->transform.position.x, 10.0F), "start hook ran");
    for (int i = 0; i < 60; ++i) runtime->Tick(scene, 1.0 / 60.0);
    Check(Near(scene.FindObject(id)->transform.position.y, 60.0F, 0.01F),
          "update hook ran 60 fixed steps");
    Check(scene.FindObject(plainId)->transform.position.y == 0.0F,
          "objects without a script are untouched");
    const auto messages = runtime->TakeMessages();
    Check(!HasMessage(messages, eg::ScriptLogLevel::Error, ""), "no errors were reported");
    Check(HasMessage(messages, eg::ScriptLogLevel::Info, "1 script(s) running"),
          "startup summary is reported");
    runtime->End();
    Check(!runtime->IsRunning(), "End stops the session");
    runtime->Tick(scene, 1.0 / 60.0);
    Check(Near(scene.FindObject(id)->transform.position.y, 60.0F, 0.01F),
          "Tick after End does nothing");
    runtime->End(); // idempotent
}

void TestRuntimeSessionKeepsEditSceneIntact()
{
    TempProject project;
    project.Write("spin.ar",
        "دالة عند_التحديث(د):\n"
        "    الكائن.الدوران.ص = الكائن.الدوران.ص + 90 * د\n"
        "    الكائن.اللون = (1, 0, 0)\n");
    eg::Scene edit;
    const std::uint64_t id = AddScripted(edit, "Spinner", "spin.ar");
    const eg::SceneObject before = *edit.FindObject(id);

    eg::RuntimeSession session;
    session.Start(edit);
    auto runtime = MakeRuntime();
    Check(runtime->Begin(*session.RuntimeScene(), project.Path()), "Begin on the runtime copy");
    for (int frame = 0; frame < 60; ++frame) {
        session.Advance(1.0 / 60.0, [&](eg::Scene& scene, double step) { runtime->Tick(scene, step); });
    }
    Check(session.TickCount() > 0, "session ticked");
    const eg::SceneObject* running = session.RuntimeScene()->FindObject(id);
    Check(running->transform.rotation.y > 45.0F && running->material.baseColor.x == 1.0F &&
          running->material.baseColor.y == 0.0F, "the runtime copy was changed by the script");
    runtime->End();
    session.Stop();
    const eg::SceneObject* after = edit.FindObject(id);
    Check(after->transform.rotation.y == before.transform.rotation.y &&
          after->material.baseColor == before.material.baseColor,
          "Stop leaves the edited scene exactly as it was");
}

void TestBundledExamples()
{
    const fs::path examples = fs::path(EG_ENGINE_TEST_EXAMPLES_DIR);
    for (const char* name : {"spin.ar", "bounce.ar"}) {
        eg::Scene scene;
        const std::uint64_t id = AddScripted(scene, "Cube", name);
        scene.FindObject(id)->transform.position = {0.0F, 1.0F, 0.0F};
        auto runtime = MakeRuntime();
        Check(runtime->Begin(scene, examples), std::string("example begins: ") + name);
        for (int i = 0; i < 120; ++i) runtime->Tick(scene, 1.0 / 60.0);
        const auto messages = runtime->TakeMessages();
        Check(!HasMessage(messages, eg::ScriptLogLevel::Error, ""),
              std::string("example runs without errors: ") + name);
        const eg::SceneObject* object = scene.FindObject(id);
        const bool moved = object->transform.rotation.y > 1.0F || object->transform.position.y != 1.0F;
        Check(moved, std::string("example changed its object: ") + name);
    }
}

void TestFailureIsolation()
{
    TempProject project;
    project.Write("bad.ar", "دالة عند_التحديث(د):\n    س = 1 / 0\n");
    project.Write("good.ar", "دالة عند_التحديث(د):\n    الكائن.الموضع.س = الكائن.الموضع.س + 1\n");
    project.Write("syntax.ar", "اذا :\n");
    eg::Scene scene;
    AddScripted(scene, "Bad", "bad.ar");
    const std::uint64_t good = AddScripted(scene, "Good", "good.ar");
    AddScripted(scene, "Syntax", "syntax.ar");
    AddScripted(scene, "Missing", "missing.ar");
    auto runtime = MakeRuntime();
    Check(runtime->Begin(scene, project.Path()), "Begin tolerates broken scripts");
    for (int i = 0; i < 5; ++i) runtime->Tick(scene, 0.1);
    Check(Near(scene.FindObject(good)->transform.position.x, 5.0F),
          "healthy scripts keep running next to failing ones");
    const auto messages = runtime->TakeMessages();
    Check(HasMessage(messages, eg::ScriptLogLevel::Error, "bad.ar] on_update failed"),
          "runtime error is reported with the script name");
    Check(HasMessage(messages, eg::ScriptLogLevel::Error, "syntax.ar] load failed"),
          "syntax error is reported");
    Check(HasMessage(messages, eg::ScriptLogLevel::Error, "missing.ar] load failed"),
          "missing file is reported");
    int failures = 0;
    for (const auto& message : messages) {
        if (message.text.find("bad.ar] on_update failed") != std::string::npos) ++failures;
    }
    Check(failures == 1, "a failing script is reported once, then disabled");
}

void TestPathSafetyAtRuntime()
{
    TempProject outside;
    outside.Write("secret.ar", "الكائن.الموضع.س = 123\n");
    TempProject project;
    project.Write("ok.ar", "الكائن.الموضع.ص = 7\n");
    eg::Scene scene;
    const std::uint64_t escaping = AddScripted(scene, "Escape", "../" + outside.Path().filename().string() + "/secret.ar");
    const std::uint64_t absolute = AddScripted(scene, "Absolute", (outside.Path() / "secret.ar").generic_string());
    const std::uint64_t fine = AddScripted(scene, "Fine", "ok.ar");
    bool linked = false;
    {
        std::error_code ec;
        fs::create_directory_symlink(outside.Path(), project.Path() / "link", ec);
        linked = !ec;
    }
    std::uint64_t viaLink = 0;
    if (linked) viaLink = AddScripted(scene, "Link", "link/secret.ar");

    auto runtime = MakeRuntime();
    Check(runtime->Begin(scene, project.Path()), "Begin skips unsafe paths");
    const auto messages = runtime->TakeMessages();
    Check(scene.FindObject(escaping)->transform.position.x == 0.0F,
          "a script outside the project folder is never run (..)");
    Check(scene.FindObject(absolute)->transform.position.x == 0.0F,
          "an absolute script path is never run");
    if (linked) {
        Check(scene.FindObject(viaLink)->transform.position.x == 0.0F,
              "a symlink that leaves the project folder is never run");
        Check(HasMessage(messages, eg::ScriptLogLevel::Error, "outside the project folder"),
              "escaping paths are reported");
    }
    Check(Near(scene.FindObject(fine)->transform.position.y, 7.0F), "safe scripts still run");
    Check(HasMessage(messages, eg::ScriptLogLevel::Error, "invalid script path"),
          "invalid paths are reported");
}

void TestRunawayScriptIsInterrupted()
{
    TempProject project;
    project.Write("loop.ar",
        "دالة عند_التحديث(د):\n"
        "    حاول:\n"
        "        ك = 0\n"
        "        بينما صحيح:\n"
        "            ك = ك + 1\n"
        "    امسك:\n"
        "        الكائن.الموضع.س = 99\n");
    project.Write("good.ar", "دالة عند_التحديث(د):\n    الكائن.الموضع.ص = الكائن.الموضع.ص + 1\n");
    eg::Scene scene;
    const std::uint64_t looping = AddScripted(scene, "Loop", "loop.ar");
    const std::uint64_t good = AddScripted(scene, "Good", "good.ar");
    auto runtime = MakeRuntime(0.3);
    Check(runtime->Begin(scene, project.Path()), "Begin with an endless script");

    const auto started = std::chrono::steady_clock::now();
    runtime->Tick(scene, 1.0 / 60.0);
    const double seconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - started).count();
    Check(seconds < 5.0, "the endless script was interrupted instead of hanging");
    Check(scene.FindObject(looping)->transform.position.x == 0.0F,
          "the script's own try/except cannot swallow the interrupt");
    Check(Near(scene.FindObject(good)->transform.position.y, 1.0F),
          "other scripts still ran in the same step");
    runtime->Tick(scene, 1.0 / 60.0);
    Check(Near(scene.FindObject(good)->transform.position.y, 2.0F),
          "the interrupted script stays disabled, the rest continue");
    const auto messages = runtime->TakeMessages();
    Check(HasMessage(messages, eg::ScriptLogLevel::Error, "time limit"),
          "the interrupt is reported as a time-limit error");
    runtime->End();

    // The interpreter must be healthy afterwards: a fresh session works.
    eg::Scene second;
    const std::uint64_t again = AddScripted(second, "Again", "good.ar");
    Check(runtime->Begin(second, project.Path()), "a new session starts after a timeout");
    runtime->Tick(second, 1.0 / 60.0);
    Check(Near(second.FindObject(again)->transform.position.y, 1.0F),
          "no stale interrupt leaks into the next session");
}

void TestSceneChangesDuringPlay()
{
    TempProject project;
    project.Write("watch.ar",
        "دالة عند_التحديث(د):\n"
        "    هدف = ابحث(\"Target\")\n"
        "    اذا هدف == لاشيء:\n"
        "        الكائن.الحجم = (3, 3, 3)\n"
        "    وإلا:\n"
        "        الكائن.الموضع = هدف.الموضع\n");
    eg::Scene scene;
    const std::uint64_t watcher = AddScripted(scene, "Watcher", "watch.ar");
    const std::uint64_t target = scene.AddObject(eg::ObjectType::Sphere).id;
    scene.FindObject(target)->name = "Target";
    scene.FindObject(target)->transform.position = {4.0F, 5.0F, 6.0F};
    auto runtime = MakeRuntime();
    Check(runtime->Begin(scene, project.Path()), "Begin watcher");
    runtime->Tick(scene, 0.1);
    const eg::SceneObject* w = scene.FindObject(watcher);
    Check(w != nullptr && w->transform.position == eg::Vec3({4.0F, 5.0F, 6.0F}),
          "script reads another object by name");
    scene.RemoveObject(target);
    runtime->Tick(scene, 0.1);
    Check(scene.FindObject(watcher)->transform.scale == eg::Vec3({3.0F, 3.0F, 3.0F}),
          "a removed object is simply not found");

    // A script holding a handle to an object that is later removed gets an error, not a crash.
    project.Write("hold.ar",
        "دانا = [لاشيء]\n"
        "دالة عند_البدء():\n"
        "    دانا[0] = ابحث(\"Victim\")\n"
        "دالة عند_التحديث(د):\n"
        "    دانا[0].الموضع.س = 1\n");
    eg::Scene second;
    AddScripted(second, "Holder", "hold.ar");
    const std::uint64_t victim = second.AddObject(eg::ObjectType::Cube).id;
    second.FindObject(victim)->name = "Victim";
    Check(runtime->Begin(second, project.Path()), "Begin holder");
    second.RemoveObject(victim);
    runtime->Tick(second, 0.1);
    Check(HasMessage(runtime->TakeMessages(), eg::ScriptLogLevel::Error, "no longer exists"),
          "using a removed object raises a script error");
}

void TestValuesAreValidated()
{
    TempProject project;
    project.Write("inf.ar", "دالة عند_البدء():\n    الكائن.الموضع.س = 1e999\n");
    project.Write("big.ar", "دالة عند_البدء():\n    الكائن.الحجم.ص = 1e7\n");
    project.Write("color.ar", "دالة عند_البدء():\n    الكائن.اللون = (5, -2, 0.25)\n");
    eg::Scene scene;
    const std::uint64_t inf = AddScripted(scene, "Inf", "inf.ar");
    const std::uint64_t big = AddScripted(scene, "Big", "big.ar");
    const std::uint64_t color = AddScripted(scene, "Color", "color.ar");
    auto runtime = MakeRuntime();
    Check(runtime->Begin(scene, project.Path()), "Begin value scripts");
    Check(std::isfinite(scene.FindObject(inf)->transform.position.x) &&
          scene.FindObject(inf)->transform.position.x == 0.0F, "infinite values are rejected");
    Check(scene.FindObject(big)->transform.scale.y == 1.0F, "huge values are rejected");
    const eg::Vec3 c = scene.FindObject(color)->material.baseColor;
    Check(c.x == 1.0F && c.y == 0.0F && c.z == 0.25F, "colours are clamped to 0..1");
    Check(HasMessage(runtime->TakeMessages(), eg::ScriptLogLevel::Error, "finite"),
          "rejected values are reported");
}

void TestModelColorTargetsSlots()
{
    TempProject project;
    project.Write("tint.ar", "دالة عند_البدء():\n    الكائن.اللون = (0, 1, 0)\n");
    eg::Scene scene;
    const std::uint64_t id = AddScripted(scene, "Model", "tint.ar");
    eg::SceneObject* model = scene.FindObject(id);
    model->type = eg::ObjectType::Model;
    model->materialSlots.assign(2, eg::Material{});
    auto runtime = MakeRuntime();
    Check(runtime->Begin(scene, project.Path()), "Begin tint");
    model = scene.FindObject(id);
    Check(model->materialSlots[0].baseColor == eg::Vec3({0.0F, 1.0F, 0.0F}) &&
          model->materialSlots[1].baseColor == eg::Vec3({0.0F, 1.0F, 0.0F}),
          "colour changes every material slot of a model");
}

void TestOutputIsBounded()
{
    TempProject project;
    project.Write("spam.ar",
        "دالة عند_التحديث(د):\n"
        "    لكل ع في كرر(500):\n"
        "        اطبع(\"line\", ع)\n");
    eg::Scene scene;
    AddScripted(scene, "Spam", "spam.ar");
    auto runtime = MakeRuntime();
    Check(runtime->Begin(scene, project.Path()), "Begin spam");
    for (int i = 0; i < 20; ++i) runtime->Tick(scene, 0.01);
    const auto messages = runtime->TakeMessages();
    Check(messages.size() <= 1001, "pending output is capped");
    Check(HasMessage(messages, eg::ScriptLogLevel::Warning, "older lines were dropped"),
          "dropping output is announced");
    Check(runtime->TakeMessages().empty(), "TakeMessages empties the queue");
}

void TestRestartAndReuse()
{
    TempProject project;
    project.Write("count.ar",
        "عداد = [0]\n"
        "دالة عند_التحديث(د):\n"
        "    عداد[0] = عداد[0] + 1\n"
        "    الكائن.الموضع.س = عداد[0]\n");
    auto runtime = MakeRuntime();
    for (int run = 0; run < 3; ++run) {
        eg::Scene scene;
        const std::uint64_t id = AddScripted(scene, "Counter", "count.ar");
        Check(runtime->Begin(scene, project.Path()), "restart Begin");
        runtime->Tick(scene, 0.1);
        runtime->Tick(scene, 0.1);
        Check(Near(scene.FindObject(id)->transform.position.x, 2.0F),
              "script state starts fresh on every Play");
        if (run == 1) continue; // Begin again without End must also work
        runtime->End();
    }
    auto second = MakeRuntime();
    eg::Scene scene;
    const std::uint64_t id = AddScripted(scene, "Counter", "count.ar");
    Check(second->Begin(scene, project.Path()), "a second runtime object works");
    second->Tick(scene, 0.1);
    Check(Near(scene.FindObject(id)->transform.position.x, 1.0F), "runtimes do not share state");
}

void TestMissingHostIsReported()
{
    eg::ScriptRuntimeConfig config;
    config.scriptingDirectory = fs::temp_directory_path() / "eg-no-such-scripting-dir";
    config.libraryDirectory = config.scriptingDirectory;
    std::string error;
    // eg_host may already be importable through an earlier runtime in this process, so only
    // assert the failure path when the import genuinely fails.
    auto runtime = eg::CreateScriptRuntime(config, &error);
    if (runtime == nullptr) Check(error.find("eg_host") != std::string::npos,
                                  "a missing scripting folder is explained: " + error);
}

} // namespace

int main()
{
    TestBasicLifecycle();
    TestRuntimeSessionKeepsEditSceneIntact();
    TestBundledExamples();
    TestFailureIsolation();
    TestPathSafetyAtRuntime();
    TestSceneChangesDuringPlay();
    TestValuesAreValidated();
    TestModelColorTargetsSlots();
    TestOutputIsBounded();
    TestRestartAndReuse();
    TestRunawayScriptIsInterrupted();
    TestMissingHostIsReported();
    std::cout << "script runtime tests OK\n";
    return 0;
}
