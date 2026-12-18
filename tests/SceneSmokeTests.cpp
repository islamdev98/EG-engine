#include <eg/editor/EditorHistory.hpp>
#include <eg/editor/EditorCamera.hpp>
#include <eg/editor/EditorInputGuards.hpp>
#include <eg/editor/FrameTimeProfiler.hpp>
#include <eg/editor/RecentScenes.hpp>
#include <eg/editor/SceneTransform.hpp>
#include <eg/editor/SceneViewportRenderer.hpp>
#include <eg/engine/FixedTimestep.hpp>
#include <eg/engine/RuntimeSession.hpp>
#include <eg/engine/Scene.hpp>
#include <eg/engine/SceneSerializer.hpp>
#include <eg/engine/assets/ImageData.hpp>
#include <eg/engine/assets/MaterialSerializer.hpp>
#include <eg/engine/assets/ModelData.hpp>
#include <eg/render/IRenderer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

static_assert(std::is_abstract_v<eg::render::IRenderer>);

namespace {

void Check(const bool condition, const std::string_view message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

bool NearlyEqual(const float left, const float right)
{
    return std::abs(left - right) <= 1.0e-5F;
}

void TestFixedTimestep()
{
    eg::FixedTimestep clock(1.0 / 60.0, 4);
    std::size_t updates = 0;
    Check(clock.Advance(1.0 / 30.0, [&updates](double step) {
        Check(std::abs(step - 1.0 / 60.0) < 1.0e-10,
              "fixed timestep supplies a consistent update interval");
        ++updates;
    }) == 2, "fixed timestep executes the expected catch-up updates");
    Check(updates == 2, "fixed timestep invokes its callback once per step");
    Check(clock.Advance(0.5, [&updates](double) { ++updates; }) == 4,
          "fixed timestep caps per-frame catch-up work");
    Check(clock.DroppedSeconds() > 0.0, "fixed timestep accounts for discarded lag");
    Check(clock.InterpolationAlpha() >= 0.0 && clock.InterpolationAlpha() < 1.0,
          "fixed timestep interpolation alpha stays normalized");
    clock.Reset();
    Check(clock.DroppedSeconds() == 0.0 && clock.InterpolationAlpha() == 0.0,
          "fixed timestep reset clears accumulated state");
}

void TestEditorCameraMouseDirection()
{
    eg::editor::EditorCamera camera;
    eg::editor::CameraInput input{};
    input.deltaTime = 1.0F / 60.0F;
    input.viewportHovered = true;
    input.rightPressed = true;
    input.rightDown = true;
    input.mouseDeltaX = 10.0F;
    camera.Update(input);
    Check(camera.Yaw() < 0.0F,
          "editor camera defaults to inverted horizontal mouse look");

    camera.Reset();
    camera.Settings().invertX = false;
    input.rightPressed = true;
    camera.Update(input);
    Check(camera.Yaw() > 0.0F,
          "editor camera horizontal mouse look can be restored to normal direction");

    camera.Reset();
    camera.Settings().invertX = true;
    input.rightPressed = false;
    input.rightDown = false;
    input.alt = true;
    input.leftPressed = true;
    input.leftDown = true;
    camera.Update(input);
    Check(camera.Yaw() < 0.0F,
          "editor orbit camera uses the selected horizontal mouse direction");

    camera.Reset();
    camera.Settings().smoothing = false;
    input = {};
    input.deltaTime = 0.1F;
    input.viewportHovered = true;
    input.rightPressed = true;
    input.rightDown = true;
    input.moveLeft = true;
    camera.Update(input);
    Check(camera.Position().x > 0.0F,
          "A moves the editor camera left on screen when looking down negative Z");

    camera.Reset();
    camera.Settings().smoothing = false;
    input.rightPressed = true;
    input.moveLeft = false;
    input.moveRight = true;
    camera.Update(input);
    Check(camera.Position().x < 0.0F,
          "D moves the editor camera right on screen when looking down negative Z");
}

void TestRuntimeSession()
{
    eg::Scene editScene;
    const auto editId = editScene.AddObject(eg::ObjectType::Cube).id;
    eg::RuntimeSession session;
    session.Start(editScene);
    Check(session.State() == eg::RuntimeState::Running, "Play starts a runtime session");
    Check(session.RuntimeScene() != nullptr && session.RuntimeScene()->FindObject(editId) != nullptr,
          "Play creates a separate runtime scene copy");
    std::size_t updates = 0;
    double receivedDelta = 0.0;
    session.Advance(1.0 / 30.0, [&](eg::Scene& runtime, double delta) {
        ++updates;
        receivedDelta = delta;
        runtime.FindObject(editId)->transform.position.x += 1.0F;
    });
    Check(updates == 2 && session.TickCount() == 2, "runtime callback receives fixed updates");
    Check(std::abs(receivedDelta - 1.0 / 60.0) < 1.0e-10,
          "runtime callback receives the fixed delta time");
    Check(session.ElapsedSeconds() > 0.033 && session.ElapsedSeconds() < 0.034,
          "runtime session tracks elapsed simulation time");
    session.Pause();
    Check(session.IsPaused(), "Pause changes runtime state");
    Check(session.Advance(1.0, [&](eg::Scene&, double) { ++updates; }) == 0 && updates == 2,
          "paused sessions do not run updates");
    session.Resume();
    Check(session.State() == eg::RuntimeState::Running, "Resume restarts runtime updates");
    session.Stop();
    Check(session.State() == eg::RuntimeState::Stopped && session.RuntimeScene() == nullptr,
          "Stop discards the runtime copy");
    Check(editScene.FindObject(editId)->transform.position.x == 0.0F,
          "runtime changes never mutate the edit scene");
}

void TestFrameTimeProfiler()
{
    eg::editor::FrameTimeProfiler profiler(4);
    profiler.AddSample(0.010);
    profiler.AddSample(0.020);
    profiler.AddSample(0.030);
    profiler.AddSample(std::numeric_limits<double>::quiet_NaN());
    auto summary = profiler.Summary();
    Check(summary.sampleCount == 3 && std::abs(summary.averageMilliseconds - 20.0) < 1.0e-9,
          "frame profiler computes a rolling average and ignores invalid samples");
    Check(summary.p95Milliseconds == 30.0, "frame profiler reports the 95th percentile");
    profiler.AddSample(0.040);
    profiler.AddSample(0.050);
    summary = profiler.Summary();
    Check(summary.sampleCount == 4 && std::abs(summary.averageMilliseconds - 35.0) < 1.0e-9,
          "frame profiler bounds samples to its configured history window");
}

void TestEditorInputGuards()
{
    using eg::editor::AllowViewportShortcuts;
    Check(AllowViewportShortcuts(true, false, false, false, false),
          "viewport shortcuts work while the viewport is focused");
    Check(!AllowViewportShortcuts(true, true, false, false, false),
          "viewport shortcuts are suppressed during text input");
    Check(!AllowViewportShortcuts(true, false, true, false, false),
          "viewport shortcuts are suppressed while an ImGui item is active");
    Check(!AllowViewportShortcuts(true, false, false, true, false),
          "viewport shortcuts are suppressed during camera flight");
    Check(!AllowViewportShortcuts(true, false, false, false, true),
          "viewport shortcuts are suppressed during gizmo interaction");
    Check(!AllowViewportShortcuts(false, false, false, false, false),
          "viewport shortcuts require the viewport to be hovered");
}

void TestRecentScenes()
{
    const auto root = std::filesystem::temp_directory_path() / "eg_engine_recent_test";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "config");
    eg::editor::RecentScenes recent;
    const auto storage = root / "config" / "recent-scenes.txt";
    for (std::size_t i = 0; i < 12; ++i) {
        const auto scene = root / ("scene_" + std::to_string(i) + ".egscene");
        std::ofstream(scene) << "{}";
        Check(recent.Record(scene, storage), "existing scene is recorded in recent history");
    }
    Check(recent.Paths().size() == eg::editor::RecentScenes::Capacity,
          "recent history is capped at ten entries");
    Check(recent.Paths().front().find("scene_11.egscene") != std::string::npos,
          "most recently recorded scene appears first");
    Check(std::none_of(recent.Paths().begin(), recent.Paths().end(), [](const std::string& path) {
              return path.find("scene_0.egscene") != std::string::npos;
          }), "oldest scene is removed when recent history reaches capacity");
    eg::editor::RecentScenes loaded;
    Check(loaded.Load(storage) && loaded.Paths() == recent.Paths(),
          "recent scene list persists and reloads from disk");
    std::filesystem::remove_all(root);
}

void TestSceneHierarchy()
{
    eg::Scene scene;
    const std::uint64_t parentId = scene.AddObject(eg::ObjectType::Cube).id;
    const std::uint64_t childId = scene.AddObject(eg::ObjectType::Capsule).id;
    const std::uint64_t grandchildId = scene.AddObject(eg::ObjectType::Sphere).id;
    scene.FindObject(childId)->transform.position = {4.0F, 2.0F, -3.0F};
    Check(scene.SetParent(childId, parentId), "scene objects can be reparented");
    Check(scene.SetParent(grandchildId, childId), "nested hierarchy can be created");
    Check(!scene.SetParent(parentId, grandchildId), "reparenting cannot create a cycle");
    Check(!scene.SetParent(childId, 9999), "reparenting rejects a missing parent");
    Check(scene.FindObject(childId)->transform.position.x == 4.0F,
          "organizational reparenting preserves world-space transform values");

    std::vector<eg::SceneObject> cyclic = scene.Objects();
    cyclic[0].parentId = grandchildId;
    eg::Scene unchanged;
    const auto retainedId = unchanged.AddObject(eg::ObjectType::Cube).id;
    Check(!unchanged.ReplaceObjects(cyclic), "scene replacement rejects cyclic hierarchies");
    Check(unchanged.FindObject(retainedId) != nullptr,
          "invalid hierarchy replacement leaves the old scene intact");
    Check(scene.RemoveObject(childId), "parent object can be removed");
    Check(scene.FindObject(grandchildId)->parentId == 0,
          "removing an object safely promotes its direct children to the root");
}

void TestObjectTypeNames()
{
    using eg::ObjectType;
    Check(eg::ObjectTypeName(ObjectType::Cube) == "cube" &&
          eg::ObjectTypeFromString("cube") == ObjectType::Cube,
          "object type helpers round-trip the Cube name");
    Check(eg::ObjectTypeName(ObjectType::Cylinder) == "cylinder" &&
          eg::ObjectTypeFromString("cylinder") == ObjectType::Cylinder,
          "object type helpers round-trip the Cylinder name");
    Check(eg::ObjectTypeName(ObjectType::Model) == "model" &&
          eg::ObjectTypeFromString("model") == ObjectType::Model,
          "object type helpers round-trip the Model name");
    Check(!eg::ObjectTypeFromString("not-a-shape") &&
          eg::ObjectTypeName(ObjectType::Count).empty(),
          "object type helpers reject unknown serialized values");

    eg::Scene scene;
    Check(scene.AddObject(ObjectType::Cube).name == "Cube 1" &&
          scene.AddObject(ObjectType::Cube).name == "Cube 2" &&
          scene.AddObject(ObjectType::Capsule).name == "Capsule 1" &&
          scene.AddObject(ObjectType::Model).name == "Model 1",
          "central object type indexing preserves per-type default name counters");
}

void TestSceneDuplicate()
{
    eg::Scene scene;
    const std::uint64_t templateId = scene.FindOrCreateTemplate(eg::ObjectType::Cube);
    const std::uint64_t instanceId = scene.Instantiate(templateId);
    eg::SceneObject* sourcePointer = scene.FindObject(instanceId);
    Check(sourcePointer != nullptr, "duplicate fixture instantiates a library template");
    eg::SceneObject& source = *sourcePointer;
    const std::uint64_t sourceId = source.id;
    source.parentId = 77;
    source.transform.position = {2.0F, 3.0F, 4.0F};
    source.transform.rotation = {10.0F, 20.0F, 30.0F};
    source.transform.scale = {2.0F, 0.5F, 3.0F};
    source.material.baseColor = {0.2F, 0.4F, 0.8F};
    source.material.roughness = 0.25F;
    const eg::SceneObject original = source;
    Check(scene.DuplicateObject(9999) == 0, "duplicate rejects a missing source object");
    const std::uint64_t duplicateId = scene.DuplicateObject(sourceId);
    const eg::SceneObject* copy = scene.FindObject(duplicateId);
    Check(copy != nullptr && duplicateId != sourceId, "duplicate creates a distinct scene object");
    Check(copy->type == original.type && copy->parentId == original.parentId &&
          copy->transform.rotation.x == original.transform.rotation.x &&
          copy->transform.scale.z == original.transform.scale.z,
          "duplicate preserves type, hierarchy, rotation and scale");
    Check(copy->material.baseColor.x == original.material.baseColor.x &&
          copy->material.baseColor.z == original.material.baseColor.z &&
          copy->material.roughness == original.material.roughness,
          "duplicate preserves all material values");
    Check(copy->templateId == templateId && copy->templateId == original.templateId,
          "duplicate preserves the source object's library template link");
    Check(copy->name == "Cube 1 Copy" && copy->transform.position.x == 3.0F,
          "duplicate receives a unique logical name and a one-unit offset");
}

void TestObjectTemplates()
{
    eg::Scene scene;
    const std::uint64_t cubeTemplate = scene.FindOrCreateTemplate(eg::ObjectType::Cube);
    const std::uint64_t sameCubeTemplate = scene.FindOrCreateTemplate(eg::ObjectType::Cube);
    const std::uint64_t capsuleTemplate = scene.FindOrCreateTemplate(eg::ObjectType::Capsule);
    Check(cubeTemplate != 0 && cubeTemplate == sameCubeTemplate &&
          capsuleTemplate != cubeTemplate && scene.Templates().size() == 2,
          "each default primitive type has one reusable object template");
    const std::uint64_t first = scene.Instantiate(cubeTemplate);
    const std::uint64_t second = scene.Instantiate(cubeTemplate);
    const std::uint64_t third = scene.Instantiate(cubeTemplate);
    Check(first != 0 && second != 0 && third != 0 &&
          scene.FindObject(first)->templateId == cubeTemplate &&
          scene.FindObject(second)->templateId == cubeTemplate &&
          scene.FindObject(third)->templateId == cubeTemplate,
          "repeated template instantiation creates linked independent instances");
    Check(scene.FindObject(first)->transform.position == eg::Vec3{} &&
          scene.FindObject(second)->transform.position == eg::Vec3{} &&
          scene.FindObject(third)->transform.position == eg::Vec3{} &&
          scene.FindTemplate(cubeTemplate) != nullptr,
          "new instances begin at the origin and retain their master template");
    Check(scene.Instantiate(9999) == 0,
          "instantiation rejects an unknown template ID");
}

void TestModelObjects()
{
    eg::Scene scene;
    eg::SceneObject prototype;
    prototype.type = eg::ObjectType::Model;
    prototype.name = "Crate";
    prototype.modelPath = "assets/models/crate.fbx";
    prototype.modelHash = 4242;
    prototype.materialSlots = {
        eg::Material{eg::Vec3{0.9F, 0.2F, 0.1F}, 0.1F, 0.8F},
        eg::Material{eg::Vec3{0.1F, 0.3F, 0.9F}, 0.9F, 0.25F},
    };
    const std::uint64_t crateTemplate = scene.FindOrCreateTemplate(prototype);
    eg::SceneObject sameModel = prototype;
    sameModel.name = "Crate (again)";
    Check(crateTemplate != 0 && scene.FindOrCreateTemplate(sameModel) == crateTemplate,
          "model masters are unique by content hash regardless of display name");
    eg::SceneObject otherModel = prototype;
    otherModel.modelHash = 777;
    Check(scene.FindOrCreateTemplate(otherModel) != crateTemplate,
          "different model content hashes create different masters");

    const std::uint64_t instanceId = scene.Instantiate(crateTemplate);
    const eg::SceneObject* instance = scene.FindObject(instanceId);
    Check(instance != nullptr && instance->type == eg::ObjectType::Model &&
          instance->templateId == crateTemplate &&
          instance->modelPath == "assets/models/crate.fbx" && instance->modelHash == 4242 &&
          instance->materialSlots.size() == 2 &&
          instance->materialSlots[1].metallic == 0.9F &&
          instance->materialSlots[0].baseColor.x == 0.9F,
          "instantiating a model master copies path, hash and material slots");

    const std::uint64_t duplicateId = scene.DuplicateObject(instanceId);
    const eg::SceneObject* duplicate = scene.FindObject(duplicateId);
    // AddObject inside DuplicateObject may reallocate, so re-find the source.
    const eg::SceneObject* sourceAfterDuplicate = scene.FindObject(instanceId);
    Check(duplicate != nullptr && sourceAfterDuplicate != nullptr &&
          duplicate->modelPath == sourceAfterDuplicate->modelPath &&
          duplicate->modelHash == 4242 &&
          duplicate->materialSlots == sourceAfterDuplicate->materialSlots &&
          duplicate->templateId == crateTemplate,
          "duplicating a model instance preserves its model fields and slots");

    std::string encoded;
    std::string error;
    Check(eg::SerializeScene(scene, encoded, &error), "model scene serializes: " + error);
    Check(encoded.find("\"version\": 9") != std::string::npos,
          "model data is written as scene format version 9");
    eg::Scene loaded;
    Check(eg::DeserializeScene(encoded, loaded, &error), "model scene deserializes: " + error);
    const eg::SceneObject* loadedInstance = loaded.FindObject(instanceId);
    Check(loadedInstance != nullptr && loadedInstance->type == eg::ObjectType::Model &&
          loadedInstance->modelPath == "assets/models/crate.fbx" &&
          loadedInstance->modelHash == 4242 &&
          loadedInstance->materialSlots.size() == 2 &&
          loadedInstance->materialSlots[1].baseColor.z == 0.9F &&
          loadedInstance->templateId == crateTemplate &&
          loaded.Templates().size() == 2 &&
          loaded.FindTemplate(crateTemplate)->prototype.materialSlots.size() == 2,
          "model objects, slots, masters and links round-trip through version 6");

    const std::filesystem::path fixture =
        std::filesystem::path(EG_ENGINE_TEST_DATA_DIR) / "data" / "cube.fbx";
    const std::uint64_t hash = eg::ComputeModelContentHash(fixture);
    Check(hash != 0 && eg::ComputeModelContentHash(fixture) == hash,
          "model content hash is deterministic");
    Check(eg::ComputeModelContentHash(fixture.parent_path() / "missing.fbx") == 0,
          "unreadable model files hash to zero");
}

void TestScriptPaths()
{
    Check(eg::IsValidScriptPath(""), "an empty script path means no script");
    for (const char* valid : {"spin.ar", "scripts/spin.ar", "scripts\\spin.ar", "Spin.AR",
                              "a/b/c/d.ar", "\xd8\xaf\xd9\x88\xd8\xb1\xd8\xa7\xd9\x86.ar",
                              "scripts/\xd8\xaf\xd9\x88\xd8\xb1.ar"}) {
        Check(eg::IsValidScriptPath(valid), std::string("valid script path accepted: ") + valid);
    }
    const std::string tooLong = std::string(300, 'a') + ".ar";
    for (const std::string& invalid : std::vector<std::string>{
             ".ar", "spin", "spin.py", "spin.ar.txt", "/abs/spin.ar", "\\abs\\spin.ar",
             "C:\\x\\spin.ar", "C:spin.ar", "..\\spin.ar", "../spin.ar", "a/../b.ar",
             "a//b.ar", "a\\\\b.ar", "a/b.ar/", "spin.ar\n", "sp\tin.ar", "spin?.ar",
             "sp*in.ar", "sp|in.ar", "sp\"in.ar", "sp<in.ar", "sp>in.ar", tooLong}) {
        Check(!eg::IsValidScriptPath(invalid), "unsafe script path rejected: " + invalid);
    }
}

void TestScriptSerialization()
{
    eg::Scene source;
    const std::uint64_t cubeId = source.AddObject(eg::ObjectType::Cube).id;
    source.FindObject(cubeId)->script = "scripts/spin.ar";
    const std::uint64_t sphereTemplate = source.FindOrCreateTemplate(eg::ObjectType::Sphere);
    source.FindTemplate(sphereTemplate)->prototype.script = "scripts/bounce.ar";

    const std::uint64_t copyId = source.DuplicateObject(cubeId);
    Check(copyId != 0 && source.FindObject(copyId)->script == "scripts/spin.ar",
          "duplicating an object keeps its script");
    const std::uint64_t instanceId = source.Instantiate(sphereTemplate);
    Check(instanceId != 0 && source.FindObject(instanceId)->script == "scripts/bounce.ar",
          "instances inherit the script of their library master");

    std::string encoded;
    std::string error;
    Check(eg::SerializeScene(source, encoded, &error), "scripted scene serializes: " + error);
    Check(encoded.find("\"version\": 9") != std::string::npos &&
          encoded.find("\"script\": \"scripts/spin.ar\"") != std::string::npos,
          "script paths are written in scene format version 9");
    eg::Scene loaded;
    Check(eg::DeserializeScene(encoded, loaded, &error), "scripted scene loads: " + error);
    Check(loaded.FindObject(cubeId) != nullptr &&
          loaded.FindObject(cubeId)->script == "scripts/spin.ar" &&
          loaded.FindObject(copyId)->script == "scripts/spin.ar" &&
          loaded.FindObject(instanceId)->script == "scripts/bounce.ar" &&
          loaded.FindTemplate(sphereTemplate)->prototype.script == "scripts/bounce.ar",
          "object and library prototype scripts round-trip");

    // Version 8 documents predate scripts: the field is neither required nor read.
    std::string legacy = encoded;
    legacy.replace(legacy.find("\"version\": 9"), std::string("\"version\": 9").size(),
                   "\"version\": 8");
    eg::Scene legacyScene;
    Check(eg::DeserializeScene(legacy, legacyScene, &error), "version 8 scenes still load: " + error);
    Check(legacyScene.FindObject(cubeId)->script.empty(),
          "version 8 scenes load without scripts");

    // Version 9 requires the field, and the path is validated before it can run.
    std::string missing = encoded;
    while (missing.find("\"script\":") != std::string::npos)
        missing.replace(missing.find("\"script\":"), 9, "\"scrapt\":");
    eg::Scene rejected;
    Check(!eg::DeserializeScene(missing, rejected, &error),
          "version 9 scenes without a script field are rejected");
    std::string escaping = encoded;
    escaping.replace(escaping.find("scripts/spin.ar"), std::string("scripts/spin.ar").size(),
                     "..\\\\evil.ar");
    Check(!eg::DeserializeScene(escaping, rejected, &error),
          "scenes whose script path escapes the project are rejected");
    std::string absolute = encoded;
    absolute.replace(absolute.find("scripts/spin.ar"), std::string("scripts/spin.ar").size(),
                     "C:\\\\evil.ar");
    Check(!eg::DeserializeScene(absolute, rejected, &error),
          "scenes with an absolute script path are rejected");

    source.FindObject(cubeId)->script = "../evil.ar";
    Check(!eg::SerializeScene(source, encoded, &error) &&
          error.find("script") != std::string::npos,
          "an unsafe script path is refused on save");
}

void TestScriptEditsAreUndoable()
{
    eg::Scene scene;
    const std::uint64_t id = scene.AddObject(eg::ObjectType::Cube).id;
    const eg::SceneObject before = *scene.FindObject(id);
    eg::SceneObject after = before;
    after.script = "scripts/spin.ar";
    *scene.FindObject(id) = after;

    eg::editor::EditorHistory history;
    history.PushObjectEdit(before, after);
    Check(history.Undo(scene) && scene.FindObject(id)->script.empty(),
          "undo restores the previous script (script counts as an edit)");
    Check(history.Redo(scene) && scene.FindObject(id)->script == "scripts/spin.ar",
          "redo re-applies the script");
}

void TestWorldMatrix()
{
    eg::Transform transform{};
    transform.position = {4.0F, -2.0F, 7.0F};
    transform.rotation = {30.0F, 45.0F, 60.0F};
    transform.scale = {2.0F, 3.0F, 4.0F};
    DirectX::XMFLOAT3 origin{};
    DirectX::XMStoreFloat3(&origin, DirectX::XMVector3TransformCoord(
        DirectX::XMVectorZero(), eg::editor::WorldMatrix(transform)));
    Check(NearlyEqual(origin.x, transform.position.x) &&
          NearlyEqual(origin.y, transform.position.y) &&
          NearlyEqual(origin.z, transform.position.z),
          "the shared world matrix applies translation after rotation and scale");
    const DirectX::XMVECTOR worldX = DirectX::XMVector3TransformNormal(
        DirectX::XMVectorSet(1.0F, 0.0F, 0.0F, 0.0F), eg::editor::WorldMatrix(transform));
    DirectX::XMFLOAT3 transformedX{};
    DirectX::XMStoreFloat3(&transformedX, worldX);
    Check(!NearlyEqual(transformedX.y, 0.0F) && !NearlyEqual(transformedX.z, 0.0F),
          "the shared world matrix consistently composes all three Euler rotations");
}

void TestViewportGroundIntersection()
{
    eg::editor::EditorCamera camera;
    eg::editor::SceneViewportRenderer viewport;
    viewport.UpdateCameraState(camera, 800.0F, 600.0F);
    eg::Vec3 ground{};
    Check(viewport.IntersectGroundPlane(400.0F, 300.0F, 0.0F, 0.0F,
                                       800.0F, 600.0F, ground),
          "viewport center ray intersects the ground plane for library drops");
    Check(NearlyEqual(ground.y, 0.0F) && std::isfinite(ground.x) && std::isfinite(ground.z),
          "ground-plane drag placement returns finite world coordinates at y=0");
}

void TestModelBoundsAndPicking()
{
    eg::SceneObject capsule;
    capsule.type = eg::ObjectType::Capsule;
    eg::Vec3 boundsMin{};
    eg::Vec3 boundsMax{};
    Check(eg::editor::LocalBounds(capsule, nullptr, boundsMin, boundsMax) &&
          boundsMin.y == -1.0F && boundsMax.y == 1.0F,
          "capsule local bounds span its full two-unit height");

    eg::Scene pickScene;
    const std::uint64_t modelId = pickScene.AddObject(eg::ObjectType::Model).id;
    eg::SceneObject* model = pickScene.FindObject(modelId);
    model->modelPath = "assets/models/crate.fbx";
    model->modelHash = 4242;

    const eg::editor::ModelBoundsProvider largeBounds =
        [](const eg::SceneObject&, eg::Vec3& minimum, eg::Vec3& maximum) {
            minimum = {-2.0F, -1.0F, -2.0F};
            maximum = {2.0F, 3.0F, 2.0F};
            return true;
        };
    Check(eg::editor::LocalBounds(*model, largeBounds, boundsMin, boundsMax) &&
          boundsMin.x == -2.0F && boundsMax.y == 3.0F,
          "model local bounds come from the bounds provider");
    Check(eg::editor::LocalBounds(*model, nullptr, boundsMin, boundsMax) &&
          boundsMin.x == -0.5F && boundsMax.x == 0.5F,
          "unloaded models fall back to unit local bounds");

    eg::SceneObject cube;
    cube.type = eg::ObjectType::Cube;
    cube.transform.position = {10.0F, 0.0F, 0.0F};
    cube.transform.scale = {2.0F, 2.0F, 2.0F};
    eg::Vec3 center{};
    float radius = 0.0F;
    Check(eg::editor::WorldBounds(cube, nullptr, center, radius) &&
          NearlyEqual(center.x, 10.0F) && NearlyEqual(center.y, 0.0F) &&
          std::abs(radius - 1.7320508F) < 1.0e-4F,
          "world bounds account for object position and scale");

    eg::editor::EditorCamera camera;
    eg::editor::SceneViewportRenderer viewport;
    viewport.UpdateCameraState(camera, 800.0F, 600.0F);
    Check(viewport.Pick(pickScene, 400.0F, 300.0F, 0.0F, 0.0F, 800.0F, 600.0F,
                        largeBounds) == modelId,
          "viewport center pick hits a model through provider bounds");
    const eg::editor::ModelBoundsProvider offsetBounds =
        [](const eg::SceneObject&, eg::Vec3& minimum, eg::Vec3& maximum) {
            minimum = {3.0F, -0.5F, -0.5F};
            maximum = {4.0F, 0.5F, 0.5F};
            return true;
        };
    Check(viewport.Pick(pickScene, 400.0F, 300.0F, 0.0F, 0.0F, 800.0F, 600.0F,
                        offsetBounds) == 0,
          "model picking uses provider bounds instead of the unit fallback");
    Check(viewport.Pick(pickScene, 400.0F, 300.0F, 0.0F, 0.0F, 800.0F, 600.0F) == modelId,
          "unloaded models pick through the unit fallback bounds");
}

void TestImageLoading()
{
    eg::ImageData image;
    std::string error;
    const auto pngPath = std::filesystem::path(EG_ENGINE_TEST_ASSET_DIR) / "eg-engine-icon.png";
    Check(eg::LoadImage(pngPath, image, &error), "PNG image loads into CPU RGBA data: " + error);
    Check(image.width > 0 && image.height > 0 &&
          image.rgba.size() == static_cast<std::size_t>(image.width) * image.height * 4U,
          "PNG image output has bounded dimensions and four channels");

    eg::ImageData mipSource;
    mipSource.width = 2;
    mipSource.height = 2;
    mipSource.rgba = {255, 0, 0, 255, 0, 255, 0, 255,
                      0, 0, 255, 255, 255, 255, 255, 255};
    std::vector<eg::ImageMip> mips;
    Check(eg::GenerateMipChain(mipSource, false, mips) && mips.size() == 2 &&
          mips[1].width == 1 && mips[1].height == 1,
          "mip generation produces the complete chain down to 1x1");
    Check(mips[1].rgba[0] == 128 && mips[1].rgba[1] == 128 &&
          mips[1].rgba[2] == 128 && mips[1].rgba[3] == 255,
          "linear mip filtering averages all source texels and keeps opaque alpha");
    Check(eg::GenerateMipChain(mipSource, true, mips) && mips[1].rgba[0] == 188,
          "sRGB color mips average in linear light before encoding");
    eg::ImageData invalidMipSource{};
    Check(!eg::GenerateMipChain(invalidMipSource, false, mips),
          "mip generation rejects invalid image dimensions safely");

    std::array<std::uint8_t, 21> tga{};
    tga[2] = 2;
    tga[12] = 1;
    tga[14] = 1;
    tga[16] = 24;
    tga[17] = 0x20;
    tga[18] = 10;
    tga[19] = 20;
    tga[20] = 230;
    const auto tgaPath = std::filesystem::temp_directory_path() / "eg-engine-image-smoke.tga";
    {
        std::ofstream stream(tgaPath, std::ios::binary | std::ios::trunc);
        stream.write(reinterpret_cast<const char*>(tga.data()),
                     static_cast<std::streamsize>(tga.size()));
    }
    Check(eg::LoadImage(tgaPath, image, &error), "TGA image loads into CPU RGBA data: " + error);
    Check(image.width == 1 && image.height == 1 && image.rgba.size() == 4 &&
          image.rgba[0] == 230 && image.rgba[1] == 20 && image.rgba[2] == 10 &&
          image.rgba[3] == 255,
          "TGA BGR pixels are normalized to four-channel RGBA");

    const auto invalidPath = std::filesystem::temp_directory_path() / "eg-engine-image-smoke-invalid.jpg";
    {
        std::ofstream stream(invalidPath, std::ios::binary | std::ios::trunc);
        stream << "not an image";
    }
    const auto retainedSize = image.rgba.size();
    Check(!eg::LoadImage(invalidPath, image, &error) && !error.empty(),
          "corrupt image input fails safely with an error");
    Check(image.rgba.size() == retainedSize,
          "failed image load leaves the last valid image data unchanged");
    std::error_code ignored;
    std::filesystem::remove(tgaPath, ignored);
    std::filesystem::remove(invalidPath, ignored);
}

void TestMaterialDocumentsAndOrmPacking()
{
    eg::MaterialDocument source;
    source.name = "Rusty \"Steel\"";
    source.material.baseColor = {0.8F, 0.7F, 0.6F};
    source.material.metallic = 0.9F;
    source.material.roughness = 0.35F;
    source.material.emissive = {0.01F, 0.02F, 0.03F};
    source.material.normalScale = 0.75F;
    source.material.occlusionStrength = 0.8F;
    source.material.albedoMap = "textures/albedo map.png";
    source.material.normalMap = "textures/normal.png";
    source.material.ormMap = "textures/orm.png";
    source.roughnessMap = "textures/rough.png";
    source.metallicMap = "textures/metal.png";
    source.aoMap = "textures/ao.png";
    source.material.emissiveMap = "textures/glow.png";

    std::string encoded;
    std::string error;
    Check(eg::SerializeMaterial(source, encoded, &error),
          "material document serializes as versioned .egmat JSON: " + error);
    eg::MaterialDocument decoded;
    Check(eg::DeserializeMaterial(encoded, decoded, &error),
          "material document deserializes through the shared JSON parser: " + error);
    Check(decoded.name == source.name && decoded.material.baseColor == source.material.baseColor &&
          decoded.material.metallic == source.material.metallic &&
          decoded.material.roughness == source.material.roughness &&
          decoded.material.emissive == source.material.emissive &&
          decoded.material.normalScale == source.material.normalScale &&
          decoded.material.occlusionStrength == source.material.occlusionStrength &&
          decoded.material.albedoMap == source.material.albedoMap &&
          decoded.material.normalMap == source.material.normalMap &&
          decoded.material.ormMap == source.material.ormMap &&
          decoded.material.roughnessMap == source.roughnessMap &&
          decoded.material.metallicMap == source.metallicMap &&
          decoded.material.aoMap == source.aoMap &&
          decoded.roughnessMap == source.roughnessMap &&
          decoded.metallicMap == source.metallicMap && decoded.aoMap == source.aoMap &&
          decoded.material.emissiveMap == source.material.emissiveMap,
          ".egmat round-trip preserves PBR values and all texture paths");

    const auto materialPath = std::filesystem::temp_directory_path() / "eg-engine-material-smoke.egmat";
    Check(eg::SaveMaterial(source, materialPath, &error),
          ".egmat file writer saves a material document: " + error);
    eg::MaterialDocument loaded;
    Check(eg::LoadMaterial(materialPath, loaded, &error) && loaded.name == source.name &&
          loaded.material.normalMap == source.material.normalMap && loaded.aoMap == source.aoMap,
          ".egmat file loader restores the saved document: " + error);

    eg::ImageData ao{2, 1, {17, 17, 17, 255, 34, 34, 34, 255}};
    eg::ImageData rough{2, 1, {51, 51, 51, 255, 68, 68, 68, 255}};
    eg::ImageData metal{2, 1, {85, 85, 85, 255, 102, 102, 102, 255}};
    eg::ImageData packed;
    Check(eg::PackOrmImage(&ao, &rough, &metal, 1.0F, 0.35F, 0.9F, packed),
          "ORM packing combines separate grayscale maps");
    Check(packed.width == 2 && packed.height == 1 && packed.rgba[0] == 17 &&
          packed.rgba[1] == 51 && packed.rgba[2] == 85 && packed.rgba[3] == 255 &&
          packed.rgba[4] == 34 && packed.rgba[5] == 68 && packed.rgba[6] == 102,
          "ORM packing uses R=AO, G=roughness and B=metallic");
    Check(eg::PackOrmImage(nullptr, &rough, nullptr, 1.0F, 0.35F, 0.9F, packed) &&
          packed.rgba[0] == 255 && packed.rgba[1] == 51 && packed.rgba[2] == 230,
          "ORM packing uses scalar defaults for absent maps");
    eg::ImageData mismatched{1, 1, {0, 0, 0, 255}};
    const auto retained = packed.rgba;
    Check(!eg::PackOrmImage(&ao, &mismatched, nullptr, 1.0F, 0.5F, 0.0F, packed) &&
          packed.rgba == retained,
          "ORM packing rejects mismatched dimensions without replacing prior output");
    std::error_code ignored;
    std::filesystem::remove(materialPath, ignored);
}

void TestFbxImport()
{
    const std::filesystem::path fixture =
        std::filesystem::path(EG_ENGINE_TEST_DATA_DIR) / "data" / "cube.fbx";
    eg::ModelData model;
    std::string error;
    const bool imported = eg::ImportFbx(fixture, model, &error);
    Check(imported, "cube FBX fixture imports: " + error);
    Check(model.indices.size() == 36, "cube FBX triangulates to 12 triangles");
    Check(model.vertices.size() == 24, "flat-normal cube corners stay split after import");
    std::uint32_t indexedCount = 0;
    for (const eg::SubMesh& subMesh : model.subMeshes) indexedCount += subMesh.indexCount;
    Check(!model.subMeshes.empty() && indexedCount == model.indices.size(),
          "every cube index belongs to exactly one submesh");
    Check(model.importedMaterials.size() == 1, "cube FBX produces one imported material");
    Check(NearlyEqual(model.importedMaterials[0].baseColor.x, 0.1F) &&
          NearlyEqual(model.importedMaterials[0].baseColor.y, 0.2F) &&
          NearlyEqual(model.importedMaterials[0].baseColor.z, 0.3F),
          "FBX diffuse color converts to the PBR base color");
    const float sizeX = model.boundsMax.x - model.boundsMin.x;
    const float sizeY = model.boundsMax.y - model.boundsMin.y;
    const float sizeZ = model.boundsMax.z - model.boundsMin.z;
    Check(sizeX > 0.0F && NearlyEqual(sizeX, sizeY) && NearlyEqual(sizeY, sizeZ),
          "cube bounds form a positive equal-sided box");
    Check(model.boundsMin.x < 0.0F && model.boundsMax.x > 0.0F &&
          model.boundsMin.y < 0.0F && model.boundsMax.y > 0.0F &&
          model.boundsMin.z < 0.0F && model.boundsMax.z > 0.0F,
          "cube bounds straddle the origin");
    bool unitNormals = true;
    for (const eg::MeshVertex& vertex : model.vertices) {
        const float length = std::sqrt(vertex.nx * vertex.nx + vertex.ny * vertex.ny +
                                       vertex.nz * vertex.nz);
        unitNormals = unitNormals && NearlyEqual(length, 1.0F);
    }
    Check(unitNormals, "imported cube normals are unit length");

    eg::ModelData sentinel;
    sentinel.vertices.push_back(eg::MeshVertex{});
    Check(!eg::ImportFbx(fixture.parent_path() / "missing.fbx", sentinel, &error) &&
          sentinel.vertices.size() == 1 && sentinel.indices.empty(),
          "missing FBX files are rejected without touching the output");

    const auto corruptPath = std::filesystem::temp_directory_path() / "eg-engine-corrupt.fbx";
    {
        std::ofstream corrupt(corruptPath, std::ios::binary | std::ios::trunc);
        corrupt << "this is not an fbx file at all";
    }
    Check(!eg::ImportFbx(corruptPath, sentinel, &error) && sentinel.vertices.size() == 1,
          "corrupt FBX input is rejected without crashing");

    const auto emptyPath = std::filesystem::temp_directory_path() / "eg-engine-empty.fbx";
    { std::ofstream empty(emptyPath, std::ios::binary | std::ios::trunc); }
    Check(!eg::ImportFbx(emptyPath, sentinel, &error) && sentinel.vertices.size() == 1,
          "empty FBX input is rejected without crashing");

    std::string fixtureContents;
    {
        std::ifstream fixtureStream(fixture, std::ios::binary);
        fixtureContents.assign(std::istreambuf_iterator<char>(fixtureStream),
                               std::istreambuf_iterator<char>());
    }
    const auto truncatedPath = std::filesystem::temp_directory_path() / "eg-engine-truncated.fbx";
    {
        std::ofstream truncated(truncatedPath, std::ios::binary | std::ios::trunc);
        truncated.write(fixtureContents.data(),
                        static_cast<std::streamsize>((std::min)(std::size_t{128},
                                                                 fixtureContents.size())));
    }
    Check(!eg::ImportFbx(truncatedPath, sentinel, &error) && sentinel.vertices.size() == 1,
          "truncated FBX input is rejected without crashing");

    std::error_code ignored;
    std::filesystem::remove(corruptPath, ignored);
    std::filesystem::remove(emptyPath, ignored);
    std::filesystem::remove(truncatedPath, ignored);
}

void TestSceneSerialization()
{
    eg::Scene source;
    eg::SceneObject& cube = source.AddObject(eg::ObjectType::Cube);
    const std::uint64_t cubeId = cube.id;
    cube.name = "Cube \"one\"\n\xe2\x98\x83";
    cube.transform.position = {-12.25F, 0.125F, 99.0F};
    cube.transform.rotation = {0.5F, -1.0F, 3.14159F};
    cube.transform.scale = {2.0F, 0.5F, 4.0F};
    const std::uint64_t capsuleId = source.AddObject(eg::ObjectType::Capsule).id;
    Check(source.RemoveObject(cubeId), "scene serializer test permits gaps in object IDs");
    const std::uint64_t sphereTemplateId = source.FindOrCreateTemplate(eg::ObjectType::Sphere);
    eg::SceneObject& sphere = *source.FindObject(source.Instantiate(sphereTemplateId));
    source.FindTemplate(sphereTemplateId)->prototype.material.roughness = 0.35F;
    sphere.name = "Sphere\tobject";
    const std::uint64_t sphereId = sphere.id;
    sphere.material.baseColor = {0.1F, 0.4F, 0.8F};
    sphere.material.metallic = 0.75F;
    sphere.material.roughness = 0.25F;
    sphere.material.emissive = {0.05F, 0.1F, 0.2F};
    sphere.material.normalScale = 0.8F;
    sphere.material.occlusionStrength = 0.6F;
    sphere.material.albedoMap = "assets\\textures\\albedo.png";
    sphere.material.normalMap = "assets\\textures\\normal.png";
    sphere.material.ormMap = "assets\\textures\\surface.png";
    sphere.material.roughnessMap = "assets\\textures\\roughness.png";
    sphere.material.metallicMap = "assets\\textures\\metallic.png";
    sphere.material.aoMap = "assets\\textures\\ao.png";
    sphere.material.emissiveMap = "assets\\textures\\emissive.png";
    sphere.material.sourceFile = "materials\\sample.egmat";
    Check(source.SetParent(sphere.id, capsuleId), "scene serializer fixture assigns a hierarchy parent");
    const std::uint64_t planeId = source.AddObject(eg::ObjectType::Plane).id;
    const std::uint64_t cylinderId = source.AddObject(eg::ObjectType::Cylinder).id;

    std::string encoded;
    std::string error;
    Check(eg::SerializeScene(source, encoded, &error), "scene serializes: " + error);
    Check(encoded.find("eg-engine-scene") != std::string::npos, "scene document has a format marker");
    Check(encoded.find("\"version\": 9") != std::string::npos,
          "library masters and links are written as scene format version 9");
    eg::Scene loaded;
    Check(eg::DeserializeScene(encoded, loaded, &error), "scene deserializes: " + error);
    Check(loaded.Objects().size() == 4, "scene round-trip preserves object count");
    Check(loaded.Objects()[0].id == capsuleId, "scene round-trip preserves stable IDs and order");
    Check(loaded.Objects()[1].id == sphereId &&
          loaded.Objects()[1].name == "Sphere\tobject",
          "scene round-trip preserves escaped names");
    Check(loaded.Objects()[1].parentId == capsuleId, "scene round-trip preserves parent IDs");
    Check(loaded.Templates().size() == 1 &&
          loaded.Templates()[0].id == sphereTemplateId &&
          loaded.Templates()[0].prototype.material.roughness == 0.35F &&
          loaded.Objects()[1].templateId == sphereTemplateId,
          "scene round-trip preserves library prototype data and object template links");
    Check(loaded.Objects()[1].material.baseColor.z == 0.8F &&
          loaded.Objects()[1].material.metallic == 0.75F &&
          loaded.Objects()[1].material.roughness == 0.25F &&
          loaded.Objects()[1].material.emissive == eg::Vec3{0.05F, 0.1F, 0.2F} &&
          loaded.Objects()[1].material.normalScale == 0.8F &&
          loaded.Objects()[1].material.occlusionStrength == 0.6F &&
          loaded.Objects()[1].material.albedoMap == "assets\\textures\\albedo.png" &&
          loaded.Objects()[1].material.normalMap == "assets\\textures\\normal.png" &&
          loaded.Objects()[1].material.ormMap == "assets\\textures\\surface.png" &&
          loaded.Objects()[1].material.roughnessMap == "assets\\textures\\roughness.png" &&
          loaded.Objects()[1].material.metallicMap == "assets\\textures\\metallic.png" &&
          loaded.Objects()[1].material.aoMap == "assets\\textures\\ao.png" &&
          loaded.Objects()[1].material.emissiveMap == "assets\\textures\\emissive.png" &&
          loaded.Objects()[1].material.sourceFile == "materials\\sample.egmat",
          "scene round-trip preserves complete PBR material values and texture paths");
    Check(loaded.Objects()[2].type == eg::ObjectType::Plane &&
          loaded.Objects()[3].type == eg::ObjectType::Cylinder,
          "scene round-trip preserves the Plane and Cylinder primitive types");
    Check(loaded.Objects()[2].id == planeId && loaded.Objects()[3].id == cylinderId,
          "new primitive IDs remain stable through serialization");
    const std::uint64_t addedId = loaded.AddObject(eg::ObjectType::Sphere).id;
    Check(addedId > cylinderId, "scene load advances the stable-ID allocator");

    eg::Scene legacy;
    const std::string legacyDocument = R"({"format":"eg-engine-scene","version":1,"objects":[{"id":"8","type":"cube","name":"Legacy","transform":{"position":[0,0,0],"rotation":[0,0,0],"scale":[1,1,1]}}]})";
    Check(eg::DeserializeScene(legacyDocument, legacy, &error),
          "version 1 scenes remain loadable after the version 4 material schema");
    Check(legacy.Objects()[0].material.roughness == 0.5F && legacy.Objects()[0].parentId == 0,
          "legacy scenes receive default material and root hierarchy values");

    const std::string versionTwoDocument = R"({"format":"eg-engine-scene","version":2,"objects":[{"id":"9","type":"cube","name":"Legacy v2","parentId":"0","transform":{"position":[0,0,0],"rotation":[0,0,0],"scale":[1,1,1]}}]})";
    Check(eg::DeserializeScene(versionTwoDocument, legacy, &error) &&
          legacy.Objects()[0].material.baseColor == eg::Material{}.baseColor,
          "version 2 scenes load with default PBR material values");

    const std::string versionThreeDocument = R"({"format":"eg-engine-scene","version":3,"objects":[{"id":"10","type":"cube","name":"Legacy v3","parentId":"0","transform":{"position":[0,0,0],"rotation":[0,0,0],"scale":[1,1,1]},"material":{"color":[0.4,0.5,0.6],"roughness":0.3}}]})";
    Check(eg::DeserializeScene(versionThreeDocument, legacy, &error) &&
          legacy.Objects()[0].material.baseColor == eg::Vec3{0.4F, 0.5F, 0.6F} &&
          legacy.Objects()[0].material.metallic == 0.0F &&
          legacy.Objects()[0].material.roughness == 0.3F,
          "version 3 color and roughness migrate into PBR base color defaults");

    Check(!eg::DeserializeScene(R"({"format":"eg-engine-scene","version":4,"objects":[{"id":"11","type":"cube","name":"Invalid","parentId":"0","transform":{"position":[0,0,0],"rotation":[0,0,0],"scale":[1,1,1]},"material":{"baseColor":[1,1,1],"metallic":1.5,"roughness":0.5,"emissive":[0,0,0],"normalScale":1,"occlusionStrength":1,"albedoMap":"","normalMap":"","ormMap":"","emissiveMap":"","sourceFile":""}}]})",
          legacy, &error), "scene format version 4 rejects metallic values outside the unit interval");

    const std::size_t originalCount = loaded.Objects().size();
    Check(!eg::DeserializeScene(R"({"format":"eg-engine-scene","version":1,"objects":[{"id":"2","id":"2"}]})", loaded, &error),
          "duplicate JSON keys are rejected");
    Check(loaded.Objects().size() == originalCount, "failed load leaves the previous scene unchanged");
    Check(!eg::DeserializeScene(R"({"format":"eg-engine-scene","version":99,"objects":[]})", loaded, &error),
          "unsupported scene format versions are rejected");

    eg::Scene versionFour;
    const std::string defaultMaterial =
        R"("material":{"baseColor":[0.28,0.62,0.92],"metallic":0,"roughness":0.5,"emissive":[0,0,0],"normalScale":1,"occlusionStrength":1,"albedoMap":"","normalMap":"","ormMap":"","roughnessMap":"","metallicMap":"","aoMap":"","emissiveMap":"","sourceFile":""})";
    const std::string versionFourDocument =
        R"({"format":"eg-engine-scene","version":4,"objects":[{"id":"11","type":"cube","name":"V4 Cube","parentId":"0","transform":{"position":[0,0,0],"rotation":[0,0,0],"scale":[1,1,1]},)" +
        defaultMaterial + "}] }";
    Check(eg::DeserializeScene(versionFourDocument, versionFour, &error) &&
          versionFour.Templates().empty() && versionFour.Objects()[0].templateId == 0,
          "version 4 scenes load with an empty library and no template links");

    const std::string spherePrototype =
        R"({"id":"1","templateId":"0","type":"sphere","name":"Sphere","parentId":"0","transform":{"position":[0,0,0],"rotation":[0,0,0],"scale":[1,1,1]},)" +
        defaultMaterial + "}";
    const std::string templateEntry =
        R"({"id":"41","name":"Sphere","prototype":)" + spherePrototype + "}";
    const std::string versionFiveDocument =
        R"({"format":"eg-engine-scene","version":5,"objects":[{"id":"7","templateId":"41","type":"sphere","name":"Sphere 1","parentId":"0","transform":{"position":[0,0,0],"rotation":[0,0,0],"scale":[1,1,1]},)" +
        defaultMaterial + R"(}],"templates":[)" + templateEntry + "]}";
    eg::Scene versionFive;
    Check(eg::DeserializeScene(versionFiveDocument, versionFive, &error) &&
          versionFive.Templates().size() == 1 && versionFive.Templates()[0].id == 41 &&
          versionFive.Objects()[0].templateId == 41,
          "version 5 scenes restore library masters and instance links");
    Check(versionFive.FindOrCreateTemplate(eg::ObjectType::Sphere) == 41,
          "loading a library reuses its default-shape master instead of duplicating it");
    Check(versionFive.FindOrCreateTemplate(eg::ObjectType::Cube) > 41,
          "template IDs allocated after a load never reuse loaded master IDs");

    eg::Scene missingTemplateTarget;
    missingTemplateTarget.AddObject(eg::ObjectType::Cube);
    const std::string missingTemplateDocument =
        R"({"format":"eg-engine-scene","version":5,"objects":[{"id":"7","templateId":"99","type":"sphere","name":"Orphan","parentId":"0","transform":{"position":[0,0,0],"rotation":[0,0,0],"scale":[1,1,1]},)" +
        defaultMaterial + R"(}],"templates":[]})";
    Check(!eg::DeserializeScene(missingTemplateDocument, missingTemplateTarget, &error) &&
          missingTemplateTarget.Objects().size() == 1 && missingTemplateTarget.Templates().empty(),
          "objects referencing a missing library template are rejected without touching the scene");

    const std::string duplicateTemplateDocument =
        R"({"format":"eg-engine-scene","version":5,"objects":[],"templates":[)" +
        templateEntry + "," + templateEntry + "]}";
    Check(!eg::DeserializeScene(duplicateTemplateDocument, missingTemplateTarget, &error) &&
          missingTemplateTarget.Objects().size() == 1,
          "duplicate library template IDs are rejected without touching the scene");

    eg::Scene monotonicTarget;
    for (int index = 0; index < 6; ++index) monotonicTarget.AddObject(eg::ObjectType::Cube);
    for (const eg::SceneObject& object : std::vector<eg::SceneObject>(monotonicTarget.Objects()))
        monotonicTarget.RemoveObject(object.id);
    Check(eg::DeserializeScene(R"({"format":"eg-engine-scene","version":1,"objects":[{"id":"3","type":"cube","name":"Small","transform":{"position":[0,0,0],"rotation":[0,0,0],"scale":[1,1,1]}}]})",
                               monotonicTarget, &error) &&
          monotonicTarget.AddObject(eg::ObjectType::Sphere).id > 6,
          "object ID allocation stays monotonic across scene loads");

    const auto path = std::filesystem::temp_directory_path() / "eg-engine-scene-smoke.egscene";
    Check(eg::SaveScene(source, path, &error), "scene saves atomically to disk: " + error);
    eg::Scene fromFile;
    Check(eg::LoadScene(path, fromFile, &error), "scene loads from disk: " + error);
    Check(fromFile.Objects().size() == source.Objects().size(), "file round-trip preserves object count");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

} // namespace

int main()
{
    TestSceneSerialization();
    TestEditorCameraMouseDirection();
    TestFixedTimestep();
    TestRuntimeSession();
    TestRecentScenes();
    TestEditorInputGuards();
    TestFrameTimeProfiler();
    TestSceneHierarchy();
    TestObjectTypeNames();
    TestSceneDuplicate();
    TestObjectTemplates();
    TestModelObjects();
    TestScriptPaths();
    TestScriptSerialization();
    TestScriptEditsAreUndoable();
    TestWorldMatrix();
    TestViewportGroundIntersection();
    TestModelBoundsAndPicking();
    TestImageLoading();
    TestMaterialDocumentsAndOrmPacking();
    TestFbxImport();

    eg::Scene scene;
    Check(scene.Objects().empty(), "new scenes start empty");

    const std::uint64_t firstId = scene.AddObject(eg::ObjectType::Cube).id;
    const eg::SceneObject* first = scene.FindObject(firstId);
    Check(first != nullptr, "newly created object can be found by ID");
    Check(first->name == "Cube 1", "cube receives its first default name");
    Check(first->transform.position.x == 0.0F && first->transform.position.y == 0.0F &&
              first->transform.position.z == 0.0F,
          "new object position defaults to the origin");
    Check(first->transform.scale.x == 1.0F && first->transform.scale.y == 1.0F &&
              first->transform.scale.z == 1.0F,
          "new object scale defaults to unit scale");

    const std::uint64_t secondId = scene.AddObject(eg::ObjectType::Capsule).id;
    Check(secondId != firstId, "scene object IDs are unique");
    Check(scene.FindObject(firstId) != nullptr, "adding an object preserves earlier IDs");
    Check(scene.FindObject(secondId)->name == "Capsule 1", "capsule receives its first default name");

    eg::SceneObject* second = scene.FindObject(secondId);
    second->transform.position = {1.25F, -2.5F, 3.75F};
    second->transform.rotation = {0.1F, 0.2F, 0.3F};
    second->transform.scale = {2.0F, 0.5F, 4.0F};
    Check(NearlyEqual(scene.FindObject(secondId)->transform.position.y, -2.5F),
          "transform position values are retained");
    Check(NearlyEqual(scene.FindObject(secondId)->transform.rotation.z, 0.3F),
          "transform rotation values are retained");
    Check(NearlyEqual(scene.FindObject(secondId)->transform.scale.x, 2.0F),
          "transform scale values are retained");

    Check(scene.RemoveObject(firstId), "existing object can be removed");
    Check(scene.FindObject(firstId) == nullptr, "removed ID no longer resolves");
    Check(scene.FindObject(secondId) != nullptr, "removing one object preserves other IDs");
    const std::uint64_t thirdId = scene.AddObject(eg::ObjectType::Cube).id;
    Check(thirdId > secondId, "IDs remain monotonic after removal");
    Check(!scene.RemoveObject(firstId), "removing a missing ID reports failure");

    eg::editor::EditorHistory history;
    eg::SceneObject* historyObject = scene.FindObject(secondId);
    const eg::Transform before = historyObject->transform;
    eg::Transform after = before;
    after.position = {9.0F, 8.0F, 7.0F};
    historyObject->transform = after;
    history.Push({{secondId, before}}, {{secondId, after}});
    Check(history.Undo(scene), "transform history undoes a recorded edit");
    Check(NearlyEqual(scene.FindObject(secondId)->transform.position.x, before.position.x),
          "undo restores the original transform");
    Check(history.Redo(scene), "transform history redoes an undone edit");
    Check(NearlyEqual(scene.FindObject(secondId)->transform.position.x, after.position.x),
          "redo restores the edited transform");

    const eg::editor::SceneSnapshot beforeDelete = scene.Objects();
    Check(scene.RemoveObject(secondId), "snapshot history test deletes an object");
    const eg::editor::SceneSnapshot afterDelete = scene.Objects();
    history.PushSceneSnapshot(beforeDelete, afterDelete);
    Check(history.Undo(scene), "scene snapshot history undoes object deletion");
    Check(scene.FindObject(secondId) != nullptr, "undo restores deleted object identity");
    Check(history.Redo(scene), "scene snapshot history redoes object deletion");
    Check(scene.FindObject(secondId) == nullptr, "redo reapplies object deletion");

    const eg::editor::SceneSnapshot beforeCreate = scene.Objects();
    const std::uint64_t createdId = scene.AddObject(eg::ObjectType::Sphere).id;
    history.PushSceneSnapshot(beforeCreate, scene.Objects());
    Check(history.Undo(scene), "scene snapshot history undoes object creation");
    Check(scene.FindObject(createdId) == nullptr, "undo removes the created object");
    Check(history.Redo(scene), "scene snapshot history redoes object creation");
    Check(scene.FindObject(createdId) != nullptr, "redo restores the created object");

    eg::SceneObject* edited = scene.FindObject(createdId);
    const eg::SceneObject beforeEdit = *edited;
    edited->name = "Edited Sphere";
    edited->transform.position = {4.0F, 5.0F, 6.0F};
    history.PushObjectEdit(beforeEdit, *edited);
    Check(history.Undo(scene), "object edit history undoes property edits");
    Check(scene.FindObject(createdId)->name == beforeEdit.name,
          "property undo restores object name");
    Check(NearlyEqual(scene.FindObject(createdId)->transform.position.x,
                      beforeEdit.transform.position.x),
          "property undo restores object transform");
    Check(history.Redo(scene), "object edit history redoes property edits");
    Check(scene.FindObject(createdId)->name == "Edited Sphere",
          "property redo restores edited name");
    const eg::SceneObject beforeMaterialEdit = *scene.FindObject(createdId);
    scene.FindObject(createdId)->material.albedoMap = "textures/new-albedo.png";
    history.PushObjectEdit(beforeMaterialEdit, *scene.FindObject(createdId));
    Check(history.Undo(scene) && scene.FindObject(createdId)->material.albedoMap.empty(),
          "material texture slot replacement is undoable");
    Check(history.Redo(scene) &&
          scene.FindObject(createdId)->material.albedoMap == "textures/new-albedo.png",
          "material texture slot replacement is redoable");

    const eg::SceneObject beforeTemplateEdit = *scene.FindObject(createdId);
    const std::uint64_t historyTemplateId = scene.FindOrCreateTemplate(eg::ObjectType::Sphere);
    scene.FindObject(createdId)->templateId = historyTemplateId;
    history.PushObjectEdit(beforeTemplateEdit, *scene.FindObject(createdId));
    Check(history.Undo(scene) &&
          scene.FindObject(createdId)->templateId == beforeTemplateEdit.templateId,
          "template link edits are undoable");
    Check(history.Redo(scene) && scene.FindObject(createdId)->templateId == historyTemplateId,
          "template link edits are redoable");

    eg::Scene libraryScene;
    eg::editor::EditorHistory libraryHistory;
    const std::uint64_t libraryTemplateId = libraryScene.FindOrCreateTemplate(eg::ObjectType::Cube);
    const eg::editor::SceneSnapshot beforeInstance = libraryScene.Objects();
    const std::uint64_t instanceId = libraryScene.Instantiate(libraryTemplateId);
    libraryHistory.PushSceneSnapshot(beforeInstance, libraryScene.Objects());
    Check(libraryHistory.Undo(libraryScene) && libraryScene.FindObject(instanceId) == nullptr,
          "snapshot undo removes a created library instance");
    Check(libraryScene.FindTemplate(libraryTemplateId) != nullptr,
          "undoing instance creation keeps the append-only library master");
    Check(libraryHistory.Redo(libraryScene) &&
          libraryScene.FindObject(instanceId) != nullptr &&
          libraryScene.FindObject(instanceId)->templateId == libraryTemplateId,
          "snapshot redo restores the instance with its template link");

    std::cout << "Scene smoke tests passed.\n";
    return EXIT_SUCCESS;
}
