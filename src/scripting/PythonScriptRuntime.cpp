// Embedded CPython host for ar-language scripts. See scripting/eg_host.py for the script side.
//
// Threading model: one interpreter per process, created on first use and kept until exit.
// The creating thread releases the GIL afterwards and re-takes it (PyGILState) for every call,
// so a watchdog thread can interrupt a runaway script. All scene access happens on the thread
// that calls Begin/Tick/End, with the GIL held, through the `_eg` built-in module below.

// Python.h must come first (it defines feature macros). On MSVC Debug builds it would otherwise
// request python3x_d.lib, which standard installs do not ship, so _DEBUG is hidden around it.
// <yvals.h> is included first so the STL fixes _ITERATOR_DEBUG_LEVEL while _DEBUG is still
// defined; otherwise this file would use iterator level 0 and fail to link with the rest of
// the Debug build (LNK2038). pybind11 uses the same workaround.
#define PY_SSIZE_T_CLEAN
#ifndef NOMINMAX
#define NOMINMAX // Python's headers can pull in windows.h on Windows
#endif
#if defined(_MSC_VER) && defined(_DEBUG)
#include <yvals.h>
#include <crtdefs.h>
#pragma push_macro("_DEBUG")
#undef _DEBUG
#include <Python.h>
#pragma pop_macro("_DEBUG")
#else
#include <Python.h>
#endif

#include <eg/engine/ScriptRuntime.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace eg {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMaxPendingMessages = 1000;
constexpr std::size_t kMaxMessageBytes = 4000;
constexpr double kMaxComponent = 1.0e6; // positions, rotations, scales and colours

std::string ToUtf8(const fs::path& path)
{
    const std::u8string text = path.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

fs::path FromUtf8(const std::string& text)
{
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

// ---------------------------------------------------------------------------
// Owning PyObject pointer
// ---------------------------------------------------------------------------

class PyRef {
public:
    PyRef() = default;
    explicit PyRef(PyObject* owned) : m_object(owned) {}
    PyRef(const PyRef&) = delete;
    PyRef& operator=(const PyRef&) = delete;
    PyRef(PyRef&& other) noexcept : m_object(std::exchange(other.m_object, nullptr)) {}
    PyRef& operator=(PyRef&& other) noexcept
    {
        if (this != &other) {
            Py_XDECREF(m_object);
            m_object = std::exchange(other.m_object, nullptr);
        }
        return *this;
    }
    ~PyRef() { Py_XDECREF(m_object); }

    PyObject* get() const { return m_object; }
    explicit operator bool() const { return m_object != nullptr; }
    PyObject* release() { return std::exchange(m_object, nullptr); }

private:
    PyObject* m_object = nullptr;
};

// Text of the pending Python exception (and clears it).
std::string TakePythonError()
{
    if (PyErr_Occurred() == nullptr) return "unknown Python error";
#if PY_VERSION_HEX >= 0x030C0000
    PyRef exception(PyErr_GetRaisedException());
    PyObject* type = exception ? reinterpret_cast<PyObject*>(Py_TYPE(exception.get())) : nullptr;
    PyObject* value = exception.get();
#else
    PyObject* rawType = nullptr;
    PyObject* rawValue = nullptr;
    PyObject* rawTrace = nullptr;
    PyErr_Fetch(&rawType, &rawValue, &rawTrace);
    PyErr_NormalizeException(&rawType, &rawValue, &rawTrace);
    PyRef typeOwner(rawType);
    PyRef valueOwner(rawValue);
    PyRef traceOwner(rawTrace);
    PyObject* type = rawType;
    PyObject* value = rawValue;
#endif
    std::string text;
    if (type != nullptr) {
        PyRef name(PyObject_GetAttrString(type, "__name__"));
        if (name && PyUnicode_Check(name.get())) {
            if (const char* utf8 = PyUnicode_AsUTF8(name.get())) text = utf8;
        }
        PyErr_Clear();
    }
    if (value != nullptr) {
        PyRef rendered(PyObject_Str(value));
        if (rendered && PyUnicode_Check(rendered.get())) {
            if (const char* utf8 = PyUnicode_AsUTF8(rendered.get())) {
                if (!text.empty()) text += ": ";
                text += utf8;
            }
        }
        PyErr_Clear();
    }
    return text.empty() ? "unknown Python error" : text;
}

// ---------------------------------------------------------------------------
// Active session context (touched only while holding the GIL)
// ---------------------------------------------------------------------------

class PythonScriptRuntime;

struct ActiveContext {
    Scene* scene = nullptr;
    PythonScriptRuntime* owner = nullptr;
};

ActiveContext g_active;
PyObject* g_timeoutType = nullptr; // owned by the `_eg` module

class ActiveScope {
public:
    ActiveScope(Scene* scene, PythonScriptRuntime* owner) : m_previous(g_active)
    {
        g_active = {scene, owner};
    }
    ~ActiveScope() { g_active = m_previous; }
    ActiveScope(const ActiveScope&) = delete;
    ActiveScope& operator=(const ActiveScope&) = delete;

private:
    ActiveContext m_previous;
};

// ---------------------------------------------------------------------------
// Watchdog: interrupts one script call that runs past its budget
// ---------------------------------------------------------------------------

class Watchdog {
public:
    Watchdog() : m_thread([this] { Run(); }) {}
    ~Watchdog()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_quit = true;
        }
        m_wake.notify_all();
        if (m_thread.joinable()) m_thread.join();
    }
    Watchdog(const Watchdog&) = delete;
    Watchdog& operator=(const Watchdog&) = delete;

    // Called with the GIL held, on the thread that will run the script.
    void Arm(const double seconds)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_target = PyThread_get_thread_ident();
            m_deadline = std::chrono::steady_clock::now() +
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<double>(seconds));
            m_armed = true;
            ++m_generation;
        }
        m_wake.notify_all();
    }

    // Called with the GIL held, so a watchdog that already took the GIL has finished.
    void Disarm()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_armed = false;
    }

    void SetBudget(const double seconds)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_budgetSeconds = seconds;
    }
    double Budget() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_budgetSeconds;
    }

private:
    void Run()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        while (!m_quit) {
            if (!m_armed) {
                m_wake.wait(lock);
                continue;
            }
            const std::uint64_t generation = m_generation;
            const auto deadline = m_deadline;
            if (m_wake.wait_until(lock, deadline) != std::cv_status::timeout) continue;
            if (m_quit) break;
            if (!m_armed || m_generation != generation) continue;
            const unsigned long target = m_target;
            lock.unlock();

            // GIL first, mutex second: Arm/Disarm run with the GIL held and take the mutex,
            // so waiting for the GIL while holding the mutex would deadlock.
            const PyGILState_STATE state = PyGILState_Ensure();
            lock.lock();
            if (m_armed && m_generation == generation && g_timeoutType != nullptr) {
                PyThreadState_SetAsyncExc(target, g_timeoutType);
                m_armed = false;
            }
            lock.unlock();
            PyGILState_Release(state);
            lock.lock();
        }
    }

    mutable std::mutex m_mutex;
    std::condition_variable m_wake;
    bool m_quit = false;
    bool m_armed = false;
    std::uint64_t m_generation = 0;
    unsigned long m_target = 0;
    std::chrono::steady_clock::time_point m_deadline{};
    double m_budgetSeconds = 1.0;
    std::thread m_thread; // declared last: starts after every other member exists
};

Watchdog* g_watchdog = nullptr;

// ---------------------------------------------------------------------------
// The `_eg` module
// ---------------------------------------------------------------------------

Scene* RequireScene()
{
    if (g_active.scene == nullptr)
        PyErr_SetString(PyExc_RuntimeError, "no active play session");
    return g_active.scene;
}

SceneObject* RequireObject(const unsigned long long id)
{
    Scene* scene = RequireScene();
    if (scene == nullptr) return nullptr;
    SceneObject* object = scene->FindObject(id);
    if (object == nullptr)
        PyErr_Format(PyExc_RuntimeError, "object %llu no longer exists", id);
    return object;
}

PyObject* ToPyTuple3(const Vec3& value)
{
    return Py_BuildValue("(ddd)", static_cast<double>(value.x), static_cast<double>(value.y),
                         static_cast<double>(value.z));
}

void PushMessage(ScriptLogLevel level, std::string text);

PyObject* Eg_Log(PyObject*, PyObject* args)
{
    int level = 0;
    PyObject* text = nullptr;
    if (!PyArg_ParseTuple(args, "iO", &level, &text)) return nullptr;
    // Lone surrogates and the like must not turn a harmless print into a script error.
    PyRef rendered(PyObject_Str(text));
    PyRef encoded;
    if (rendered)
        encoded = PyRef(PyUnicode_AsEncodedString(rendered.get(), "utf-8", "replace"));
    if (!encoded) return nullptr;
    char* bytes = nullptr;
    Py_ssize_t size = 0;
    if (PyBytes_AsStringAndSize(encoded.get(), &bytes, &size) != 0) return nullptr;
    const ScriptLogLevel mapped = level >= 2 ? ScriptLogLevel::Error
        : level == 1 ? ScriptLogLevel::Warning : ScriptLogLevel::Info;
    PushMessage(mapped, std::string(bytes, static_cast<std::size_t>(size)));
    Py_RETURN_NONE;
}

PyObject* Eg_ObjectIds(PyObject*, PyObject*)
{
    Scene* scene = RequireScene();
    if (scene == nullptr) return nullptr;
    PyRef list(PyList_New(static_cast<Py_ssize_t>(scene->Objects().size())));
    if (!list) return nullptr;
    Py_ssize_t index = 0;
    for (const SceneObject& object : scene->Objects()) {
        PyObject* id = PyLong_FromUnsignedLongLong(object.id);
        if (id == nullptr) return nullptr;
        PyList_SET_ITEM(list.get(), index++, id); // steals the reference
    }
    return list.release();
}

PyObject* Eg_Find(PyObject*, PyObject* args)
{
    const char* name = nullptr;
    Py_ssize_t size = 0;
    if (!PyArg_ParseTuple(args, "s#", &name, &size)) return nullptr;
    Scene* scene = RequireScene();
    if (scene == nullptr) return nullptr;
    const std::string_view wanted(name, static_cast<std::size_t>(size));
    std::uint64_t found = 0; // lowest id wins so the answer does not depend on list order
    for (const SceneObject& object : scene->Objects()) {
        if (object.name == wanted && (found == 0 || object.id < found)) found = object.id;
    }
    return PyLong_FromUnsignedLongLong(found);
}

PyObject* Eg_Exists(PyObject*, PyObject* args)
{
    unsigned long long id = 0;
    if (!PyArg_ParseTuple(args, "K", &id)) return nullptr;
    Scene* scene = RequireScene();
    if (scene == nullptr) return nullptr;
    return PyBool_FromLong(scene->FindObject(id) != nullptr ? 1 : 0);
}

PyObject* Eg_GetName(PyObject*, PyObject* args)
{
    unsigned long long id = 0;
    if (!PyArg_ParseTuple(args, "K", &id)) return nullptr;
    const SceneObject* object = RequireObject(id);
    if (object == nullptr) return nullptr;
    return PyUnicode_DecodeUTF8(object->name.data(), static_cast<Py_ssize_t>(object->name.size()),
                                "replace");
}

constexpr int kKindPosition = 0;
constexpr int kKindRotation = 1;
constexpr int kKindScale = 2;
constexpr int kKindColor = 3;

PyObject* Eg_GetVec(PyObject*, PyObject* args)
{
    unsigned long long id = 0;
    int kind = 0;
    if (!PyArg_ParseTuple(args, "Ki", &id, &kind)) return nullptr;
    const SceneObject* object = RequireObject(id);
    if (object == nullptr) return nullptr;
    switch (kind) {
    case kKindPosition: return ToPyTuple3(object->transform.position);
    case kKindRotation: return ToPyTuple3(object->transform.rotation);
    case kKindScale: return ToPyTuple3(object->transform.scale);
    case kKindColor:
        // Models are shaded by their material slots; slot 0 represents them.
        if (object->type == ObjectType::Model && !object->materialSlots.empty())
            return ToPyTuple3(object->materialSlots.front().baseColor);
        return ToPyTuple3(object->material.baseColor);
    default:
        PyErr_SetString(PyExc_ValueError, "unknown vector kind");
        return nullptr;
    }
}

PyObject* Eg_SetVec(PyObject*, PyObject* args)
{
    unsigned long long id = 0;
    int kind = 0;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    if (!PyArg_ParseTuple(args, "Kiddd", &id, &kind, &x, &y, &z)) return nullptr;
    for (const double component : {x, y, z}) {
        if (!std::isfinite(component) || std::abs(component) > kMaxComponent) {
            PyErr_SetString(PyExc_ValueError, "value must be finite and within +-1e6");
            return nullptr;
        }
    }
    SceneObject* object = RequireObject(id);
    if (object == nullptr) return nullptr;
    const Vec3 value{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
    switch (kind) {
    case kKindPosition: object->transform.position = value; break;
    case kKindRotation: object->transform.rotation = value; break;
    case kKindScale: object->transform.scale = value; break;
    case kKindColor: {
        const Vec3 color{std::clamp(value.x, 0.0F, 1.0F), std::clamp(value.y, 0.0F, 1.0F),
                         std::clamp(value.z, 0.0F, 1.0F)};
        if (object->type == ObjectType::Model && !object->materialSlots.empty()) {
            for (Material& slot : object->materialSlots) slot.baseColor = color;
        } else {
            object->material.baseColor = color;
        }
        break;
    }
    default:
        PyErr_SetString(PyExc_ValueError, "unknown vector kind");
        return nullptr;
    }
    Py_RETURN_NONE;
}

PyObject* Eg_Arm(PyObject*, PyObject*)
{
    if (g_watchdog != nullptr) g_watchdog->Arm(g_watchdog->Budget());
    Py_RETURN_NONE;
}

PyObject* Eg_Disarm(PyObject*, PyObject*)
{
    if (g_watchdog != nullptr) g_watchdog->Disarm();
    Py_RETURN_NONE;
}

PyMethodDef g_egMethods[] = {
    {"log", Eg_Log, METH_VARARGS, "log(level, text)"},
    {"object_ids", Eg_ObjectIds, METH_NOARGS, "ids of every object"},
    {"find", Eg_Find, METH_VARARGS, "find(name) -> id or 0"},
    {"exists", Eg_Exists, METH_VARARGS, "exists(id)"},
    {"get_name", Eg_GetName, METH_VARARGS, "get_name(id)"},
    {"get_vec", Eg_GetVec, METH_VARARGS, "get_vec(id, kind) -> (x, y, z)"},
    {"set_vec", Eg_SetVec, METH_VARARGS, "set_vec(id, kind, x, y, z)"},
    {"arm", Eg_Arm, METH_NOARGS, "start the per-call time limit"},
    {"disarm", Eg_Disarm, METH_NOARGS, "end the per-call time limit"},
    {nullptr, nullptr, 0, nullptr},
};

PyModuleDef g_egModule = {
    PyModuleDef_HEAD_INIT,
    "_eg",
    "EG Engine scene access for scripts",
    -1,
    g_egMethods,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
};

PyObject* InitEgModule()
{
    PyObject* module = PyModule_Create(&g_egModule);
    if (module == nullptr) return nullptr;
    // BaseException, not Exception: a script's own try/except must not be able to swallow it.
    PyObject* timeout = PyErr_NewException("_eg.ScriptTimeout", PyExc_BaseException, nullptr);
    if (timeout == nullptr) {
        Py_DECREF(module);
        return nullptr;
    }
    Py_INCREF(timeout);
    if (PyModule_AddObject(module, "ScriptTimeout", timeout) != 0) {
        Py_DECREF(timeout);
        Py_DECREF(timeout);
        Py_DECREF(module);
        return nullptr;
    }
    g_timeoutType = timeout; // the module's reference keeps it alive for the process
    return module;
}

// ---------------------------------------------------------------------------
// Interpreter lifetime
// ---------------------------------------------------------------------------

PyStatus SetConfigPath(PyConfig* config, wchar_t** field, const fs::path& path)
{
#ifdef _WIN32
    return PyConfig_SetString(config, field, path.c_str());
#else
    return PyConfig_SetBytesString(config, field, path.c_str());
#endif
}

struct Interpreter {
    bool ready = false;
    std::string error;
    PyThreadState* detached = nullptr;
    std::unique_ptr<Watchdog> watchdog;

    // The interpreter is intentionally never finalized: extension modules and the
    // watchdog make late teardown fragile, and the process is exiting anyway.
    ~Interpreter() { watchdog.reset(); }
};

Interpreter& TheInterpreter(const ScriptRuntimeConfig& config)
{
    static Interpreter interpreter;
    static std::once_flag once;
    std::call_once(once, [&config] {
        Interpreter& self = interpreter;
        if (PyImport_AppendInittab("_eg", &InitEgModule) != 0) {
            self.error = "could not register the _eg module";
            return;
        }
        PyConfig pyConfig;
        PyConfig_InitIsolatedConfig(&pyConfig);
        pyConfig.write_bytecode = 1;
        fs::path home = config.pythonHome;
#ifdef EG_ENGINE_PYTHON_HOME
        if (home.empty()) home = fs::path(EG_ENGINE_PYTHON_HOME);
#endif
        PyStatus status = PyStatus_Ok();
        if (!home.empty()) status = SetConfigPath(&pyConfig, &pyConfig.home, home);
        if (!PyStatus_Exception(status)) {
            std::error_code ignored;
            const fs::path cache = fs::temp_directory_path(ignored) / "eg-engine-pycache";
            if (!ignored) status = SetConfigPath(&pyConfig, &pyConfig.pycache_prefix, cache);
        }
        if (!PyStatus_Exception(status)) status = Py_InitializeFromConfig(&pyConfig);
        PyConfig_Clear(&pyConfig);
        if (PyStatus_Exception(status)) {
            self.error = std::string("could not start Python: ") +
                (status.err_msg != nullptr ? status.err_msg : "unknown error");
            return;
        }
        self.watchdog = std::make_unique<Watchdog>();
        g_watchdog = self.watchdog.get();
        self.detached = PyEval_SaveThread(); // release the GIL; calls re-take it via PyGILState
        self.ready = true;
    });
    return interpreter;
}

// ---------------------------------------------------------------------------
// ScriptRuntime implementation
// ---------------------------------------------------------------------------

class GilGuard {
public:
    GilGuard() : m_state(PyGILState_Ensure()) {}
    ~GilGuard() { PyGILState_Release(m_state); }
    GilGuard(const GilGuard&) = delete;
    GilGuard& operator=(const GilGuard&) = delete;

private:
    PyGILState_STATE m_state;
};

class PythonScriptRuntime final : public ScriptRuntime {
public:
    explicit PythonScriptRuntime(ScriptRuntimeConfig config) : m_config(std::move(config)) {}
    ~PythonScriptRuntime() override { End(); }

    bool Init(std::string* error)
    {
        Interpreter& interpreter = TheInterpreter(m_config);
        if (!interpreter.ready) {
            if (error != nullptr) *error = interpreter.error;
            return false;
        }
        interpreter.watchdog->SetBudget((std::max)(0.05, m_config.callBudgetSeconds));
        GilGuard gil;
        if (!ImportHost()) {
            if (error != nullptr) *error = m_hostError;
            return false;
        }
        return true;
    }

    bool Begin(Scene& scene, const fs::path& baseDirectory) override
    {
        End();
        GilGuard gil;
        ActiveScope scope(&scene, this);

        PyRef attachments(PyList_New(0));
        if (!attachments) return Fail("could not allocate the script list");
        std::error_code ec;
        const fs::path start = baseDirectory.empty() ? fs::current_path(ec) : baseDirectory;
        const fs::path absoluteBase = ec ? fs::path() : fs::absolute(start, ec);
        const fs::path base = ec ? fs::path() : fs::weakly_canonical(absoluteBase, ec);
        if (ec || base.empty())
            return Fail("could not resolve the scene folder: " + ec.message());
        for (const SceneObject& object : scene.Objects()) {
            if (object.script.empty()) continue;
            if (!IsValidScriptPath(object.script)) {
                PushMessage(ScriptLogLevel::Error, "[scripts] object '" + object.name +
                            "' has an invalid script path and was skipped");
                continue;
            }
            const fs::path relative = FromUtf8(object.script);
            std::error_code resolveError;
            const fs::path resolved = fs::weakly_canonical(base / relative, resolveError);
            const fs::path inside = resolveError ? fs::path() : resolved.lexically_relative(base);
            if (resolveError || inside.empty() || *inside.begin() == "..") {
                PushMessage(ScriptLogLevel::Error, "[scripts] object '" + object.name +
                            "': script '" + object.script + "' resolves outside the project folder");
                continue;
            }
            PyRef item(Py_BuildValue("(Ks)", static_cast<unsigned long long>(object.id),
                                     object.script.c_str()));
            if (!item || PyList_Append(attachments.get(), item.get()) != 0)
                return Fail("could not queue script '" + object.script + "'");
        }

        const std::string baseText = ToUtf8(base);
        PyRef result(PyObject_CallMethod(m_host.get(), "begin", "sO", baseText.c_str(),
                                         attachments.get()));
        if (!result) return Fail("starting scripts failed: " + TakePythonError());
        m_running = true;
        return true;
    }

    void Tick(Scene& scene, const double stepSeconds) override
    {
        if (!m_running) return;
        GilGuard gil;
        ActiveScope scope(&scene, this);
        PyRef result(PyObject_CallMethod(m_host.get(), "tick", "d", stepSeconds));
        if (!result) {
            PushMessage(ScriptLogLevel::Error, "[scripts] update failed: " + TakePythonError());
            // The host is in an unknown state; end the session rather than loop on errors.
            EndLocked();
        }
    }

    void End() override
    {
        if (!m_running || !m_host) return;
        GilGuard gil;
        EndLocked();
    }

    bool IsRunning() const override { return m_running; }

    std::vector<ScriptMessage> TakeMessages() override
    {
        std::lock_guard<std::mutex> lock(m_messageMutex);
        return std::exchange(m_messages, {});
    }

    void Push(ScriptLogLevel level, std::string text)
    {
        if (text.size() > kMaxMessageBytes) {
            text.resize(kMaxMessageBytes);
            while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0U) == 0x80U)
                text.pop_back(); // do not cut a UTF-8 sequence in half
            text += "...";
        }
        std::lock_guard<std::mutex> lock(m_messageMutex);
        if (m_messages.size() >= kMaxPendingMessages) {
            if (!m_droppedNoted) {
                m_droppedNoted = true;
                m_messages.erase(m_messages.begin(), m_messages.begin() + kMaxPendingMessages / 2);
                m_messages.push_back({ScriptLogLevel::Warning,
                                      "[scripts] output is too fast; older lines were dropped"});
            } else {
                m_messages.erase(m_messages.begin());
            }
        } else {
            m_droppedNoted = false;
        }
        m_messages.push_back({level, std::move(text)});
    }

private:
    bool ImportHost()
    {
        const std::string scripting = ToUtf8(m_config.scriptingDirectory);
        const std::string library = ToUtf8(m_config.libraryDirectory.empty()
            ? m_config.scriptingDirectory : m_config.libraryDirectory);
        PyObject* path = PySys_GetObject("path"); // borrowed
        if (path == nullptr || !PyList_Check(path)) {
            m_hostError = "sys.path is unavailable";
            return false;
        }
        for (const std::string* directory : {&library, &scripting}) {
            PyRef entry(PyUnicode_DecodeUTF8(directory->data(),
                                             static_cast<Py_ssize_t>(directory->size()), "replace"));
            if (!entry || PyList_Insert(path, 0, entry.get()) != 0) {
                m_hostError = "could not extend sys.path: " + TakePythonError();
                return false;
            }
        }
        PyRef module(PyImport_ImportModule("eg_host"));
        if (!module) {
            m_hostError = "could not load scripting/eg_host.py (is the 'scripting' folder next to "
                          "the editor, with ar_lang inside?): " + TakePythonError();
            return false;
        }
        m_host = std::move(module);
        return true;
    }

    // GIL must be held.
    void EndLocked()
    {
        if (m_host) {
            ActiveScope scope(nullptr, this);
            PyRef result(PyObject_CallMethod(m_host.get(), "end", nullptr));
            if (!result)
                PushMessage(ScriptLogLevel::Error, "[scripts] stopping failed: " + TakePythonError());
        }
        m_running = false;
    }

    bool Fail(const std::string& text)
    {
        PushMessage(ScriptLogLevel::Error, "[scripts] " + text);
        m_running = false;
        return false;
    }

    ScriptRuntimeConfig m_config;
    PyRef m_host;
    std::string m_hostError;
    bool m_running = false;
    std::mutex m_messageMutex;
    std::vector<ScriptMessage> m_messages;
    bool m_droppedNoted = false;
};

void PushMessage(const ScriptLogLevel level, std::string text)
{
    if (g_active.owner != nullptr) g_active.owner->Push(level, std::move(text));
}

} // namespace

bool ScriptingCompiledIn()
{
    return true;
}

std::unique_ptr<ScriptRuntime> CreateScriptRuntime(const ScriptRuntimeConfig& config,
                                                   std::string* error)
{
    auto runtime = std::make_unique<PythonScriptRuntime>(config);
    if (!runtime->Init(error)) return nullptr;
    return runtime;
}

} // namespace eg
