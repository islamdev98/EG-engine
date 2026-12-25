#include <eg/editor/EditorHistory.hpp>

#include <eg/engine/AngleMath.hpp>
#include <eg/engine/CursorLockPolicy.hpp>
#include <eg/engine/EventCatalog.hpp>
#include <eg/engine/EventNumeric.hpp>
#include <eg/engine/EventRuntime.hpp>
#include <eg/engine/EventSheet.hpp>
#include <eg/engine/Expression.hpp>
#include <eg/engine/MaterialProperties.hpp>
#include <eg/engine/MaterialQuery.hpp>
#include <eg/engine/ObjectMetrics.hpp>
#include <eg/engine/ProjectSerializer.hpp>
#include <eg/engine/RayMath.hpp>
#include <eg/engine/RuntimeSession.hpp>
#include <eg/engine/Scene.hpp>
#include <eg/engine/SceneRuntime.hpp>
#include <eg/engine/SceneSerializer.hpp>
#include <eg/engine/StringExpression.hpp>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <new>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {
std::size_t g_allocationCount = 0;
bool g_countAllocations = false;
} // namespace

// Counts heap allocations while the zero-allocation runtime test runs.
void* operator new(const std::size_t size)
{
    if (g_countAllocations)
        ++g_allocationCount;
    if (void* pointer = std::malloc(size == 0 ? 1 : size))
        return pointer;
    throw std::bad_alloc();
}
void* operator new[](const std::size_t size) { return ::operator new(size); }
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }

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
    return std::abs(left - right) <= 1.0e-4F;
}

void TestEnumNames()
{
    for (std::size_t index = 0; index < static_cast<std::size_t>(eg::CompareOp::Count); ++index) {
        const auto value = static_cast<eg::CompareOp>(index);
        Check(eg::CompareOpFromString(eg::ToString(value)) == value,
              "every compare op round trips through its stable name");
    }
    for (std::size_t index = 0; index < static_cast<std::size_t>(eg::ModifyOp::Count); ++index) {
        const auto value = static_cast<eg::ModifyOp>(index);
        Check(eg::ModifyOpFromString(eg::ToString(value)) == value,
              "every modify op round trips through its stable name");
    }
    for (std::size_t index = 0; index < static_cast<std::size_t>(eg::ObjectProperty::Count);
         ++index) {
        const auto value = static_cast<eg::ObjectProperty>(index);
        Check(eg::ObjectPropertyFromString(eg::ToString(value)) == value,
              "every object property round trips through its stable name");
    }
    for (std::size_t index = 0; index < static_cast<std::size_t>(eg::ConditionKind::Count);
         ++index) {
        const auto value = static_cast<eg::ConditionKind>(index);
        Check(eg::ConditionKindFromString(eg::ToString(value)) == value,
              "every condition kind round trips through its stable name");
    }
    for (std::size_t index = 0; index < static_cast<std::size_t>(eg::ActionKind::Count);
         ++index) {
        const auto value = static_cast<eg::ActionKind>(index);
        Check(eg::ActionKindFromString(eg::ToString(value)) == value,
              "every action kind round trips through its stable name");
    }

    Check(eg::ToString(eg::CompareOp::LessEqual) == "<=", "compare ops use their symbol form");
    Check(eg::ToString(eg::ModifyOp::Multiply) == "*", "modify ops use their symbol form");
    Check(eg::ToString(eg::ObjectProperty::PositionY) == "position_y",
          "object properties use lowercase snake names");
    Check(!eg::ConditionKindFromString("not_a_kind").has_value(),
          "unknown condition kinds are rejected");
    Check(!eg::ObjectPropertyFromString("PositionY").has_value(),
          "enum names are case-sensitive in the file format");
}

void TestIdsAreUniqueAndNeverReused()
{
    eg::EventSheet sheet;
    Check(sheet.events.empty() && sheet.nextId == 1, "a new sheet is empty and ids start at 1");

    eg::Event* first = sheet.AddEvent();
    Check(first != nullptr, "the first event is added");
    const std::uint64_t firstEventId = first->id;
    eg::Event* second = sheet.AddEvent();
    Check(second != nullptr, "the second event is added");
    Check(firstEventId != second->id, "event ids are unique");
    const std::uint64_t secondEventId = second->id;

    eg::Condition* condition = sheet.AddCondition(firstEventId);
    eg::Action* action = sheet.AddAction(firstEventId);
    Check(condition != nullptr && action != nullptr, "conditions and actions are added");
    const std::uint64_t conditionId = condition->id;
    const std::uint64_t actionId = action->id;
    Check(conditionId != actionId && conditionId != firstEventId,
          "row ids share one unique sequence with event ids");

    Check(sheet.RemoveEvent(firstEventId), "removing an event succeeds");
    Check(!sheet.RemoveEvent(firstEventId), "removing it twice fails");

    eg::Event* third = sheet.AddEvent();
    Check(third != nullptr, "a new event can be added after removals");
    Check(third->id != firstEventId && third->id != secondEventId && third->id != conditionId &&
              third->id != actionId,
          "ids are never reused after removal");
}

void TestRowsAndDuplicates()
{
    eg::EventSheet sheet;
    eg::Event* source = sheet.AddEvent();
    Check(source != nullptr, "source event is added");
    const std::uint64_t sourceId = source->id;

    eg::Condition* condition = sheet.AddCondition(sourceId);
    condition->kind = eg::ConditionKind::KeyPressed;
    condition->key = eg::KeyCode::W;
    condition->value = "5";
    const std::uint64_t conditionId = condition->id;
    eg::Action* action = sheet.AddAction(sourceId);
    action->kind = eg::ActionKind::SetPosition;
    action->args = {"1", "2", "3"};
    const std::uint64_t actionId = action->id;

    eg::Event* duplicate = sheet.DuplicateEvent(sourceId);
    Check(duplicate != nullptr, "duplicating an event succeeds");
    Check(duplicate->id != sourceId, "the duplicated event gets a fresh id");
    Check(duplicate->conditions.size() == 1 && duplicate->actions.size() == 1,
          "the duplicated event keeps its rows");
    Check(duplicate->conditions[0].id != conditionId,
          "duplicated conditions get fresh ids");
    Check(duplicate->actions[0].id != actionId, "duplicated actions get fresh ids");
    Check(duplicate->conditions[0].kind == eg::ConditionKind::KeyPressed &&
              duplicate->conditions[0].key == eg::KeyCode::W &&
              duplicate->conditions[0].value == "5",
          "the duplicated condition keeps its content");
    Check(duplicate->actions[0].kind == eg::ActionKind::SetPosition &&
              duplicate->actions[0].args == std::vector<std::string>{"1", "2", "3"},
          "the duplicated action keeps its content");

    eg::Condition* duplicateCondition = sheet.DuplicateCondition(sourceId, conditionId);
    Check(duplicateCondition != nullptr && duplicateCondition->id != conditionId,
          "duplicating a condition gives it a fresh id");
    eg::Action* duplicateAction = sheet.DuplicateAction(sourceId, actionId);
    Check(duplicateAction != nullptr && duplicateAction->id != actionId,
          "duplicating an action gives it a fresh id");
    Check(sheet.FindEvent(sourceId)->conditions.size() == 2,
          "duplicated rows stay inside their event");

    Check(sheet.RemoveCondition(sourceId, conditionId), "removing a condition succeeds");
    Check(!sheet.RemoveCondition(sourceId, conditionId), "removing it twice fails");
    Check(sheet.RemoveAction(sourceId, actionId), "removing an action succeeds");
}

void TestRowOrder()
{
    eg::EventSheet sheet;
    eg::Event* first = sheet.AddEvent();
    const std::uint64_t firstId = first->id;
    eg::Event* second = sheet.AddEvent();
    const std::uint64_t secondId = second->id;

    Check(sheet.MoveEvent(secondId, -1), "an event moves up");
    Check(sheet.events[0].id == secondId && sheet.events[1].id == firstId,
          "moving up swaps the order");
    Check(!sheet.MoveEvent(secondId, -1), "moving past the top fails");
    Check(sheet.MoveEvent(secondId, 1), "an event moves down");
    Check(sheet.events[0].id == firstId && sheet.events[1].id == secondId,
          "moving down restores the order");

    const std::uint64_t conditionA = sheet.AddCondition(firstId)->id;
    const std::uint64_t conditionB = sheet.AddCondition(firstId)->id;
    Check(sheet.MoveCondition(firstId, conditionB, -1), "a condition moves up");
    Check(sheet.FindEvent(firstId)->conditions[0].id == conditionB,
          "conditions keep the requested order");
    Check(sheet.FindEvent(firstId)->conditions[1].id == conditionA,
          "the other condition shifts down");
}

void TestSceneOwnsSheet()
{
    eg::Scene scene;
    Check(scene.Events().events.empty(), "a new scene has an empty event sheet");

    scene.AddObject(eg::ObjectType::Cube);
    eg::Event* event = scene.Events().AddEvent();
    Check(event != nullptr, "the scene's sheet accepts events");
    const std::uint64_t eventId = event->id;
    scene.Events().AddCondition(eventId)->kind = eg::ConditionKind::KeyJustPressed;

    eg::Scene copy = scene;
    Check(copy.Events() == scene.Events(), "copying a scene copies its event sheet");

    copy.Events().AddEvent();
    Check(scene.Events().events.size() == 1,
          "editing the copy leaves the original sheet untouched");
    Check(copy.Events().events.size() == 2, "the copy's sheet grew");
    Check(copy.Events().events[0].conditions[0].kind == eg::ConditionKind::KeyJustPressed,
          "the copied sheet keeps the row content");

    eg::EventSheet replacement;
    replacement.AddEvent();
    scene.SetEventSheet(replacement);
    Check(scene.Events() == replacement, "the scene sheet can be replaced wholesale");
}

void TestStructureRevision()
{
    eg::Scene scene;
    const std::uint64_t initial = scene.StructureRevision();
    const std::uint64_t cube = scene.AddObject(eg::ObjectType::Cube).id;
    Check(scene.StructureRevision() > initial, "adding an object bumps the structure revision");

    std::uint64_t revision = scene.StructureRevision();
    Check(scene.FindObject(cube) != nullptr && scene.StructureRevision() == revision,
          "lookups do not bump the revision");

    const std::uint64_t sphere = scene.AddObject(eg::ObjectType::Sphere).id;
    revision = scene.StructureRevision();
    Check(scene.SetParent(sphere, cube) && scene.StructureRevision() > revision,
          "reparenting bumps the revision");
    revision = scene.StructureRevision();
    Check(scene.DuplicateObject(cube) != 0 && scene.StructureRevision() > revision,
          "duplicating bumps the revision");
    revision = scene.StructureRevision();
    Check(scene.RemoveObject(cube) && scene.StructureRevision() > revision,
          "removing bumps the revision");

    revision = scene.StructureRevision();
    std::vector<eg::SceneObject> objects = scene.Objects();
    Check(scene.ReplaceObjects(std::move(objects)) && scene.StructureRevision() > revision,
          "replacing the object list bumps the revision");
    revision = scene.StructureRevision();
    Check(scene.AddDirectionalLight() != 0 && scene.StructureRevision() > revision,
          "adding a light bumps the revision");

    const std::uint64_t templateId = scene.FindOrCreateTemplate(eg::ObjectType::Cube);
    revision = scene.StructureRevision();
    Check(scene.Instantiate(templateId) != 0 && scene.StructureRevision() > revision,
          "instantiating a template bumps the revision");
}

void TestLimits()
{
    eg::EventSheet sheet;
    eg::Event* event = sheet.AddEvent();
    Check(event != nullptr, "the limit event exists");
    const std::uint64_t eventId = event->id;

    for (std::size_t index = 0; index < eg::EventSheet::MaxConditionsPerEvent; ++index)
        Check(sheet.AddCondition(eventId) != nullptr, "conditions below the limit are accepted");
    Check(sheet.AddCondition(eventId) == nullptr, "the condition limit is enforced");

    for (std::size_t index = 0; index < eg::EventSheet::MaxActionsPerEvent; ++index)
        Check(sheet.AddAction(eventId) != nullptr, "actions below the limit are accepted");
    Check(sheet.AddAction(eventId) == nullptr, "the action limit is enforced");
    Check(sheet.DuplicateCondition(eventId,
                                   sheet.FindEvent(eventId)->conditions.front().id) == nullptr,
          "duplicating a condition fails at the limit");

    eg::EventSheet many;
    for (std::size_t index = 0; index < eg::EventSheet::MaxEvents; ++index)
        Check(many.AddEvent() != nullptr, "events below the limit are accepted");
    Check(many.AddEvent() == nullptr, "the event limit is enforced");
    Check(many.DuplicateEvent(many.events.front().id) == nullptr,
          "duplicating an event fails at the limit");
}

void TestEventSheetSerialization()
{
    std::string error;
    eg::Scene scene;
    eg::Event* event = scene.Events().AddEvent();
    const std::uint64_t eventId = event->id;
    eg::Condition* condition = scene.Events().AddCondition(eventId);
    condition->kind = eg::ConditionKind::KeyPressed;
    condition->key = eg::KeyCode::W;
    condition->negate = true;
    condition->value = "10";
    const std::uint64_t conditionId = condition->id;
    eg::Action* action = scene.Events().AddAction(eventId);
    action->kind = eg::ActionKind::ObjectNumber;
    action->objectId = 7;
    action->property = eg::ObjectProperty::PositionY;
    action->modify = eg::ModifyOp::Add;
    action->args = {"5 * TimeDelta"};
    action->localAxis = 1;
    const std::uint64_t actionId = action->id;

    std::string document;
    Check(eg::SerializeScene(scene, document, &error), "a scene with events serializes: " + error);
    const std::string withEvents = document;
    Check(document.find("eventSheet") != std::string::npos, "a non-empty sheet is written");
    Check(document.find("\"version\": 20") != std::string::npos,
          "scene documents are version 12");

    eg::Scene loaded;
    Check(eg::DeserializeScene(withEvents, loaded, &error),
          "the document loads back: " + error);
    Check(loaded.Events() == scene.Events(), "the event sheet round trips identically");
    Check(loaded.Events().events[0].id == eventId &&
              loaded.Events().events[0].conditions[0].id == conditionId &&
              loaded.Events().events[0].actions[0].id == actionId,
          "event and row ids survive the round trip");

    eg::Scene empty;
    Check(eg::SerializeScene(empty, document, &error), "an empty scene serializes");
    Check(document.find("eventSheet") == std::string::npos, "an empty sheet is not written");

    const std::string version11 = "\"version\": 20";
    const auto versionPosition = document.find(version11);
    Check(versionPosition != std::string::npos, "the version field is found");
    document.replace(versionPosition, version11.size(), "\"version\": 10");
    eg::Scene v10Scene;
    v10Scene.Events().AddEvent();
    Check(eg::DeserializeScene(document, v10Scene, &error),
          "a v10 document still loads: " + error);
    Check(v10Scene.Events().events.empty(), "a v10 document loads with an empty sheet");

    const auto withReplacement = [](std::string text, const std::string& from,
                                    const std::string& to) {
        const auto position = text.find(from);
        Check(position != std::string::npos, "test fixture contains " + from);
        text.replace(position, from.size(), to);
        return text;
    };

    {
        eg::Scene rejected;
        const std::string badType =
            withReplacement(withEvents, "\"type\": \"key_pressed\"", "\"type\": \"nonsense\"");
        Check(!eg::DeserializeScene(badType, rejected, &error),
              "an unknown condition type is rejected");
        Check(error.find("nonsense") != std::string::npos,
              "the error names the unknown type");
    }
    {
        eg::Scene rejected;
        const std::string badKey =
            withReplacement(withEvents, "\"key\": \"W\"", "\"key\": \"NoSuchKey\"");
        Check(!eg::DeserializeScene(badKey, rejected, &error), "an unknown key is rejected");
    }
    {
        eg::Scene rejected;
        const std::string badOp =
            withReplacement(withEvents, "\"op\": \"=\"", "\"op\": \"~\"");
        Check(!eg::DeserializeScene(badOp, rejected, &error),
              "an unknown compare operator is rejected");
    }
    {
        eg::Scene rejected;
        const std::string oversized =
            withReplacement(withEvents, "\"value\": \"10\"",
                            "\"value\": \"" +
                                std::string(eg::EventSheet::MaxExpressionLength + 1, 'a') + "\"");
        Check(!eg::DeserializeScene(oversized, rejected, &error),
              "an oversized expression is rejected");
    }
    {
        eg::EventSheet sheet;
        sheet.events.resize(1);
        sheet.events[0].id = 5;
        sheet.nextId = 5;
        Check(!eg::ValidateEventSheet(sheet, &error),
              "the id counter must be ahead of every stored id");
        sheet.nextId = 6;
        Check(eg::ValidateEventSheet(sheet, &error), "a consistent sheet validates");
    }
}

void TestEventSheetProjectRoundTrip()
{
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "eg_engine_event_project_test";
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    std::filesystem::create_directories(root, ignored);
    Check(!ignored, "the event project test folder can be created");

    eg::Scene first;
    eg::Event* firstEvent = first.Events().AddEvent();
    first.Events().AddCondition(firstEvent->id)->kind = eg::ConditionKind::KeyJustPressed;

    eg::Scene second;
    eg::Event* secondEvent = second.Events().AddEvent();
    eg::Action* secondAction = second.Events().AddAction(secondEvent->id);
    secondAction->kind = eg::ActionKind::MoveLocal;
    secondAction->args = {"1", "2"};

    std::string error;
    std::string document;
    eg::Project project;
    project.manifestPath = root / "Events.egproj";
    project.name = "Events";
    project.engineVersion = std::string(eg::kEngineVersion);
    project.created = "2026-12-15T00:00:00Z";
    project.modified = project.created;
    Check(eg::SerializeScene(first, document, &error), "scene 1 serializes: " + error);
    project.scenes.push_back({"Scene 1", document, {}});
    Check(eg::SerializeScene(second, document, &error), "scene 2 serializes: " + error);
    project.scenes.push_back({"Scene 2", document, {}});

    Check(eg::SaveProject(project, &error), "the project with event sheets saves: " + error);
    eg::Project loaded;
    Check(eg::LoadProject(project.manifestPath, loaded, &error),
          "the project with event sheets loads: " + error);
    Check(loaded.scenes.size() == 2, "both scenes are embedded in the manifest");

    eg::Scene loadedFirst;
    eg::Scene loadedSecond;
    Check(eg::DeserializeScene(loaded.scenes[0].document, loadedFirst, &error),
          "scene 1 document loads: " + error);
    Check(eg::DeserializeScene(loaded.scenes[1].document, loadedSecond, &error),
          "scene 2 document loads: " + error);
    Check(loadedFirst.Events() == first.Events(), "scene 1 keeps its own sheet");
    Check(loadedSecond.Events() == second.Events(), "scene 2 keeps its own sheet");
    Check(loadedFirst.Events() != loadedSecond.Events(),
          "the two scenes keep different sheets");

    std::filesystem::remove_all(root, ignored);
}

float EvaluateText(const std::string_view text, const eg::ExpressionEnvironment& environment = {})
{
    eg::CompiledExpression expression;
    eg::ExpressionError error;
    Check(eg::CompileExpression(text, {}, expression, &error),
          "expression compiles: " + std::string(text));
    return eg::EvaluateExpression(expression, environment);
}

float ReadTestObject(void* context, const std::uint64_t object, const eg::ObjectProperty property)
{
    auto* readings =
        static_cast<std::vector<std::pair<std::uint64_t, eg::ObjectProperty>>*>(context);
    readings->emplace_back(object, property);
    return 42.5F;
}

std::uint64_t ResolveTestObject(void* context, const std::string_view name)
{
    const auto* names =
        static_cast<const std::vector<std::pair<std::string, std::uint64_t>>*>(context);
    for (const auto& [candidate, id] : *names) {
        if (candidate == name)
            return id;
    }
    return 0;
}

void TestExpressions()
{
    Check(NearlyEqual(EvaluateText("2 + 3 * 4"), 14.0F),
          "multiplication binds tighter than addition");
    Check(NearlyEqual(EvaluateText("(2 + 3) * 4"), 20.0F), "parentheses override precedence");
    Check(NearlyEqual(EvaluateText("2 ^ 3 ^ 2"), 512.0F), "power is right associative");
    Check(NearlyEqual(EvaluateText("-2 ^ 2"), -4.0F), "power binds tighter than unary minus");
    Check(NearlyEqual(EvaluateText("2 ^ -1"), 0.5F), "a unary sign works in the exponent");
    Check(NearlyEqual(EvaluateText("10 % 3"), 1.0F), "modulo works");
    Check(NearlyEqual(EvaluateText("1e2 + 1"), 101.0F), "scientific notation is accepted");
    Check(NearlyEqual(EvaluateText("+5"), 5.0F), "a unary plus is accepted");
    Check(NearlyEqual(EvaluateText("pi"), 3.14159265F), "pi is available");
    Check(NearlyEqual(EvaluateText("tau"), 6.28318531F), "tau is available");
    Check(NearlyEqual(EvaluateText("e"), 2.71828183F), "e is available");

    Check(NearlyEqual(EvaluateText("abs(-3)"), 3.0F), "abs works");
    Check(NearlyEqual(EvaluateText("sign(-5)"), -1.0F), "sign works");
    Check(NearlyEqual(EvaluateText("sqrt(9)"), 3.0F), "sqrt works");
    Check(NearlyEqual(EvaluateText("pow(2, 10)"), 1024.0F), "pow works");
    Check(NearlyEqual(EvaluateText("exp(0)"), 1.0F), "exp works");
    Check(NearlyEqual(EvaluateText("ln(e)"), 1.0F), "ln works");
    Check(NearlyEqual(EvaluateText("log10(100)"), 2.0F), "log10 works");
    Check(NearlyEqual(EvaluateText("sin(90)"), 1.0F), "sin takes degrees");
    Check(NearlyEqual(EvaluateText("cos(180)"), -1.0F), "cos takes degrees");
    Check(NearlyEqual(EvaluateText("tan(45)"), 1.0F), "tan takes degrees");
    Check(NearlyEqual(EvaluateText("asin(1)"), 90.0F), "asin returns degrees");
    Check(NearlyEqual(EvaluateText("acos(0)"), 90.0F), "acos returns degrees");
    Check(NearlyEqual(EvaluateText("atan(1)"), 45.0F), "atan returns degrees");
    Check(NearlyEqual(EvaluateText("atan2(0, 1)"), 0.0F), "atan2 takes y then x");
    Check(NearlyEqual(EvaluateText("floor(2.9)"), 2.0F), "floor works");
    Check(NearlyEqual(EvaluateText("ceil(2.1)"), 3.0F), "ceil works");
    Check(NearlyEqual(EvaluateText("round(2.5)"), 3.0F), "round works");
    Check(NearlyEqual(EvaluateText("trunc(-2.9)"), -2.0F), "trunc works");
    Check(NearlyEqual(EvaluateText("frac(2.75)"), 0.75F), "frac works");
    Check(NearlyEqual(EvaluateText("min(3, 5)"), 3.0F), "min works");
    Check(NearlyEqual(EvaluateText("max(3, 5)"), 5.0F), "max works");
    Check(NearlyEqual(EvaluateText("clamp(5, 0, 3)"), 3.0F), "clamp works");
    Check(NearlyEqual(EvaluateText("lerp(0, 10, 0.5)"), 5.0F), "lerp works");
    Check(NearlyEqual(EvaluateText("mod(7, 4)"), 3.0F), "mod works");
    Check(NearlyEqual(EvaluateText("deg(pi)"), 180.0F), "deg converts radians to degrees");
    Check(NearlyEqual(EvaluateText("rad(180)"), 3.14159265F),
          "rad converts degrees to radians");
    Check(NearlyEqual(EvaluateText("wrap180(190)"), -170.0F),
          "wrap180 keeps angles in [-180, 180)");
    Check(NearlyEqual(EvaluateText("wrap360(-90)"), 270.0F),
          "wrap360 keeps angles in [0, 360)");
    Check(NearlyEqual(EvaluateText("angleDiff(170, -170)"), 20.0F),
          "angleDiff takes the short way across the seam");
    Check(NearlyEqual(EvaluateText("angleLerp(10, 20, 0.5)"), 15.0F),
          "angleLerp interpolates along the short arc");
    Check(NearlyEqual(EvaluateText("angleLerp(170, -170, 0.5)"), -180.0F),
          "angleLerp wraps its result");
    Check(NearlyEqual(EvaluateText("azimuth(0, 5)"), 90.0F),
          "azimuth measures from +X toward +Z");
    Check(NearlyEqual(EvaluateText("azimuth(10, 0)"), 0.0F), "azimuth of +X is zero");
    Check(NearlyEqual(EvaluateText("elevation(0, 5, 0)"), 90.0F),
          "elevation of straight up is 90");
    Check(NearlyEqual(EvaluateText("elevation(1, 1, 0)"), 45.0F),
          "elevation is the angle above the XZ plane");

    std::uint64_t randomState = 12345;
    eg::ExpressionEnvironment randomEnvironment;
    randomEnvironment.randomState = &randomState;
    const float firstRandom = EvaluateText("random(0, 10)", randomEnvironment);
    const float secondRandom = EvaluateText("random(0, 10)", randomEnvironment);
    Check(firstRandom >= 0.0F && firstRandom <= 10.0F && secondRandom >= 0.0F &&
              secondRandom <= 10.0F,
          "random stays inside its range");
    Check(randomState != 12345, "the caller's random state advances");
    const float integerRandom = EvaluateText("randomInt(1, 6)", randomEnvironment);
    Check(integerRandom >= 1.0F && integerRandom <= 6.0F &&
              integerRandom == std::floor(integerRandom),
          "randomInt returns a whole number in range");

    eg::ExpressionEnvironment timed;
    timed.timeDelta = 0.016F;
    timed.timeElapsed = 2.5F;
    timed.tickCount = 7;
    Check(NearlyEqual(EvaluateText("TimeDelta", timed), 0.016F), "TimeDelta is available");
    Check(NearlyEqual(EvaluateText("timeelapsed", timed), 2.5F),
          "context names are case-insensitive");
    Check(NearlyEqual(EvaluateText("TickCount", timed), 7.0F), "TickCount is available");

    std::vector<std::pair<std::uint64_t, eg::ObjectProperty>> readings;
    eg::ExpressionEnvironment objects;
    objects.readObject = ReadTestObject;
    objects.objectContext = &readings;
    Check(NearlyEqual(EvaluateText("obj(12).Y", objects), 42.5F),
          "object values read through the environment");
    Check(readings.size() == 1 && readings[0].first == 12 &&
              readings[0].second == eg::ObjectProperty::PositionY,
          "the object id and property reach the reader");
    readings.clear();
    Check(NearlyEqual(EvaluateText("obj(3).width", objects), 42.5F),
          "stable property names are accepted");
    Check(readings.size() == 1 && readings[0].second == eg::ObjectProperty::Width,
          "the stable name maps to the right property");

    std::vector<std::pair<std::string, std::uint64_t>> names{{"My Cube", 7}, {"Ball", 9}};
    eg::ExpressionContext nameContext;
    nameContext.resolveObject = ResolveTestObject;
    nameContext.objectContext = &names;
    eg::CompiledExpression named;
    eg::ExpressionError error;
    Check(eg::CompileExpression("\"My Cube\".X", nameContext, named, &error) &&
              named.code.size() == 1 && named.code[0].object == 7,
          "a quoted object name resolves to its id");
    Check(eg::CompileExpression("Ball.Y", nameContext, named, &error) &&
              named.code.size() == 1 && named.code[0].object == 9,
          "a bare object name resolves to its id");
    Check(!eg::CompileExpression("Ghost.X", nameContext, named, &error),
          "an unknown object name is rejected");

    eg::CompiledExpression folded;
    Check(eg::CompileExpression("2 * pi * 3", {}, folded, &error) && folded.isConstant &&
              folded.code.size() == 1,
          "constant sub-expressions fold to a single push");
    Check(NearlyEqual(folded.constantValue, 6.0F * 3.14159265F),
          "the folded value is correct");
    Check(eg::CompileExpression("random(1, 2) + 1", {}, folded, &error) &&
              !folded.isConstant,
          "random is never folded");

    const auto errorOf = [](const std::string_view text) {
        eg::CompiledExpression expression;
        eg::ExpressionError parseError;
        Check(!eg::CompileExpression(text, {}, expression, &parseError),
              "expression is rejected: " + std::string(text));
        Check(!parseError.message.empty() && parseError.column != 0,
              "the error carries a message and a column");
        return parseError.message;
    };
    Check(errorOf("1 +").find("end") != std::string::npos,
          "a trailing operator reports the missing operand");
    Check(errorOf("foo").find("foo") != std::string::npos,
          "an unknown name is reported by name");
    Check(errorOf("(1").find(")") != std::string::npos, "a missing parenthesis is reported");
    Check(errorOf("random(1)").find("2 arguments") != std::string::npos,
          "an arity error names the expected count");
    Check(errorOf("obj(1).Nope").find("Nope") != std::string::npos,
          "an unknown property is reported by name");
    Check(errorOf("sin(1, 2)").find(")") != std::string::npos,
          "too many arguments are reported");
    Check(errorOf("1/0").find("Division by zero") != std::string::npos,
          "a constant division by zero is a parse error");
    Check(errorOf("0/0").find("Division by zero") != std::string::npos,
          "0/0 is a parse error");
    Check(errorOf("5 % 0").find("Division by zero") != std::string::npos,
          "a constant modulo by zero is a parse error");
    Check(errorOf("mod(1, 0)").find("Division by zero") != std::string::npos,
          "mod by a constant zero is a parse error");
    Check(errorOf("1e999").find("too large") != std::string::npos,
          "an overflowing literal is reported as too large");
    Check(errorOf("obj(1).depthrp").find("did you mean 'Depth'") != std::string::npos,
          "an unknown property suggests the closest one");
    Check(errorOf("timedelt").find("did you mean 'TimeDelta'") != std::string::npos,
          "an unknown name suggests the closest one");
    Check(errorOf("sqr(4)").find("did you mean 'sqrt'") != std::string::npos,
          "an unknown function suggests the closest one");

    {
        eg::CompiledExpression expression;
        eg::ExpressionError parseError;
        const std::string longText = std::string(100000, '1') + " + 1";
        Check(!eg::CompileExpression(longText, {}, expression, &parseError),
              "a very long expression is rejected");
    }
    {
        eg::CompiledExpression expression;
        eg::ExpressionError parseError;
        const std::string nested = std::string(5000, '(') + "1" + std::string(5000, ')');
        Check(!eg::CompileExpression(nested, {}, expression, &parseError),
              "deep nesting is rejected");
    }
    {
        eg::CompiledExpression expression;
        eg::ExpressionError parseError;
        // Must terminate and leave the parser in a safe state, whatever it
        // decides about the input.
        (void)eg::CompileExpression("))( 1 +^ \"obj( ) % \"", {}, expression, &parseError);
        Check(true, "garbage input returns without crashing");
    }

    eg::ExpressionEnvironment nanEnvironment;
    nanEnvironment.readObject = [](void*, std::uint64_t, eg::ObjectProperty) {
        return std::numeric_limits<float>::quiet_NaN();
    };
    const float notANumber = EvaluateText("sqrt(obj(1).X)", nanEnvironment);
    Check(std::isnan(notANumber), "an invalid function result is NaN instead of crashing");
}

void TestExpressionNames()
{
    eg::Scene scene;
    const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
    const std::uint64_t sphereId = scene.AddObject(eg::ObjectType::Sphere).id;
    Check(scene.FindObject(cubeId)->name == "Cube 1", "the first cube is named Cube 1");

    std::string stored;
    std::string error;
    Check(eg::ToStorageForm("\"Cube 1\".Y + \"Sphere 1\".X", scene, stored, &error),
          "display names convert to storage form: " + error);
    Check(stored == "obj(" + std::to_string(cubeId) + ").Y + obj(" +
              std::to_string(sphereId) + ").X",
          "object names become ids");
    Check(eg::ToDisplayForm(stored, scene) == "\"Cube 1\".Y + \"Sphere 1\".X",
          "ids become quoted display names");
    std::string restorage;
    Check(eg::ToStorageForm(eg::ToDisplayForm(stored, scene), scene, restorage, &error) &&
              restorage == stored,
          "display and storage forms round trip");

    Check(eg::ToDisplayForm("obj(999).Y", scene) == "obj(999).Y",
          "an unknown id stays in storage form");
    Check(eg::ToDisplayForm("sin(30) + 1", scene) == "sin(30) + 1",
          "plain math is untouched");

    scene.FindObject(cubeId)->name = "Shared";
    scene.FindObject(sphereId)->name = "Shared";
    Check(!eg::ToStorageForm("Shared.X", scene, stored, &error),
          "an ambiguous object name is rejected");
    Check(error.find("several objects") != std::string::npos,
          "the ambiguity error explains the problem");
    Check(!eg::ToStorageForm("Ghost.X", scene, stored, &error),
          "an unknown object name is rejected");
}

bool FakeModelBounds(void* context, const eg::SceneObject&, eg::Vec3& minimum,
                     eg::Vec3& maximum)
{
    const auto* extents = static_cast<const eg::Vec3*>(context);
    minimum = {-extents->x, -extents->y, -extents->z};
    maximum = *extents;
    return true;
}

// Eight-corner reference for the world axis-aligned box.
void ReferenceWorldBounds(const eg::SceneObject& object, const eg::BoundsProvider& provider,
                          eg::Vec3& minimum, eg::Vec3& maximum)
{
    eg::Vec3 localMinimum{};
    eg::Vec3 localMaximum{};
    Check(eg::LocalBounds(object, provider, localMinimum, localMaximum),
          "reference local bounds");
    const eg::Mat3 rotation = eg::RotationMatrix(object.transform.rotation);
    minimum = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
               std::numeric_limits<float>::max()};
    maximum = {-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
               -std::numeric_limits<float>::max()};
    for (int corner = 0; corner < 8; ++corner) {
        eg::Vec3 local{
            (corner & 1) != 0 ? localMaximum.x : localMinimum.x,
            (corner & 2) != 0 ? localMaximum.y : localMinimum.y,
            (corner & 4) != 0 ? localMaximum.z : localMinimum.z,
        };
        local.x *= object.transform.scale.x;
        local.y *= object.transform.scale.y;
        local.z *= object.transform.scale.z;
        const eg::Vec3 rotated = eg::RotateVector(rotation, local);
        const eg::Vec3 world{
            object.transform.position.x + rotated.x,
            object.transform.position.y + rotated.y,
            object.transform.position.z + rotated.z,
        };
        minimum.x = (std::min)(minimum.x, world.x);
        minimum.y = (std::min)(minimum.y, world.y);
        minimum.z = (std::min)(minimum.z, world.z);
        maximum.x = (std::max)(maximum.x, world.x);
        maximum.y = (std::max)(maximum.y, world.y);
        maximum.z = (std::max)(maximum.z, world.z);
    }
}

void TestObjectMetrics()
{
    const eg::BoundsProvider noProvider;

    eg::SceneObject cube;
    cube.type = eg::ObjectType::Cube;
    cube.transform.position = {10.0F, 0.0F, 0.0F};
    cube.transform.scale = {2.0F, 2.0F, 2.0F};
    eg::DerivedObject bounds;
    Check(eg::WorldBounds(cube, noProvider, bounds), "cube world bounds exist");
    Check(NearlyEqual(bounds.center.x, 10.0F) && NearlyEqual(bounds.center.y, 0.0F) &&
              NearlyEqual(bounds.halfExtents.x, 1.0F) &&
              NearlyEqual(bounds.halfExtents.y, 1.0F),
          "world bounds follow position and scale");
    Check(NearlyEqual(bounds.minimum.x, 9.0F) && NearlyEqual(bounds.maximum.x, 11.0F),
          "the world box is centered on the object");

    float width = 0.0F;
    float height = 0.0F;
    Check(eg::ReadObjectProperty(cube, eg::ObjectProperty::Width, noProvider, width) &&
              NearlyEqual(width, 2.0F),
          "width is the local extent times scale");
    Check(eg::ReadObjectProperty(cube, eg::ObjectProperty::Height, noProvider, height) &&
              NearlyEqual(height, 2.0F),
          "height is the local extent times scale");
    Check(eg::ReadObjectProperty(cube, eg::ObjectProperty::Scale, noProvider, width) &&
              NearlyEqual(width, 2.0F),
          "scale reads the average of the axes");
    Check(eg::WriteObjectProperty(cube, eg::ObjectProperty::Width, eg::ModifyOp::Set, 4.0F,
                                  noProvider),
          "width can be written");
    Check(eg::ReadObjectProperty(cube, eg::ObjectProperty::Width, noProvider, width) &&
              NearlyEqual(width, 4.0F),
          "the written width reads back");
    Check(NearlyEqual(cube.transform.scale.x, 4.0F), "writing width rewrites the scale axis");
    cube.transform.scale = {2.0F, 2.0F, 2.0F};

    eg::SceneObject rotated = cube;
    rotated.transform.rotation = {30.0F, 45.0F, 60.0F};
    rotated.transform.scale = {2.0F, 3.0F, 0.5F};
    eg::DerivedObject rotatedBounds;
    Check(eg::WorldBounds(rotated, noProvider, rotatedBounds), "rotated world bounds exist");
    eg::Vec3 referenceMinimum{};
    eg::Vec3 referenceMaximum{};
    ReferenceWorldBounds(rotated, noProvider, referenceMinimum, referenceMaximum);
    Check(NearlyEqual(rotatedBounds.minimum.x, referenceMinimum.x) &&
              NearlyEqual(rotatedBounds.minimum.y, referenceMinimum.y) &&
              NearlyEqual(rotatedBounds.minimum.z, referenceMinimum.z) &&
              NearlyEqual(rotatedBounds.maximum.x, referenceMaximum.x) &&
              NearlyEqual(rotatedBounds.maximum.y, referenceMaximum.y) &&
              NearlyEqual(rotatedBounds.maximum.z, referenceMaximum.z),
          "the fast world box matches the eight-corner reference");

    const eg::Vec3 savedRotation = rotated.transform.rotation;
    const eg::Vec3 savedScale = rotated.transform.scale;
    float centerX = 0.0F;
    Check(eg::ReadObjectProperty(rotated, eg::ObjectProperty::CenterX, noProvider, centerX),
          "center x can be read");
    const float targetCenter = centerX + 3.0F;
    Check(eg::WriteObjectProperty(rotated, eg::ObjectProperty::CenterX, eg::ModifyOp::Set,
                                  targetCenter, noProvider),
          "center x can be written");
    Check(eg::ReadObjectProperty(rotated, eg::ObjectProperty::CenterX, noProvider, centerX) &&
              NearlyEqual(centerX, targetCenter),
          "the written center reads back");
    Check(rotated.transform.rotation == savedRotation && rotated.transform.scale == savedScale,
          "setting the center leaves rotation and scale alone");

    eg::SceneObject plane;
    plane.type = eg::ObjectType::Plane;
    Check(!eg::WriteObjectProperty(plane, eg::ObjectProperty::Height, eg::ModifyOp::Set, 1.0F,
                                   noProvider),
          "a plane has no height to scale");

    eg::SceneObject light;
    light.type = eg::ObjectType::DirectionalLight;
    Check(!eg::WorldBounds(light, noProvider, bounds), "lights have no world bounds");
    Check(!eg::ReadObjectProperty(light, eg::ObjectProperty::CenterX, noProvider, centerX),
          "light center reads are refused");

    eg::Vec3 modelExtents{2.0F, 4.0F, 6.0F};
    eg::BoundsProvider modelProvider;
    modelProvider.context = &modelExtents;
    modelProvider.read = FakeModelBounds;
    eg::SceneObject model;
    model.type = eg::ObjectType::Model;
    eg::Vec3 modelMinimum{};
    eg::Vec3 modelMaximum{};
    Check(eg::LocalBounds(model, modelProvider, modelMinimum, modelMaximum) &&
              NearlyEqual(modelMaximum.x, 2.0F) && NearlyEqual(modelMinimum.z, -6.0F),
          "model bounds come from the provider");
    Check(eg::LocalBounds(model, noProvider, modelMinimum, modelMaximum) &&
              NearlyEqual(modelMaximum.x, 0.5F),
          "models fall back to unit bounds without a provider");

    eg::SceneObject other = cube;
    other.transform.position = {13.0F, 4.0F, 0.0F};
    Check(NearlyEqual(eg::DistanceBetween(cube, other, noProvider), 5.0F),
          "distance is measured center to center in 3D");
    float squared = 0.0F;
    Check(eg::DistanceSquaredBetween(cube, other, noProvider, squared) &&
              NearlyEqual(squared, 25.0F),
          "the squared distance avoids a square root");

    eg::DerivedCache cache;
    cache.Reset(1);
    cube.transform.position = {1.0F, 0.0F, 0.0F};
    Check(NearlyEqual(cache.Get(0, cube, noProvider).center.x, 1.0F),
          "the derived cache computes on first use");
    cube.transform.position = {5.0F, 0.0F, 0.0F};
    Check(NearlyEqual(cache.Get(0, cube, noProvider).center.x, 1.0F),
          "the cache serves the stored value until invalidated");
    cache.Invalidate(0);
    Check(NearlyEqual(cache.Get(0, cube, noProvider).center.x, 5.0F),
          "invalidating recomputes the derived data");
}

void TestDirectionalLightEvents()
{
    const eg::BoundsProvider noProvider;
    eg::SceneObject light;
    light.type = eg::ObjectType::DirectionalLight;
    eg::DirectionalLight& settings = light.directionalLight;

    // Every light number reads its field.
    settings.intensity = 2.5F;
    settings.color = {0.25F, 0.5F, 0.75F};
    settings.shadowStrength = 0.4F;
    settings.shadowBias = 0.02F;
    float value = 0.0F;
    Check(eg::ReadObjectProperty(light, eg::ObjectProperty::LightIntensity, noProvider, value) &&
              NearlyEqual(value, 2.5F), "light intensity reads from the light");
    Check(eg::ReadObjectProperty(light, eg::ObjectProperty::LightColorR, noProvider, value) &&
              NearlyEqual(value, 0.25F) &&
              eg::ReadObjectProperty(light, eg::ObjectProperty::LightColorG, noProvider, value) &&
              NearlyEqual(value, 0.5F) &&
              eg::ReadObjectProperty(light, eg::ObjectProperty::LightColorB, noProvider, value) &&
              NearlyEqual(value, 0.75F),
          "the color channels read from the light color");
    Check(eg::ReadObjectProperty(light, eg::ObjectProperty::LightShadowStrength, noProvider,
                                 value) && NearlyEqual(value, 0.4F),
          "the shadow strength reads from the light");
    Check(eg::ReadObjectProperty(light, eg::ObjectProperty::LightShadowBias, noProvider,
                                 value) && NearlyEqual(value, 0.02F),
          "the shadow bias reads from the light");

    // Writes clamp to the documented ranges and say when they did.
    bool clamped = false;
    Check(eg::WriteObjectProperty(light, eg::ObjectProperty::LightIntensity, eg::ModifyOp::Set,
                                  1.0e9F, noProvider, &clamped) && clamped &&
              NearlyEqual(settings.intensity, 16.0F),
          "intensity clamps at 16");
    Check(eg::WriteObjectProperty(light, eg::ObjectProperty::LightIntensity, eg::ModifyOp::Set,
                                  -5.0F, noProvider, &clamped) && clamped &&
              NearlyEqual(settings.intensity, 0.0F),
          "intensity clamps at 0");
    Check(eg::WriteObjectProperty(light, eg::ObjectProperty::LightColorG, eg::ModifyOp::Set,
                                  2.0F, noProvider) && NearlyEqual(settings.color.y, 1.0F),
          "a color channel clamps at 1");
    Check(eg::WriteObjectProperty(light, eg::ObjectProperty::LightShadowBias, eg::ModifyOp::Set,
                                  1.0F, noProvider) && NearlyEqual(settings.shadowBias, 0.1F),
          "the shadow bias clamps at 0.1");
    Check(eg::WriteObjectProperty(light, eg::ObjectProperty::LightIntensity, eg::ModifyOp::Set,
                                  3.0F, noProvider, &clamped) && !clamped,
          "an in-range write is not reported as clamped");

    // Modifications combine with the current value.
    settings.intensity = 2.0F;
    Check(eg::WriteObjectProperty(light, eg::ObjectProperty::LightIntensity, eg::ModifyOp::Add,
                                  3.0F, noProvider) && NearlyEqual(settings.intensity, 5.0F),
          "add modifies the intensity");
    Check(eg::WriteObjectProperty(light, eg::ObjectProperty::LightIntensity,
                                  eg::ModifyOp::Multiply, 2.0F, noProvider) &&
              NearlyEqual(settings.intensity, 10.0F),
          "multiply modifies the intensity");

    // Invalid results leave the value unchanged.
    const float before = settings.intensity;
    Check(!eg::WriteObjectProperty(light, eg::ObjectProperty::LightIntensity,
                                   eg::ModifyOp::Divide, 0.0F, noProvider),
          "dividing a light value by zero is refused");
    Check(!eg::WriteObjectProperty(light, eg::ObjectProperty::LightIntensity, eg::ModifyOp::Set,
                                   std::numeric_limits<float>::quiet_NaN(), noProvider),
          "a NaN light write is refused");
    Check(NearlyEqual(settings.intensity, before), "refused light writes leave the value");

    // Non-light objects never see the unused light member.
    eg::SceneObject cube;
    cube.type = eg::ObjectType::Cube;
    Check(!eg::ReadObjectProperty(cube, eg::ObjectProperty::LightIntensity, noProvider, value),
          "a cube has no light intensity");
    Check(!eg::WriteObjectProperty(cube, eg::ObjectProperty::LightIntensity, eg::ModifyOp::Set,
                                   1.0F, noProvider),
          "a cube cannot write a light intensity");

    // An event writes the light and another event's expression reads it.
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::EventSheet& sheet = scene.Events();
        eg::Event* event = sheet.AddEvent();
        eg::Action* setIntensity = sheet.AddAction(event->id);
        setIntensity->kind = eg::ActionKind::ObjectNumber;
        setIntensity->objectId = lightId;
        setIntensity->property = eg::ObjectProperty::LightIntensity;
        setIntensity->modify = eg::ModifyOp::Set;
        setIntensity->args = {"4"};
        eg::Event* reader = sheet.AddEvent();
        eg::Condition* readBack = sheet.AddCondition(reader->id);
        readBack->kind = eg::ConditionKind::ObjectNumber;
        readBack->objectId = cubeId;
        readBack->property = eg::ObjectProperty::PositionX;
        readBack->compare = eg::CompareOp::Less;
        readBack->value = "obj(" + std::to_string(lightId) + ").LightIntensity";
        eg::Action* fire = sheet.AddAction(reader->id);
        fire->kind = eg::ActionKind::ObjectNumber;
        fire->objectId = cubeId;
        fire->property = eg::ObjectProperty::PositionX;
        fire->modify = eg::ModifyOp::Set;
        fire->args = {"7"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(lightId)->directionalLight.intensity, 4.0F),
              "an event writes the light intensity");
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 7.0F),
              "an expression reads the light intensity");
    }

    // The row survives save/load.
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* condition = scene.Events().AddCondition(event->id);
        condition->kind = eg::ConditionKind::ObjectNumber;
        condition->objectId = lightId;
        condition->property = eg::ObjectProperty::LightShadowBias;
        condition->compare = eg::CompareOp::Less;
        condition->value = "0.05";
        condition->key = eg::KeyCode::W; // existing sheet validation rule
        std::string document;
        std::string error;
        Check(eg::SerializeScene(scene, document, &error), "a light row serializes: " + error);
        eg::Scene loaded;
        Check(eg::DeserializeScene(document, loaded, &error), "a light row loads: " + error);
        Check(loaded.Events() == scene.Events(), "the light row round trips");
    }

    // Stop restores the edit scene.
    {
        eg::Scene edit;
        const std::uint64_t lightId = edit.AddDirectionalLight();
        eg::Event* event = edit.Events().AddEvent();
        eg::Action* action = edit.Events().AddAction(event->id);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = lightId;
        action->property = eg::ObjectProperty::LightIntensity;
        action->modify = eg::ModifyOp::Set;
        action->args = {"9"};
        const float editValue = edit.FindObject(lightId)->directionalLight.intensity;
        eg::RuntimeSession session;
        session.Start(edit);
        eg::EventRuntime runtime;
        runtime.Start(*session.RuntimeScene(), {});
        session.Advance(1.0 / 30.0, [&runtime](eg::Scene& runtimeScene, double) {
            runtime.Tick(runtimeScene, 1.0F / 60.0F, eg::InputSnapshot{});
        });
        Check(NearlyEqual(session.RuntimeScene()->FindObject(lightId)->directionalLight.intensity,
                          9.0F),
              "the runtime scene applies the light action");
        session.Stop();
        Check(NearlyEqual(edit.FindObject(lightId)->directionalLight.intensity, editValue),
              "Stop keeps the edit light unchanged");
    }
}

void TestDirectionalLightStateRows()
{
    // Every scenario gets its own runtime: changing a row after Start does
    // not recompile the sheet (the structure revision is unchanged).
    const auto run = [](eg::Scene& scene) {
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
    };

    // Color: set with per-channel clamping.
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        eg::DirectionalLight& light = scene.FindObject(lightId)->directionalLight;
        light.color = {0.5F, 0.5F, 0.5F};
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetLightColor;
        action->objectId = lightId;
        action->args = {"0.25", "2", "0.75"};
        run(scene);
        Check(NearlyEqual(light.color.x, 0.25F) && NearlyEqual(light.color.y, 1.0F) &&
                  NearlyEqual(light.color.z, 0.75F),
              "the light color is set and each channel is clamped");
    }
    // Color is all-or-nothing: one non-finite channel writes nothing.
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        eg::DirectionalLight& light = scene.FindObject(lightId)->directionalLight;
        light.color = {0.5F, 0.5F, 0.5F};
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetLightColor;
        action->objectId = lightId;
        action->args = {"0.1", "0.2",
                        "1/(obj(" + std::to_string(lightId) + ").X - obj(" +
                            std::to_string(lightId) + ").X)"};
        run(scene);
        Check(light.color == eg::Vec3{0.5F, 0.5F, 0.5F},
              "a non-finite color channel writes no channel");
    }
    // Enabled: off, on, and toggle twice.
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        eg::DirectionalLight& light = scene.FindObject(lightId)->directionalLight;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetLightEnabled;
        action->objectId = lightId;
        action->mode = 0;
        run(scene);
        Check(!light.enabled, "the light can be turned off");
    }
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        eg::DirectionalLight& light = scene.FindObject(lightId)->directionalLight;
        light.enabled = false;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetLightEnabled;
        action->objectId = lightId;
        action->mode = 1;
        run(scene);
        Check(light.enabled, "the light can be turned on");
    }
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        eg::DirectionalLight& light = scene.FindObject(lightId)->directionalLight;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetLightEnabled;
        action->objectId = lightId;
        action->mode = 2;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(!light.enabled, "toggle turns the light off");
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(light.enabled, "a second toggle turns it back on");
    }
    // Shadows toggle and quality.
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        eg::DirectionalLight& light = scene.FindObject(lightId)->directionalLight;
        light.shadowsEnabled = true;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetLightShadowsEnabled;
        action->objectId = lightId;
        action->mode = 0;
        run(scene);
        Check(!light.shadowsEnabled, "the light shadows can be turned off");
    }
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        eg::DirectionalLight& light = scene.FindObject(lightId)->directionalLight;
        light.shadowQuality = eg::ShadowQuality::Medium;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetLightShadowQuality;
        action->objectId = lightId;
        action->mode = 2;
        run(scene);
        Check(light.shadowQuality == eg::ShadowQuality::High, "the shadow quality is set");
    }
    // Conditions: enabled (NOT), shadows, quality.
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::DirectionalLight& light = scene.FindObject(lightId)->directionalLight;
        light.enabled = false;
        light.shadowsEnabled = false;
        light.shadowQuality = eg::ShadowQuality::Low;
        eg::EventSheet& sheet = scene.Events();
        eg::Event* event = sheet.AddEvent();
        eg::Condition* condition = sheet.AddCondition(event->id);
        condition->kind = eg::ConditionKind::LightEnabled;
        condition->objectId = lightId;
        condition->negate = true;
        eg::Action* action = sheet.AddAction(event->id);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = cubeId;
        action->property = eg::ObjectProperty::PositionX;
        action->modify = eg::ModifyOp::Add;
        action->args = {"1"};
        run(scene);
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 1.0F),
              "NOT light enabled fires for a disabled light");
        light.enabled = true;
        condition->negate = false;
        condition->kind = eg::ConditionKind::LightShadowsEnabled;
        run(scene);
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 1.0F),
              "light shadows enabled is false");
        condition->kind = eg::ConditionKind::LightShadowQuality;
        condition->mode = 0;
        run(scene);
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 2.0F),
              "the shadow quality condition matches the light");
    }
    // Missing or non-light objects never fire, even under NOT.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        for (const std::uint64_t objectId : {cubeId, std::uint64_t{999}}) {
            eg::EventSheet& sheet = scene.Events();
            eg::Event* event = sheet.AddEvent();
            eg::Condition* condition = sheet.AddCondition(event->id);
            condition->kind = eg::ConditionKind::LightEnabled;
            condition->objectId = objectId;
            condition->negate = true;
            eg::Action* action = sheet.AddAction(event->id);
            action->kind = eg::ActionKind::ObjectNumber;
            action->objectId = cubeId;
            action->property = eg::ObjectProperty::PositionX;
            action->modify = eg::ModifyOp::Add;
            action->args = {"1"};
        }
        run(scene);
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 0.0F),
              "a light condition on a missing or non-light object never fires, even under NOT");
    }
    // Serialization round trip.
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* condition = scene.Events().AddCondition(event->id);
        condition->kind = eg::ConditionKind::LightShadowQuality;
        condition->objectId = lightId;
        condition->mode = 1;
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetLightColor;
        action->objectId = lightId;
        action->args = {"0.1", "0.2", "0.3"};
        std::string document;
        std::string error;
        Check(eg::SerializeScene(scene, document, &error), "the light rows serialize: " + error);
        eg::Scene loaded;
        Check(eg::DeserializeScene(document, loaded, &error), "the light rows load: " + error);
        Check(loaded.Events() == scene.Events(), "the light rows round trip");
    }
    // An invalid mode is rejected by validation (what the loader runs).
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetLightShadowQuality;
        action->objectId = lightId;
        action->mode = 3;
        std::string error;
        Check(!eg::ValidateEventSheet(scene.Events(), &error),
              "an out-of-range light mode is rejected");
        Check(!error.empty(), "the rejection has a reason");
        action->mode = 2;
        Check(eg::ValidateEventSheet(scene.Events(), &error),
              "the valid light mode passes");
    }
}

void TestCreateObjectActionModel()
{
    eg::Scene scene;
    const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
    eg::Event* event = scene.Events().AddEvent();
    eg::Action* action = scene.Events().AddAction(event->id);
    action->kind = eg::ActionKind::CreateObject;
    action->objectId = cubeId;
    action->args = {"1", "2", "3"};
    Check(eg::ActionArgumentCount(action->kind) == 3,
          "creating an object takes X, Y and Z");
    Check(!eg::ToString(eg::ActionKind::CreateObject).empty(),
          "the create action has a stable name");
    std::string document;
    std::string error;
    Check(eg::SerializeScene(scene, document, &error), "a create action serializes: " + error);
    eg::Scene loaded;
    Check(eg::DeserializeScene(document, loaded, &error), "a create action loads: " + error);
    Check(loaded.Events() == scene.Events(), "the create action round trips");
}

void TestCreateObjectRuntime()
{
    // A creation appends a copy at the position with a new id, without a
    // structure revision bump.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->transform.rotation = {10.0F, 20.0F, 30.0F};
        const std::uint64_t revision = scene.StructureRevision();
        const std::size_t objectCount = scene.Objects().size();
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::CreateObject;
        action->objectId = cubeId;
        action->args = {"1", "2", "3"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.Objects().size() == objectCount + 1,
              "the create action appends one object");
        Check(scene.StructureRevision() == revision,
              "creating does not bump the structure revision");
        const eg::SceneObject& instance = scene.Objects().back();
        Check(instance.id != cubeId, "the instance has a new id");
        Check(instance.type == eg::ObjectType::Cube, "the instance copies the type");
        Check(instance.transform.position == eg::Vec3{1.0F, 2.0F, 3.0F},
              "the instance is at the requested position");
        Check(instance.transform.rotation == scene.FindObject(cubeId)->transform.rotation,
              "the instance copies the rotation");
    }
    // Lights are never created; a missing source or a NaN position creates
    // nothing.
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::EventSheet& sheet = scene.Events();
        const auto addCreate = [&sheet](const std::uint64_t sourceId,
                                        std::vector<std::string> args) {
            eg::Event* event = sheet.AddEvent();
            eg::Action* action = sheet.AddAction(event->id);
            action->kind = eg::ActionKind::CreateObject;
            action->objectId = sourceId;
            action->args = std::move(args);
        };
        addCreate(lightId, {"0", "0", "0"});
        addCreate(999999, {"0", "0", "0"});
        addCreate(cubeId, {"1/(obj(" + std::to_string(cubeId) + ").X - obj(" +
            std::to_string(cubeId) + ").X)", "0", "0"});
        const std::size_t objectCount = scene.Objects().size();
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.Objects().size() == objectCount,
              "lights, missing sources and NaN positions create nothing");
    }
    // The limit is 1000 live instances.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::CreateObject;
        action->objectId = cubeId;
        action->args = {"0", "0", "0"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        for (int tick = 0; tick < 1005; ++tick)
            runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.Objects().size() == 1 + eg::kMaxRuntimeInstances,
              "the create limit is 1000 live instances");
    }
    // The instances live in the runtime scene only.
    {
        eg::Scene edit;
        const std::uint64_t cubeId = edit.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = edit.Events().AddEvent();
        eg::Action* action = edit.Events().AddAction(event->id);
        action->kind = eg::ActionKind::CreateObject;
        action->objectId = cubeId;
        action->args = {"0", "0", "0"};
        eg::RuntimeSession session;
        session.Start(edit);
        eg::EventRuntime runtime;
        runtime.Start(*session.RuntimeScene(), {});
        session.Advance(1.0 / 30.0, [&runtime](eg::Scene& runtimeScene, double) {
            runtime.Tick(runtimeScene, 1.0F / 60.0F, eg::InputSnapshot{});
        });
        Check(session.RuntimeScene()->Objects().size() == edit.Objects().size() + 2,
              "the runtime scene gets the instances");
        session.Stop();
        Check(edit.Objects().size() == 1, "the edit scene never gets the instances");
    }
}

void TestCreateObjectRedirect()
{
    eg::Scene scene;
    const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
    scene.FindObject(cubeId)->transform.position = {0.0F, 0.0F, 0.0F};
    eg::EventSheet& sheet = scene.Events();
    eg::Event* parent = sheet.AddEvent();
    eg::Action* create = sheet.AddAction(parent->id);
    create->kind = eg::ActionKind::CreateObject;
    create->objectId = cubeId;
    create->args = {"5", "0", "0"};
    // A child condition and action target the created instance.
    eg::Event* child = sheet.AddChildEvent(parent->id);
    eg::Condition* condition = sheet.AddCondition(child->id);
    condition->kind = eg::ConditionKind::ObjectNumber;
    condition->objectId = cubeId;
    condition->property = eg::ObjectProperty::PositionX;
    condition->compare = eg::CompareOp::Equal;
    condition->value = "5";
    eg::Action* moveInstance = sheet.AddAction(child->id);
    moveInstance->kind = eg::ActionKind::ObjectNumber;
    moveInstance->objectId = cubeId;
    moveInstance->property = eg::ObjectProperty::PositionX;
    moveInstance->modify = eg::ModifyOp::Add;
    moveInstance->args = {"100"};
    // A later sibling sees the source object again.
    eg::Event* sibling = sheet.AddEvent();
    eg::Action* moveSource = sheet.AddAction(sibling->id);
    moveSource->kind = eg::ActionKind::ObjectNumber;
    moveSource->objectId = cubeId;
    moveSource->property = eg::ObjectProperty::PositionX;
    moveSource->modify = eg::ModifyOp::Add;
    moveSource->args = {"10"};
    eg::EventRuntime runtime;
    runtime.Start(scene, {});
    runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
    Check(scene.Objects().size() == 2, "one instance was created");
    Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 10.0F),
          "the sibling event sees the source again");
    Check(NearlyEqual(scene.Objects().back().transform.position.x, 105.0F),
          "the child condition and action target the created instance");
}

void TestDeleteObjectModel()
{
    eg::Scene scene;
    const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
    eg::Event* event = scene.Events().AddEvent();
    eg::Action* action = scene.Events().AddAction(event->id);
    action->kind = eg::ActionKind::DeleteObject;
    action->objectId = cubeId;
    action->mode = 1;
    Check(eg::ActionArgumentCount(action->kind) == 0,
          "deleting an object takes no arguments");
    Check(!eg::ToString(eg::ActionKind::DeleteObject).empty(),
          "the delete action has a stable name");
    std::string document;
    std::string error;
    Check(eg::SerializeScene(scene, document, &error), "a delete action serializes: " + error);
    eg::Scene loaded;
    Check(eg::DeserializeScene(document, loaded, &error), "a delete action loads: " + error);
    Check(loaded.Events() == scene.Events(), "the delete action round trips");
    action->mode = 2;
    Check(!eg::ValidateEventSheet(scene.Events(), &error),
          "an invalid delete mode is rejected");
}

void TestDeleteObjectRuntime()
{
    // Mode 0 deletes the object itself; the slot stays for compiled rows and
    // is skipped instead of being erased.
    {
        eg::Scene scene;
        scene.AddObject(eg::ObjectType::Cube);
        const std::uint64_t sphereId = scene.AddObject(eg::ObjectType::Sphere).id;
        eg::EventSheet& sheet = scene.Events();
        eg::Event* event = sheet.AddEvent();
        eg::Condition* pressed = sheet.AddCondition(event->id);
        pressed->kind = eg::ConditionKind::KeyPressed;
        pressed->key = eg::KeyCode::D;
        eg::Action* remove = sheet.AddAction(event->id);
        remove->kind = eg::ActionKind::DeleteObject;
        remove->objectId = sphereId;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        eg::InputSnapshot input;
        input.down.set(static_cast<std::size_t>(eg::KeyCode::D));
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(scene.Objects().size() == 2, "deleting keeps the slot");
        Check(scene.Objects()[1].runtimeDead, "the slot is marked dead");
        Check(scene.FindObject(sphereId) == nullptr, "the deleted object is gone");
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(scene.Objects().size() == 2 && scene.Objects()[1].runtimeDead,
              "deleting twice does nothing");
    }
    // A create then a delete of the instance in the same event, and a
    // negated condition on the deleted instance: false even when negated.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::EventSheet& sheet = scene.Events();
        eg::Event* event = sheet.AddEvent();
        eg::Action* create = sheet.AddAction(event->id);
        create->kind = eg::ActionKind::CreateObject;
        create->objectId = cubeId;
        create->args = {"1", "0", "0"};
        eg::Action* remove = sheet.AddAction(event->id);
        remove->kind = eg::ActionKind::DeleteObject;
        remove->objectId = cubeId; // follows the redirect to the instance
        eg::Event* child = sheet.AddChildEvent(event->id);
        eg::Condition* notGone = sheet.AddCondition(child->id);
        notGone->kind = eg::ConditionKind::ObjectNumber;
        notGone->objectId = cubeId;
        notGone->negate = true;
        notGone->property = eg::ObjectProperty::PositionX;
        notGone->compare = eg::CompareOp::Equal;
        notGone->value = "12345"; // false while alive, so the negation passes
        eg::Action* mark = sheet.AddAction(child->id);
        mark->kind = eg::ActionKind::ObjectNumber;
        mark->objectId = cubeId;
        mark->property = eg::ObjectProperty::PositionY;
        mark->modify = eg::ModifyOp::Set;
        mark->args = {"99"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.Objects().size() == 2, "one instance was created");
        Check(scene.Objects()[1].runtimeDead, "the instance was deleted");
        Check(scene.Objects()[1].transform.position.y != 99.0F,
              "a negated condition on a deleted object is false");
    }
    // Mode 1 deletes every instance of the source and keeps the source.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::EventSheet& sheet = scene.Events();
        eg::Event* creator = sheet.AddEvent();
        eg::Action* create = sheet.AddAction(creator->id);
        create->kind = eg::ActionKind::CreateObject;
        create->objectId = cubeId;
        create->args = {"0", "0", "0"};
        eg::Event* remover = sheet.AddEvent();
        eg::Action* removeAll = sheet.AddAction(remover->id);
        removeAll->kind = eg::ActionKind::DeleteObject;
        removeAll->objectId = cubeId;
        removeAll->mode = 1;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.FindObject(cubeId) != nullptr, "mode 1 keeps the source");
        Check(scene.Objects().size() == 2 && scene.Objects()[1].runtimeDead,
              "mode 1 deletes the instance");
    }
    // A reused slot gets a new generation: a stale redirect never reaches
    // the new object in it.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t sphereId = scene.AddObject(eg::ObjectType::Sphere).id;
        eg::EventSheet& sheet = scene.Events();
        eg::Event* event = sheet.AddEvent();
        const auto addCreate = [&](const std::uint64_t source, const char* x) {
            eg::Action* action = sheet.AddAction(event->id);
            action->kind = eg::ActionKind::CreateObject;
            action->objectId = source;
            action->args = {x, "0", "0"};
        };
        const auto addDelete = [&](const std::uint64_t target) {
            eg::Action* action = sheet.AddAction(event->id);
            action->kind = eg::ActionKind::DeleteObject;
            action->objectId = target;
        };
        addCreate(cubeId, "1");
        addCreate(sphereId, "2");
        addDelete(cubeId);       // kills the cube instance in slot 2
        addCreate(sphereId, "3"); // reuses slot 2 with a new generation
        eg::Action* move = sheet.AddAction(event->id);
        move->kind = eg::ActionKind::ObjectNumber;
        move->objectId = cubeId; // stale redirect to slot 2
        move->property = eg::ObjectProperty::PositionX;
        move->modify = eg::ModifyOp::Add;
        move->args = {"10"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.Objects().size() == 4, "one slot was reused, not appended");
        Check(scene.Objects()[2].runtimeGeneration == 1,
              "the reused slot has a new generation");
        Check(NearlyEqual(scene.Objects()[2].transform.position.x, 3.0F),
              "a stale redirect never reaches the reused object");
    }
    // Deleting frees a place at the 1000 instance limit.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::EventSheet& sheet = scene.Events();
        eg::Event* creator = sheet.AddEvent();
        eg::Action* create = sheet.AddAction(creator->id);
        create->kind = eg::ActionKind::CreateObject;
        create->objectId = cubeId;
        create->args = {"0", "0", "0"};
        eg::Event* remover = sheet.AddEvent();
        eg::Condition* pressed = sheet.AddCondition(remover->id);
        pressed->kind = eg::ConditionKind::KeyPressed;
        pressed->key = eg::KeyCode::D;
        eg::Action* removeAll = sheet.AddAction(remover->id);
        removeAll->kind = eg::ActionKind::DeleteObject;
        removeAll->objectId = cubeId;
        removeAll->mode = 1;
        const auto liveCount = [](const eg::Scene& counted) {
            std::size_t count = 0;
            for (const eg::SceneObject& object : counted.Objects())
                count += object.runtimeDead ? 0 : 1;
            return count;
        };
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        for (int tick = 0; tick < 1005; ++tick)
            runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(liveCount(scene) == 1 + eg::kMaxRuntimeInstances,
              "the create limit is 1000 live instances");
        eg::InputSnapshot deleteInput;
        deleteInput.down.set(static_cast<std::size_t>(eg::KeyCode::D));
        runtime.Tick(scene, 1.0F / 60.0F, deleteInput);
        Check(liveCount(scene) == 1, "deleting all instances leaves the source");
        for (int tick = 0; tick < 5; ++tick)
            runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(liveCount(scene) == 6, "deleting frees places for new instances");
    }
    // Stop discards the runtime scene: the edit scene keeps everything.
    {
        eg::Scene edit;
        const std::uint64_t cubeId = edit.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = edit.Events().AddEvent();
        eg::Action* remove = edit.Events().AddAction(event->id);
        remove->kind = eg::ActionKind::DeleteObject;
        remove->objectId = cubeId;
        eg::RuntimeSession session;
        session.Start(edit);
        eg::EventRuntime runtime;
        runtime.Start(*session.RuntimeScene(), {});
        session.Advance(1.0 / 30.0, [&runtime](eg::Scene& runtimeScene, double) {
            runtime.Tick(runtimeScene, 1.0F / 60.0F, eg::InputSnapshot{});
        });
        Check(session.RuntimeScene()->FindObject(cubeId) == nullptr,
              "the runtime copy is deleted");
        session.Stop();
        Check(edit.FindObject(cubeId) != nullptr, "Stop restores the edit scene");
    }
}

void TestConditionTreeModel()
{
    // Building a nested tree with AddChildCondition, then moving,
    // duplicating and removing whole blocks.
    {
        eg::Scene scene;
        eg::EventSheet& sheet = scene.Events();
        eg::Event* event = sheet.AddEvent();
        const std::uint64_t eventId = event->id;
        eg::Condition* root = sheet.AddCondition(eventId);
        root->kind = eg::ConditionKind::And;
        const std::uint64_t andId = root->id;
        eg::Condition* child = sheet.AddChildCondition(eventId, andId);
        Check(child != nullptr && child->depth == 1,
              "a container accepts a child at depth 1");
        child->kind = eg::ConditionKind::KeyPressed;
        child->key = eg::KeyCode::W;
        const std::uint64_t keyId = child->id;
        eg::Condition* nested = sheet.AddChildCondition(eventId, andId);
        nested->kind = eg::ConditionKind::Or;
        const std::uint64_t orId = nested->id;
        eg::Condition* grandchild = sheet.AddChildCondition(eventId, orId);
        Check(grandchild != nullptr && grandchild->depth == 2,
              "a nested container accepts a grandchild");
        grandchild->kind = eg::ConditionKind::KeyReleased;
        eg::Condition* plain = sheet.AddCondition(eventId);
        plain->kind = eg::ConditionKind::AnyKeyPressed;
        const std::uint64_t plainId = plain->id;
        Check(sheet.AddChildCondition(eventId, plainId) == nullptr,
              "a plain condition cannot take children");
        Check(sheet.AddChildCondition(eventId, keyId) == nullptr,
              "a leaf condition cannot take children");
        std::string error;
        Check(eg::ValidateEventSheet(sheet, &error),
              "a nested condition tree is valid: " + error);
        Check(eg::EventSheet::ConditionSubtreeEnd(sheet.FindEvent(eventId)->conditions, 0) == 4,
              "the container subtree covers its descendants");
        Check(!eg::ToString(eg::ConditionKind::And).empty() &&
                  !eg::ToString(eg::ConditionKind::Or).empty() &&
                  !eg::ToString(eg::ConditionKind::Not).empty(),
              "the container kinds have stable names");
        // Serialization ships the depths and the tree round trips.
        std::string document;
        Check(eg::SerializeScene(scene, document, &error),
              "a condition tree serializes: " + error);
        Check(document.find("\"depth\": 1") != std::string::npos &&
                  document.find("\"version\": 20") != std::string::npos,
              "the document stores condition depths at format 16");
        eg::Scene loaded;
        Check(eg::DeserializeScene(document, loaded, &error),
              "a condition tree loads: " + error);
        Check(loaded.Events() == sheet, "the condition tree round trips");
        // The same tree without depth fields (a v15 document) loads flat.
        std::string legacy = document;
        const std::string depthField = ", \"depth\": 1";
        for (std::size_t at = legacy.find(depthField); at != std::string::npos;
             at = legacy.find(depthField))
            legacy.erase(at, depthField.size());
        const std::string depthField2 = ", \"depth\": 2";
        for (std::size_t at = legacy.find(depthField2); at != std::string::npos;
             at = legacy.find(depthField2))
            legacy.erase(at, depthField2.size());
        const std::size_t versionAt = legacy.find("\"version\": 20");
        Check(versionAt != std::string::npos, "the legacy fixture carries the version");
        legacy.replace(versionAt, std::string("\"version\": 20").size(), "\"version\": 15");
        eg::Scene legacyScene;
        Check(eg::DeserializeScene(legacy, legacyScene, &error),
              "a pre-tree document still loads: " + error);
        bool flat = true;
        for (const eg::Condition& row : legacyScene.Events().events[0].conditions)
            flat = flat && row.depth == 0;
        Check(flat, "a pre-tree document loads with every condition at depth 0");

        // Duplicating the container duplicates the block with fresh ids.
        eg::Condition* copy = sheet.DuplicateCondition(eventId, andId);
        Check(copy != nullptr && copy->depth == 0, "duplicating a container copies the block");
        const std::vector<eg::Condition>& rows = sheet.FindEvent(eventId)->conditions;
        Check(rows.size() == 9 && rows[4].depth == 0 && rows[5].depth == 1 &&
                  rows[6].depth == 1 && rows[7].depth == 2 &&
                  rows[4].id != andId && rows[5].id != keyId && rows[6].id != orId,
              "the duplicated block keeps its depths with fresh ids");
        Check(eg::ValidateEventSheet(sheet, &error), "the duplicated tree stays valid");
        // Removing the original container removes its block, copies stay.
        Check(sheet.RemoveCondition(eventId, andId), "removing a container succeeds");
        Check(sheet.FindEvent(eventId)->conditions.size() == 5,
              "removing a container removes its children");
        Check(eg::ValidateEventSheet(sheet, &error), "the sheet stays valid after the block cut");
        Check(!sheet.RemoveCondition(eventId, andId), "removing it twice fails");
    }
    // Moving blocks among siblings.
    {
        eg::EventSheet sheet;
        eg::Event* event = sheet.AddEvent();
        const std::uint64_t eventId = event->id;
        const auto add = [&](const eg::ConditionKind kind, const std::uint8_t depth) {
            eg::Condition* row = sheet.AddCondition(eventId);
            row->kind = kind;
            row->depth = depth;
            return row->id;
        };
        const std::uint64_t first = add(eg::ConditionKind::AnyKeyPressed, 0);
        const std::uint64_t container = add(eg::ConditionKind::And, 0);
        const std::uint64_t child = add(eg::ConditionKind::KeyPressed, 1);
        const std::uint64_t last = add(eg::ConditionKind::AnyKeyReleased, 0);
        Check(!sheet.MoveCondition(eventId, child, -1),
              "the first child has no previous sibling");
        Check(sheet.MoveCondition(eventId, container, 1), "a container block moves down");
        const std::vector<eg::Condition>& rows = sheet.FindEvent(eventId)->conditions;
        Check(rows[2].id == container && rows[3].id == child && rows[3].depth == 1,
              "the block moved with its child and depths");
        Check(sheet.MoveCondition(eventId, container, -1), "a container block moves back up");
        Check(sheet.FindEvent(eventId)->conditions[1].id == container,
              "the block is home again");
        Check(!sheet.MoveCondition(eventId, last, 1), "the last row cannot move down");
        Check(sheet.MoveCondition(eventId, first, 1), "a plain row still moves");
        Check(eg::ValidateEventSheet(sheet), "moves keep the sheet valid");
    }
    // Invalid trees are rejected by validation.
    {
        const auto invalid = [](const auto& build) {
            eg::EventSheet sheet;
            eg::Event* event = sheet.AddEvent();
            const std::uint64_t eventId = event->id;
            build(sheet, eventId);
            return !eg::ValidateEventSheet(sheet);
        };
        const auto addPlain = [](eg::EventSheet& sheet, const std::uint64_t eventId,
                                 const eg::ConditionKind kind, const std::uint8_t depth,
                                 const bool negate = false) {
            eg::Condition* row = sheet.AddCondition(eventId);
            row->kind = kind;
            row->depth = depth;
            row->negate = negate;
            return row->id;
        };
        Check(invalid([&](eg::EventSheet& sheet, const std::uint64_t eventId) {
                  addPlain(sheet, eventId, eg::ConditionKind::And, 0);
                  addPlain(sheet, eventId, eg::ConditionKind::KeyPressed, 2);
              }),
              "skipping a nesting level is rejected");
        Check(invalid([&](eg::EventSheet& sheet, const std::uint64_t eventId) {
                  addPlain(sheet, eventId, eg::ConditionKind::KeyPressed, 0);
                  addPlain(sheet, eventId, eg::ConditionKind::KeyPressed, 1);
              }),
              "a child under a plain condition is rejected");
        Check(invalid([&](eg::EventSheet& sheet, const std::uint64_t eventId) {
                  addPlain(sheet, eventId, eg::ConditionKind::Not, 0, true);
              }),
              "a negated container is rejected");
        Check(invalid([&](eg::EventSheet& sheet, const std::uint64_t eventId) {
                  addPlain(sheet, eventId, eg::ConditionKind::KeyPressed, 1);
              }),
              "a first condition below the top level is rejected");
        Check(invalid([&](eg::EventSheet& sheet, const std::uint64_t eventId) {
                  addPlain(sheet, eventId, eg::ConditionKind::KeyPressed,
                           static_cast<std::uint8_t>(eg::EventSheet::MaxConditionDepth + 1));
              }),
              "a condition past the depth limit is rejected");
    }
}

void TestConditionTreeRuntime()
{
    // T = W is down, F = A is down (never pressed here), I = a condition on
    // a missing object (invalid: false even negated, never invertible).
    const auto run = [](const auto& build) {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        const std::uint64_t eventId = event->id;
        const auto add = [&](const eg::ConditionKind kind, const std::uint8_t depth) {
            eg::Condition* row = scene.Events().AddCondition(eventId);
            row->kind = kind;
            row->depth = depth;
            return row->id;
        };
        const auto key = [&](const std::uint8_t depth, const eg::KeyCode code,
                             const bool negate = false) {
            eg::Condition* row = scene.Events().AddCondition(eventId);
            row->kind = eg::ConditionKind::KeyPressed;
            row->key = code;
            row->depth = depth;
            row->negate = negate;
            return row->id;
        };
        const auto invalid = [&](const std::uint8_t depth, const bool negate = false) {
            eg::Condition* row = scene.Events().AddCondition(eventId);
            row->kind = eg::ConditionKind::ObjectNumber;
            row->objectId = 987654321ULL;
            row->property = eg::ObjectProperty::PositionX;
            row->value = "0";
            row->depth = depth;
            row->negate = negate;
            return row->id;
        };
        const auto t = [&](const std::uint8_t depth) { return key(depth, eg::KeyCode::W); };
        const auto f = [&](const std::uint8_t depth) { return key(depth, eg::KeyCode::A); };
        build(add, t, f, invalid);
        eg::Action* mark = scene.Events().AddAction(eventId);
        mark->kind = eg::ActionKind::ObjectNumber;
        mark->objectId = cubeId;
        mark->property = eg::ObjectProperty::PositionY;
        mark->modify = eg::ModifyOp::Set;
        mark->args = {"99"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        eg::InputSnapshot input;
        input.down.set(static_cast<std::size_t>(eg::KeyCode::W));
        runtime.Tick(scene, 1.0F / 60.0F, input);
        return scene.Objects()[0].transform.position.y == 99.0F;
    };
    using eg::ConditionKind;
    Check(run([](auto& add, auto& t, auto&, auto&) {
              add(ConditionKind::And, 0); t(1); t(1);
          }),
          "And(true, true) passes");
    Check(!run([](auto& add, auto& t, auto& f, auto&) {
              add(ConditionKind::And, 0); t(1); f(1);
          }),
          "And(true, false) fails");
    Check(run([](auto& add, auto& t, auto& f, auto&) {
              add(ConditionKind::Or, 0); f(1); t(1);
          }),
          "Or(false, true) passes");
    Check(!run([](auto& add, auto&, auto& f, auto&) {
              add(ConditionKind::Or, 0); f(1); f(1);
          }),
          "Or(false, false) fails");
    Check(!run([](auto& add, auto& t, auto&, auto&) {
              add(ConditionKind::Not, 0); t(1);
          }),
          "Not(true) fails");
    Check(run([](auto& add, auto&, auto& f, auto&) {
              add(ConditionKind::Not, 0); f(1);
          }),
          "Not(false) passes");
    Check(run([](auto& add, auto& t, auto& f, auto&) {
              add(ConditionKind::Not, 0); t(1); f(1);
          }),
          "Not(true, false) passes (not all true)");
    Check(!run([](auto& add, auto&, auto&, auto& invalid) {
              add(ConditionKind::Not, 0); invalid(1);
          }),
          "Not(invalid) fails: invalid is never inverted into a pass");
    Check(!run([](auto& add, auto& t, auto&, auto& invalid) {
              add(ConditionKind::Not, 0); add(ConditionKind::And, 1); invalid(2); t(2);
          }),
          "Not(And(invalid, true)) fails");
    Check(run([](auto& add, auto&, auto& f, auto& invalid) {
              add(ConditionKind::Not, 0); add(ConditionKind::And, 1); f(2); invalid(2);
          }),
          "Not(And(false, invalid)) passes (false dominates invalid)");
    Check(run([](auto& add, auto&, auto& f, auto& invalid) {
              add(ConditionKind::Not, 0); add(ConditionKind::And, 1); invalid(2); f(2);
          }),
          "Not(And(invalid, false)) passes (order-independent dominance)");
    Check(!run([](auto& add, auto&, auto& f, auto& invalid) {
              add(ConditionKind::Not, 0); add(ConditionKind::Or, 1); invalid(2); f(2);
          }),
          "Not(Or(invalid, false)) fails");
    Check(run([](auto& add, auto& t, auto&, auto& invalid) {
              add(ConditionKind::Not, 0); add(ConditionKind::Not, 1);
              add(ConditionKind::Or, 2); invalid(3); t(3);
          }),
          "Not(Not(Or(invalid, true))) passes (true dominates invalid)");
    Check(!run([](auto& add, auto&, auto& f, auto& invalid) {
              add(ConditionKind::Not, 0); add(ConditionKind::Not, 1);
              add(ConditionKind::Or, 2); invalid(3); f(3);
          }),
          "Not(Not(Or(invalid, false))) fails");
    Check(!run([](auto& add, auto&, auto&, auto&) {
              add(ConditionKind::And, 0);
          }),
          "an empty And fails");
    Check(!run([](auto& add, auto&, auto&, auto&) {
              add(ConditionKind::Not, 0); add(ConditionKind::Or, 1);
          }),
          "Not(empty) fails instead of passing");
    Check(run([](auto& add, auto& t, auto& f, auto&) {
              add(ConditionKind::And, 0);
              add(ConditionKind::Or, 1); f(2); t(2);
              add(ConditionKind::Not, 1); f(2);
          }),
          "And(Or(false, true), Not(false)) passes");
    Check(!run([](auto& add, auto& t, auto&, auto& invalid) {
              (void)t;
              invalid(0, true);
          }),
          "a negated invalid top-level condition still fails");
    Check(!run([](auto& add, auto&, auto&, auto& invalid) {
              add(ConditionKind::Not, 0); invalid(1, true);
          }),
          "Not(negated invalid) fails: negation cannot clean an invalid row");
    Check(run([](auto& add, auto& t, auto& f, auto&) {
              t(0);
              add(ConditionKind::Or, 0); f(1); t(1);
          }),
          "top-level rows and containers are ANDed together");
    Check(!run([](auto& add, auto& t, auto& f, auto&) {
              f(0);
              add(ConditionKind::Or, 0); f(1); t(1);
          }),
          "a false top-level row fails the event before the container");
    Check(run([](auto& add, auto& t, auto& f, auto&) {
              add(ConditionKind::Not, 0);
              add(ConditionKind::And, 1);
              add(ConditionKind::Or, 2); f(3); f(3);
              t(2);
          }),
          "three levels: Not(And(Or(false, false), true)) passes");
    // Edge state still rolls while a short-circuit skips the row: the Or
    // passes on tick 1 through the key and never evaluates the ended row,
    // but the collision edge must remember the overlap for tick 2.
    {
        eg::Scene scene;
        const std::uint64_t firstId = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t secondId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        const std::uint64_t eventId = event->id;
        eg::Condition* group = scene.Events().AddCondition(eventId);
        group->kind = eg::ConditionKind::Or;
        eg::Condition* held = scene.Events().AddCondition(eventId);
        held->kind = eg::ConditionKind::KeyPressed;
        held->key = eg::KeyCode::W;
        held->depth = 1;
        eg::Condition* ended = scene.Events().AddCondition(eventId);
        ended->kind = eg::ConditionKind::ObjectCollisionEnded;
        ended->objectId = firstId;
        ended->otherObjectId = secondId;
        ended->depth = 1;
        eg::Action* mark = scene.Events().AddAction(eventId);
        mark->kind = eg::ActionKind::ObjectNumber;
        mark->objectId = firstId;
        mark->property = eg::ObjectProperty::PositionY;
        mark->modify = eg::ModifyOp::Set;
        mark->args = {"99"};
        eg::Action* separate = scene.Events().AddAction(eventId);
        separate->kind = eg::ActionKind::ObjectNumber;
        separate->objectId = secondId;
        separate->property = eg::ObjectProperty::PositionX;
        separate->modify = eg::ModifyOp::Set;
        separate->args = {"100"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        eg::InputSnapshot heldInput;
        heldInput.down.set(static_cast<std::size_t>(eg::KeyCode::W));
        runtime.Tick(scene, 1.0F / 60.0F, heldInput);
        Check(scene.FindObject(firstId)->transform.position.y == 99.0F,
              "the Or passes through the key on tick 1");
        scene.FindObject(firstId)->transform.position.y = 0.0F;
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.FindObject(firstId)->transform.position.y == 99.0F,
              "the skipped collision-ended edge still fires on tick 2");
    }
}

void TestTriggerOnceAndCompareNumbersModel()
{
    eg::Scene scene;
    const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
    eg::Event* event = scene.Events().AddEvent();
    eg::Condition* trigger = scene.Events().AddCondition(event->id);
    trigger->kind = eg::ConditionKind::TriggerOnceWhileTrue;
    eg::Condition* compare = scene.Events().AddCondition(event->id);
    compare->kind = eg::ConditionKind::CompareNumbers;
    compare->value = "1 + 2";
    compare->secondValue = "3";
    compare->compare = eg::CompareOp::Equal;
    Check(!eg::ToString(eg::ConditionKind::TriggerOnceWhileTrue).empty() &&
              !eg::ToString(eg::ConditionKind::CompareNumbers).empty(),
          "the new condition kinds have stable names");
    std::string error;
    Check(eg::ValidateEventSheet(scene.Events(), &error),
          "trigger once and compare numbers are valid: " + error);
    std::string document;
    Check(eg::SerializeScene(scene, document, &error), "the new rows serialize: " + error);
    Check(document.find("\"secondValue\": \"3\"") != std::string::npos &&
              document.find("\"version\": 20") != std::string::npos,
          "the document stores the second value at format 17");
    eg::Scene loaded;
    Check(eg::DeserializeScene(document, loaded, &error), "the new rows load: " + error);
    Check(loaded.Events() == scene.Events(), "the new rows round trip");
    // A v16 document (no secondValue field) still loads, with it empty.
    std::string legacy = document;
    const std::string field = ", \"secondValue\": \"3\"";
    const std::size_t at = legacy.find(field);
    Check(at != std::string::npos, "the legacy fixture carries the field");
    legacy.erase(at, field.size());
    const std::size_t versionAt = legacy.find("\"version\": 20");
    legacy.replace(versionAt, std::string("\"version\": 20").size(), "\"version\": 16");
    eg::Scene legacyScene;
    Check(eg::DeserializeScene(legacy, legacyScene, &error),
          "a v16 document still loads: " + error);
    Check(legacyScene.Events().events[0].conditions[1].secondValue.empty(),
          "a v16 document loads with an empty second value");
    // Validation rules for the new rows.
    scene.Events().events[0].conditions[0].negate = true;
    Check(!eg::ValidateEventSheet(scene.Events(), &error),
          "a negated trigger once is rejected");
    scene.Events().events[0].conditions[0].negate = false;
    {
        eg::Scene nested;
        eg::Event* outer = nested.Events().AddEvent();
        eg::Condition* group = nested.Events().AddCondition(outer->id);
        group->kind = eg::ConditionKind::Or;
        const std::uint64_t groupId = group->id;
        eg::Condition* child = nested.Events().AddChildCondition(outer->id, groupId);
        child->kind = eg::ConditionKind::TriggerOnceWhileTrue;
        Check(!eg::ValidateEventSheet(nested.Events(), &error),
              "trigger once inside Or is rejected");
        // Mutate by index: the insert above may have reallocated the rows.
        nested.Events().events[0].conditions[0].kind = eg::ConditionKind::Not;
        Check(!eg::ValidateEventSheet(nested.Events(), &error),
              "trigger once inside Not is rejected");
        nested.Events().events[0].conditions[0].kind = eg::ConditionKind::And;
        Check(eg::ValidateEventSheet(nested.Events(), &error),
              "trigger once inside And is allowed: " + error);
    }
    scene.Events().events[0].conditions[1].secondValue =
        std::string(eg::EventSheet::MaxExpressionLength + 1, '1');
    Check(!eg::ValidateEventSheet(scene.Events(), &error),
          "an over-long second value is rejected");
    (void)cubeId;
}

void TestTriggerOnceAndCompareNumbersRuntime()
{
    const auto held = []() {
        eg::InputSnapshot input;
        input.down.set(static_cast<std::size_t>(eg::KeyCode::W));
        return input;
    };
    const auto keyDown = [&](eg::EventSheet& sheet, const std::uint64_t eventId,
                             const std::uint8_t depth) {
        eg::Condition* row = sheet.AddCondition(eventId);
        row->kind = eg::ConditionKind::KeyPressed;
        row->key = eg::KeyCode::W;
        row->depth = depth;
        return row->id;
    };
    const auto marker = [&](eg::EventSheet& sheet, const std::uint64_t eventId,
                            const std::uint64_t cubeId) {
        eg::Action* action = sheet.AddAction(eventId);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = cubeId;
        action->property = eg::ObjectProperty::PositionY;
        action->modify = eg::ModifyOp::Add;
        action->args = {"1"};
    };
    // Held key: fires once, stays quiet while the key stays down, and fires
    // again after a tick where the event was not reached.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        keyDown(scene.Events(), event->id, 0);
        eg::Condition* trigger = scene.Events().AddCondition(event->id);
        trigger->kind = eg::ConditionKind::TriggerOnceWhileTrue;
        marker(scene.Events(), event->id, cubeId);
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, held());
        Check(scene.FindObject(cubeId)->transform.position.y == 1.0F,
              "trigger once fires on the first reached tick");
        runtime.Tick(scene, 1.0F / 60.0F, held());
        runtime.Tick(scene, 1.0F / 60.0F, held());
        Check(scene.FindObject(cubeId)->transform.position.y == 1.0F,
              "trigger once stays quiet while reached every tick");
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.FindObject(cubeId)->transform.position.y == 1.0F,
              "trigger once does not fire when not reached");
        runtime.Tick(scene, 1.0F / 60.0F, held());
        Check(scene.FindObject(cubeId)->transform.position.y == 2.0F,
              "trigger once fires again after an unreached tick");
        // A recompile (a new object bumps the structure revision) keeps the
        // reached history by row id.
        scene.AddObject(eg::ObjectType::Cube);
        runtime.Tick(scene, 1.0F / 60.0F, held());
        Check(scene.FindObject(cubeId)->transform.position.y == 2.0F,
              "a recompile does not re-fire a reached trigger once");
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        runtime.Tick(scene, 1.0F / 60.0F, held());
        Check(scene.FindObject(cubeId)->transform.position.y == 3.0F,
              "trigger once still works after the recompile");
    }
    // In a sub-event: reached only while the parent passes.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* parent = scene.Events().AddEvent();
        keyDown(scene.Events(), parent->id, 0);
        eg::Event* child = scene.Events().AddChildEvent(parent->id);
        eg::Condition* trigger = scene.Events().AddCondition(child->id);
        trigger->kind = eg::ConditionKind::TriggerOnceWhileTrue;
        marker(scene.Events(), child->id, cubeId);
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, held());
        runtime.Tick(scene, 1.0F / 60.0F, held());
        Check(scene.FindObject(cubeId)->transform.position.y == 1.0F,
              "a sub-event trigger once fires once");
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        runtime.Tick(scene, 1.0F / 60.0F, held());
        Check(scene.FindObject(cubeId)->transform.position.y == 2.0F,
              "a sub-event trigger once resets while the parent fails");
    }
    // Compare two numbers: constants, a dynamic side, NaN under Not.
    const auto compareFires = [&](const char* left, const char* right,
                                  const eg::CompareOp op, const bool negated = false,
                                  const bool wrapNot = false) {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        const std::uint64_t eventId = event->id;
        std::uint8_t depth = 0;
        if (wrapNot) {
            eg::Condition* group = scene.Events().AddCondition(eventId);
            group->kind = eg::ConditionKind::Not;
            depth = 1;
        }
        eg::Condition* row = scene.Events().AddCondition(eventId);
        row->kind = eg::ConditionKind::CompareNumbers;
        row->value = left;
        row->secondValue = right;
        row->compare = op;
        row->depth = depth;
        row->negate = negated;
        marker(scene.Events(), eventId, cubeId);
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F, eg::InputSnapshot{}); // TimeDelta = 1
        return scene.FindObject(cubeId)->transform.position.y == 1.0F;
    };
    Check(compareFires("1 + 2", "3", eg::CompareOp::Equal),
          "compare numbers: equal constants pass");
    Check(compareFires("1 + 2", "4", eg::CompareOp::Less),
          "compare numbers: less passes");
    Check(!compareFires("1 + 2", "4", eg::CompareOp::Greater),
          "compare numbers: greater fails");
    Check(compareFires("TimeDelta + 1", "2", eg::CompareOp::Equal),
          "compare numbers: a dynamic side evaluates");
    Check(compareFires("TimeDelta + 1", "2", eg::CompareOp::NotEqual, true),
          "compare numbers: a negated false comparison passes");
    Check(compareFires("sqrt(-1)", "0", eg::CompareOp::Equal, false, true) == false,
          "compare numbers: NaN inside Not does not pass");
    Check(compareFires("2", "3", eg::CompareOp::Greater, false, true),
          "compare numbers: Not(false comparison) passes");
    Check(compareFires("2", "3", eg::CompareOp::Greater, true),
          "compare numbers: negated false comparison passes at the top level");
}

void TestStringComparison()
{
    // The standalone string compiler: literals, escapes, concatenation,
    // SceneName() and ToString(), plus its parse errors.
    const auto compile = [](const std::string_view text, const std::string_view name = "") {
        eg::CompiledStringExpression compiled;
        eg::StringExpressionError error;
        const bool ok = eg::CompileStringExpression(text, {}, name, compiled, &error);
        return std::pair{ok, compiled};
    };
    {
        const auto [ok, compiled] = compile("\"a\" + \"b\"");
        Check(ok && compiled.isConstant && compiled.constant == "ab",
              "string literals concatenate and fold");
    }
    {
        const auto [ok, compiled] = compile("\"a\\\"b\\\\c\"");
        Check(ok && compiled.constant == "a\"b\\c", "escapes \\\" and \\\\ read literally");
    }
    {
        const auto [ok, compiled] = compile("ToString(1 + 2)");
        Check(ok && compiled.isConstant && compiled.constant == "3",
              "ToString folds a constant number");
    }
    {
        const auto [ok, compiled] = compile("ToString(1.5) + \"!\"");
        Check(ok && compiled.constant == "1.5!", "ToString formats fractions");
    }
    {
        const auto [ok, compiled] = compile("SceneName()", "Main");
        Check(ok && compiled.isConstant && compiled.constant == "Main",
              "SceneName folds to the given name");
    }
    {
        const auto [ok, compiled] = compile("\"a\" + ToString(TimeDelta)");
        Check(ok && !compiled.isConstant && compiled.terms.size() == 2,
              "a dynamic ToString stays dynamic");
    }
    for (const char* bad : {"", "\"unterminated", "\"bad\\nescape\"", "Foo()", "\"a\" \"b\"",
                            "ToString()", "ToString(1", "\"a\" +", "SceneName(1)", "1 + 2"}) {
        const auto [ok, compiled] = compile(bad);
        (void)compiled;
        Check(!ok, std::string("invalid string expression is rejected: ") + bad);
    }
    Check(eg::FormatStringNumber(3.0F) == "3" && eg::FormatStringNumber(-0.5F) == "-0.5",
          "number formatting is the shortest round-trip form");

    // Runtime comparisons, including a NaN ToString under Not and the
    // 4096-byte result limit.
    const auto fires = [](const char* left, const char* right, const eg::CompareOp op,
                          const std::string& sceneName = "Main", const bool wrapNot = false,
                          const float delta = 1.0F / 60.0F) {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        const std::uint64_t eventId = event->id;
        std::uint8_t depth = 0;
        if (wrapNot) {
            eg::Condition* group = scene.Events().AddCondition(eventId);
            group->kind = eg::ConditionKind::Not;
            depth = 1;
        }
        eg::Condition* row = scene.Events().AddCondition(eventId);
        row->kind = eg::ConditionKind::CompareStrings;
        row->value = left;
        row->secondValue = right;
        row->compare = op;
        row->depth = depth;
        eg::Action* mark = scene.Events().AddAction(eventId);
        mark->kind = eg::ActionKind::ObjectNumber;
        mark->objectId = cubeId;
        mark->property = eg::ObjectProperty::PositionY;
        mark->modify = eg::ModifyOp::Set;
        mark->args = {"99"};
        eg::EventRuntimeSettings settings;
        settings.sceneName = sceneName;
        eg::EventRuntime runtime;
        runtime.Start(scene, settings);
        const std::string compileMessage =
            std::string("a string comparison compiles: ") + left + " vs " + right;
        Check(runtime.DroppedRowCount() == 0, compileMessage);
        runtime.Tick(scene, delta, eg::InputSnapshot{});
        return scene.FindObject(cubeId)->transform.position.y == 99.0F;
    };
    Check(fires("\"a\" + \"b\"", "\"ab\"", eg::CompareOp::Equal),
          "string concatenation compares equal");
    Check(fires("\"a\"", "\"b\"", eg::CompareOp::NotEqual),
          "string not-equal passes");
    Check(!fires("\"a\"", "\"b\"", eg::CompareOp::Equal), "string equal fails when different");
    Check(fires("SceneName()", "\"Main\"", eg::CompareOp::Equal),
          "SceneName() reads the runtime scene name");
    Check(!fires("SceneName()", "\"Other\"", eg::CompareOp::Equal),
          "SceneName() does not invent other names");
    Check(fires("ToString(TimeDelta)", "\"1\"", eg::CompareOp::Equal, "Main", false, 1.0F),
          "a dynamic ToString evaluates per tick");
    // sqrt(-1) as a bare constant is rejected by the numeric compiler's
    // folder, so the NaN is produced dynamically (MouseX reads 0 here).
    Check(!fires("ToString(sqrt(MouseX - 1))", "\"nan\"", eg::CompareOp::Equal, "Main", true),
          "a NaN ToString inside Not does not pass");
    {
        const std::string longName(eg::kMaxStringResultBytes + 100, 'x');
        Check(!fires("SceneName()", "\"x\"", eg::CompareOp::Equal, longName, true),
              "an over-long string result is invalid, even under Not");
    }
    // No allocation after warm-up with a dynamic string term.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* row = scene.Events().AddCondition(event->id);
        row->kind = eg::ConditionKind::CompareStrings;
        row->value = "ToString(TimeDelta)";
        row->secondValue = "\"0.016666668\"";
        row->compare = eg::CompareOp::Equal;
        eg::Action* mark = scene.Events().AddAction(event->id);
        mark->kind = eg::ActionKind::ObjectNumber;
        mark->objectId = cubeId;
        mark->property = eg::ObjectProperty::PositionY;
        mark->modify = eg::ModifyOp::Add;
        mark->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        for (int tick = 0; tick < 3; ++tick)
            runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        g_allocationCount = 0;
        g_countAllocations = true;
        for (int tick = 0; tick < 100; ++tick)
            runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        g_countAllocations = false;
        Check(g_allocationCount == 0, "a warmed-up string comparison allocates nothing");
    }
    // Validation and serialization.
    {
        eg::Scene scene;
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* row = scene.Events().AddCondition(event->id);
        row->kind = eg::ConditionKind::CompareStrings;
        row->value = "\"a\"";
        row->secondValue = "\"b\"";
        row->compare = eg::CompareOp::Less;
        std::string error;
        Check(!eg::ValidateEventSheet(scene.Events(), &error),
              "a string comparison with < is rejected");
        row->compare = eg::CompareOp::NotEqual;
        Check(eg::ValidateEventSheet(scene.Events(), &error),
              "a string comparison with != is valid: " + error);
        std::string document;
        Check(eg::SerializeScene(scene, document, &error), "a string row serializes: " + error);
        eg::Scene loaded;
        Check(eg::DeserializeScene(document, loaded, &error), "a string row loads: " + error);
        Check(loaded.Events() == scene.Events(), "a string row round trips");
    }
}

void TestBasicSceneConditions()
{
    const auto addMarker = [](eg::Scene& scene, const std::uint64_t eventId,
                              const std::uint64_t cubeId) {
        eg::Action* mark = scene.Events().AddAction(eventId);
        mark->kind = eg::ActionKind::ObjectNumber;
        mark->objectId = cubeId;
        mark->property = eg::ObjectProperty::PositionY;
        mark->modify = eg::ModifyOp::Add;
        mark->args = {"1"};
    };
    const auto count = [](const eg::Scene& scene, const std::uint64_t cubeId) {
        return scene.FindObject(cubeId)->transform.position.y;
    };
    // At the beginning: first tick only, and a recompile cannot revive it.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* row = scene.Events().AddCondition(event->id);
        row->kind = eg::ConditionKind::AtBeginningOfScene;
        addMarker(scene, event->id, cubeId);
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(count(scene, cubeId) == 1.0F, "the beginning holds on the first tick");
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(count(scene, cubeId) == 1.0F, "the beginning does not hold on the second tick");
        scene.AddObject(eg::ObjectType::Cube); // bumps the revision: recompile next tick
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(count(scene, cubeId) == 1.0F, "a recompile does not revive the beginning");
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(count(scene, cubeId) == 2.0F, "a fresh Start begins the scene again");
    }
    // Does scene exist: project names, the current name alone, dynamics.
    const auto existsFires = [&](const char* text, const std::string& current,
                                const std::vector<std::string>& names) {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* row = scene.Events().AddCondition(event->id);
        row->kind = eg::ConditionKind::SceneExists;
        row->value = text;
        addMarker(scene, event->id, cubeId);
        eg::EventRuntimeSettings settings;
        settings.sceneName = current;
        settings.sceneNames = names;
        eg::EventRuntime runtime;
        runtime.Start(scene, settings);
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        return count(scene, cubeId) == 1.0F;
    };
    Check(existsFires("\"Level 2\"", "Main", {"Main", "Level 2"}),
          "a project scene exists by name");
    Check(existsFires("\"Main\"", "Main", {"Main", "Level 2"}),
          "the current scene exists");
    Check(!existsFires("\"Menu\"", "Main", {"Main", "Level 2"}),
          "an unknown scene does not exist");
    Check(existsFires("SceneName()", "Main", {"Main"}),
          "SceneName() exists as itself");
    Check(existsFires("\"Solo\"", "Solo", {}),
          "without a project only the current scene exists");
    Check(!existsFires("\"Other\"", "Solo", {}),
          "without a project other names do not exist");
    Check(existsFires("\"Lev\" + \"el 2\"", "Main", {"Main", "Level 2"}),
          "a concatenated name exists");
    // Game just resumed: one tick per NotifyResumed.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* row = scene.Events().AddCondition(event->id);
        row->kind = eg::ConditionKind::GameJustResumed;
        addMarker(scene, event->id, cubeId);
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(count(scene, cubeId) == 0.0F, "no resume, no fire");
        runtime.NotifyResumed();
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(count(scene, cubeId) == 1.0F, "the tick after a resume fires");
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(count(scene, cubeId) == 1.0F, "the resume fires for one tick only");
        runtime.NotifyResumed();
        runtime.NotifyResumed();
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(count(scene, cubeId) == 2.0F,
              "repeated notifies still fire for a single tick");
    }
    Check(!eg::ToString(eg::ConditionKind::AtBeginningOfScene).empty() &&
              !eg::ToString(eg::ConditionKind::SceneExists).empty() &&
              !eg::ToString(eg::ConditionKind::GameJustResumed).empty(),
          "the scene condition kinds have stable names");
}

void TestSceneStack()
{
    struct ProviderContext {
        std::map<std::string, eg::Scene> scenes;
        int loads = 0;
    };
    const auto loadScene = [](void* context, const std::string& name, eg::Scene& outScene) {
        ProviderContext& provider = *static_cast<ProviderContext*>(context);
        ++provider.loads;
        const auto found = provider.scenes.find(name);
        if (found == provider.scenes.end())
            return false;
        outScene = found->second;
        return true;
    };
    const auto makeSettings = [&](ProviderContext& provider) {
        eg::EventRuntimeSettings settings;
        settings.sceneProvider = {&provider, loadScene};
        settings.sceneNames = {"A", "B"};
        return settings;
    };
    const auto setX = [](eg::Scene& scene, const std::uint64_t eventId,
                         const std::uint64_t cubeId, const std::string& value) {
        eg::Action* action = scene.Events().AddAction(eventId);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = cubeId;
        action->property = eg::ObjectProperty::PositionX;
        action->modify = eg::ModifyOp::Set;
        action->args = {value};
    };
    const auto addX = [](eg::Scene& scene, const std::uint64_t eventId,
                         const std::uint64_t cubeId) {
        eg::Action* action = scene.Events().AddAction(eventId);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = cubeId;
        action->property = eg::ObjectProperty::PositionX;
        action->modify = eg::ModifyOp::Add;
        action->args = {"1"};
    };
    const auto switchAction = [](eg::Scene& scene, const std::uint64_t eventId,
                                 const eg::ActionKind kind, const char* text) {
        eg::Action* action = scene.Events().AddAction(eventId);
        action->kind = kind;
        action->text = text;
    };
    const auto tickCountEquals = [](eg::Scene& scene, const std::uint64_t eventId,
                                    const char* value) {
        eg::Condition* row = scene.Events().AddCondition(eventId);
        row->kind = eg::ConditionKind::CompareNumbers;
        row->value = "TickCount";
        row->secondValue = value;
        row->compare = eg::CompareOp::Equal;
    };
    const auto posX = [](const eg::Scene* scene, const std::uint64_t cubeId) {
        return scene->FindObject(cubeId)->transform.position.x;
    };
    const auto tick = [](eg::SceneRuntime& stack) {
        stack.Tick(1.0F / 60.0F, eg::InputSnapshot{});
    };

    // Change replaces the scene after the tick; the new scene starts fresh
    // with its own name (SceneName()) and its own first tick.
    {
        eg::Scene sceneA;
        const std::uint64_t cubeA = sceneA.AddObject(eg::ObjectType::Cube).id;
        eg::Event* change = sceneA.Events().AddEvent();
        switchAction(sceneA, change->id, eg::ActionKind::ChangeScene, "\"B\"");
        setX(sceneA, change->id, cubeA, "7");

        eg::Scene sceneB;
        const std::uint64_t cubeB = sceneB.AddObject(eg::ObjectType::Cube).id;
        eg::Event* named = sceneB.Events().AddEvent();
        eg::Condition* nameRow = sceneB.Events().AddCondition(named->id);
        nameRow->kind = eg::ConditionKind::CompareStrings;
        nameRow->value = "SceneName()";
        nameRow->secondValue = "\"B\"";
        nameRow->compare = eg::CompareOp::Equal;
        setX(sceneB, named->id, cubeB, "4");
        eg::Event* beginning = sceneB.Events().AddEvent();
        eg::Condition* beginRow = sceneB.Events().AddCondition(beginning->id);
        beginRow->kind = eg::ConditionKind::AtBeginningOfScene;
        setX(sceneB, beginning->id, cubeB, "3");

        ProviderContext provider;
        provider.scenes = {{"A", sceneA}, {"B", sceneB}};
        eg::SceneRuntime stack;
        stack.Start("A", eg::Scene(sceneA), makeSettings(provider));
        tick(stack);
        Check(stack.Depth() == 1 && stack.ActiveName() == "B",
              "change replaces the scene after the tick");
        Check(posX(stack.ActiveScene(), cubeB) == 0.0F,
              "the new scene has not ticked yet");
        tick(stack);
        Check(posX(stack.ActiveScene(), cubeB) == 3.0F,
              "the entry scene name matches and the beginning fired");
        tick(stack);
        Check(posX(stack.ActiveScene(), cubeB) == 4.0F,
              "the beginning does not fire again in the new scene");
    }
    // Pause and start keeps the scene below paused with its state; returning
    // fires SceneJustResumed there for exactly one tick.
    {
        eg::Scene sceneA;
        const std::uint64_t cubeA = sceneA.AddObject(eg::ObjectType::Cube).id;
        eg::Event* resumed = sceneA.Events().AddEvent();
        eg::Condition* resumedRow = sceneA.Events().AddCondition(resumed->id);
        resumedRow->kind = eg::ConditionKind::SceneJustResumed;
        setX(sceneA, resumed->id, cubeA,
             "obj(" + std::to_string(cubeA) + ").X + 100");
        eg::Event* always = sceneA.Events().AddEvent();
        addX(sceneA, always->id, cubeA);
        eg::Event* pause = sceneA.Events().AddEvent();
        tickCountEquals(sceneA, pause->id, "2");
        switchAction(sceneA, pause->id, eg::ActionKind::PauseSceneAndStart, "\"B\"");

        eg::Scene sceneB;
        sceneB.AddObject(eg::ObjectType::Cube);
        eg::Event* back = sceneB.Events().AddEvent();
        tickCountEquals(sceneB, back->id, "1");
        switchAction(sceneB, back->id, eg::ActionKind::ReturnToPreviousScene, "");

        ProviderContext provider;
        provider.scenes = {{"A", sceneA}, {"B", sceneB}};
        eg::SceneRuntime stack;
        stack.Start("A", eg::Scene(sceneA), makeSettings(provider));
        tick(stack);
        Check(posX(stack.ActiveScene(), cubeA) == 1.0F, "scene A runs first");
        tick(stack);
        Check(stack.Depth() == 2 && stack.ActiveName() == "B",
              "pause and start pushes the named scene");
        tick(stack);
        Check(stack.Depth() == 1 && stack.ActiveName() == "A",
              "return pops back to the paused scene");
        Check(posX(stack.ActiveScene(), cubeA) == 2.0F,
              "the paused scene kept its state");
        tick(stack);
        // Resume fired (+100 over the kept 2), then the always row added 1.
        Check(posX(stack.ActiveScene(), cubeA) == 103.0F,
              "scene just resumed fires on the kept state");
        tick(stack);
        Check(posX(stack.ActiveScene(), cubeA) == 104.0F,
              "scene just resumed fires for one tick only");
    }
    // Actions after a switch request in the same tick still run on the old
    // scene, because the switch applies only after the tick ends.
    {
        eg::Scene sceneA;
        const std::uint64_t cubeA = sceneA.AddObject(eg::ObjectType::Cube).id;
        eg::Event* resumed = sceneA.Events().AddEvent();
        eg::Condition* resumedRow = sceneA.Events().AddCondition(resumed->id);
        resumedRow->kind = eg::ConditionKind::SceneJustResumed;
        setX(sceneA, resumed->id, cubeA,
             "obj(" + std::to_string(cubeA) + ").X + 100");
        eg::Event* push = sceneA.Events().AddEvent();
        tickCountEquals(sceneA, push->id, "1");
        switchAction(sceneA, push->id, eg::ActionKind::PauseSceneAndStart, "\"B\"");
        setX(sceneA, push->id, cubeA, "7");
        eg::Event* after = sceneA.Events().AddEvent();
        tickCountEquals(sceneA, after->id, "1");
        setX(sceneA, after->id, cubeA, "9");

        eg::Scene sceneB;
        sceneB.AddObject(eg::ObjectType::Cube);
        eg::Event* back = sceneB.Events().AddEvent();
        switchAction(sceneB, back->id, eg::ActionKind::ReturnToPreviousScene, "");

        ProviderContext provider;
        provider.scenes = {{"A", sceneA}, {"B", sceneB}};
        eg::SceneRuntime stack;
        stack.Start("A", eg::Scene(sceneA), makeSettings(provider));
        tick(stack);
        Check(stack.Depth() == 2 && stack.ActiveName() == "B",
              "the push waits until the tick ends");
        tick(stack);
        Check(stack.Depth() == 1 && stack.ActiveName() == "A",
              "the return waits until the tick ends");
        tick(stack);
        // 9 (the sheet finished on A) + 100 (resumed) proves both halves.
        Check(posX(stack.ActiveScene(), cubeA) == 109.0F,
              "the rest of the sheet ran before the switch");
    }
    // Return at the bottom and switches to unknown scenes do nothing; when
    // several switches fire in one tick, the last one wins; Stop clears all.
    {
        eg::Scene sceneA;
        const std::uint64_t cubeA = sceneA.AddObject(eg::ObjectType::Cube).id;
        eg::Event* mixed = sceneA.Events().AddEvent();
        tickCountEquals(sceneA, mixed->id, "1");
        switchAction(sceneA, mixed->id, eg::ActionKind::ChangeScene, "\"B\"");
        switchAction(sceneA, mixed->id, eg::ActionKind::ReturnToPreviousScene, "");
        eg::Event* unknown = sceneA.Events().AddEvent();
        tickCountEquals(sceneA, unknown->id, "2");
        switchAction(sceneA, unknown->id, eg::ActionKind::ChangeScene, "\"Nope\"");
        eg::Event* always = sceneA.Events().AddEvent();
        addX(sceneA, always->id, cubeA);

        ProviderContext provider;
        provider.scenes = {{"A", sceneA}, {"B", eg::Scene{}}};
        eg::SceneRuntime stack;
        stack.Start("A", eg::Scene(sceneA), makeSettings(provider));
        tick(stack);
        Check(stack.Depth() == 1 && stack.ActiveName() == "A",
              "the last switch of the tick wins");
        tick(stack);
        Check(stack.Depth() == 1 && stack.ActiveName() == "A",
              "changing to an unknown scene does nothing");
        Check(provider.loads >= 1, "the unknown scene was asked for");
        Check(posX(stack.ActiveScene(), cubeA) == 2.0F,
              "scene A kept running through the no-op switches");
        stack.NotifyResumed();
        stack.Stop();
        Check(stack.Depth() == 0 && stack.ActiveScene() == nullptr &&
                  stack.ActiveRuntime() == nullptr,
              "Stop clears the whole stack");
        tick(stack);
        Check(stack.Depth() == 0, "ticking a stopped stack does nothing");
        stack.Start("A", eg::Scene(sceneA), makeSettings(provider));
        tick(stack);
        Check(posX(stack.ActiveScene(), cubeA) == 1.0F,
              "a fresh Start begins the scene again");
    }
    // The new kinds round trip through the catalog, validation and the scene
    // document (format v20).
    {
        Check(!eg::ToString(eg::ConditionKind::SceneJustResumed).empty() &&
                  eg::ConditionKindFromString(eg::ToString(eg::ConditionKind::SceneJustResumed)) ==
                      eg::ConditionKind::SceneJustResumed,
              "scene just resumed round trips through its stable name");
        for (const eg::ActionKind kind : {eg::ActionKind::ChangeScene,
                                          eg::ActionKind::PauseSceneAndStart,
                                          eg::ActionKind::ReturnToPreviousScene}) {
            Check(!eg::ToString(kind).empty() &&
                      eg::ActionKindFromString(eg::ToString(kind)) == kind,
                  "the scene switch kinds round trip through their stable names");
        }
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* row = scene.Events().AddCondition(event->id);
        row->kind = eg::ConditionKind::SceneJustResumed;
        switchAction(scene, event->id, eg::ActionKind::ChangeScene, "\"B\"");
        switchAction(scene, event->id, eg::ActionKind::PauseSceneAndStart, "\"B\"");
        switchAction(scene, event->id, eg::ActionKind::ReturnToPreviousScene, "");
        setX(scene, event->id, cubeId, "1");
        Check(eg::ValidateEventSheet(scene.Events()), "the scene switch rows validate");
        std::string document;
        std::string error;
        Check(eg::SerializeScene(scene, document, &error), "the switch rows serialize");
        Check(document.find("\"version\": 20") != std::string::npos,
              "scene documents are written at version 20");
        eg::Scene loaded;
        Check(eg::DeserializeScene(document, loaded, &error), "the switch rows load back");
        const eg::Event& roundTripped = loaded.Events().events.front();
        Check(roundTripped.conditions.size() == 1 &&
                  roundTripped.conditions[0].kind == eg::ConditionKind::SceneJustResumed &&
                  roundTripped.actions.size() == 4 &&
                  roundTripped.actions[0].kind == eg::ActionKind::ChangeScene &&
                  roundTripped.actions[0].text == "\"B\"" &&
                  roundTripped.actions[1].kind == eg::ActionKind::PauseSceneAndStart &&
                  roundTripped.actions[2].kind == eg::ActionKind::ReturnToPreviousScene,
              "every scene switch row survives the document round trip");
    }
}

void TestInputLatch()
{
    for (std::size_t index = 0; index < static_cast<std::size_t>(eg::KeyCode::Count); ++index) {
        const auto key = static_cast<eg::KeyCode>(index);
        Check(eg::KeyCodeFromString(eg::ToString(key)) == key,
              "every key round trips through its stable name");
    }
    Check(eg::ToString(eg::KeyCode::Space) == "Space" &&
              eg::ToString(eg::KeyCode::LeftShift) == "LeftShift",
          "key names are stable");

    for (std::size_t index = 0; index < static_cast<std::size_t>(eg::MouseButton::Count); ++index) {
        const auto button = static_cast<eg::MouseButton>(index);
        Check(eg::MouseButtonFromString(eg::ToString(button)) == button,
              "every mouse button round trips through its stable name");
    }
    Check(eg::ToString(eg::MouseButton::Left) == "Left" &&
              eg::ToString(eg::MouseButton::X2) == "X2",
          "mouse button names are stable");
    for (std::size_t index = 0; index < static_cast<std::size_t>(eg::CursorMode::Count); ++index) {
        const auto mode = static_cast<eg::CursorMode>(index);
        Check(eg::CursorModeFromString(eg::ToString(mode)) == mode,
              "every cursor mode round trips through its stable name");
    }
    Check(eg::ToString(eg::CursorMode::Locked) == "Locked", "cursor mode names are stable");
    Check(eg::MouseButtonMask(eg::MouseButton::None) == 0 &&
              eg::MouseButtonMask(eg::MouseButton::Left) == 1 &&
              eg::MouseButtonMask(eg::MouseButton::X2) == 16,
          "button masks use bit (button - 1)");
    Check(std::is_trivially_copyable_v<eg::MouseSnapshot>,
          "the mouse snapshot stays trivially copyable");

    const auto keyIndex = static_cast<std::size_t>(eg::KeyCode::W);
    eg::InputLatch latch;
    eg::InputSnapshot frame;
    frame.down.set(keyIndex);
    latch.BeginFrame(frame);
    const eg::InputSnapshot firstTick = latch.ConsumeForTick();
    Check(firstTick.down.test(keyIndex) && firstTick.pressedEdge.test(keyIndex),
          "the first tick sees the press edge");
    Check(firstTick.anyDown && firstTick.anyPressedEdge,
          "the aggregate flags match the key sets");
    const eg::InputSnapshot secondTick = latch.ConsumeForTick();
    Check(secondTick.down.test(keyIndex) && !secondTick.pressedEdge.test(keyIndex),
          "later ticks keep the level but not the edge");

    latch.BeginFrame(frame);
    Check(!latch.ConsumeForTick().pressedEdge.test(keyIndex),
          "a held key does not repeat its press edge");

    frame.down.reset(keyIndex);
    latch.BeginFrame(frame);
    // No tick runs in this frame, then another frame arrives.
    latch.BeginFrame(frame);
    const eg::InputSnapshot released = latch.ConsumeForTick();
    Check(!released.down.test(keyIndex) && released.releasedEdge.test(keyIndex),
          "edges survive frames with zero ticks");
    Check(!latch.ConsumeForTick().releasedEdge.test(keyIndex),
          "the release edge is delivered once");

    eg::InputSnapshot tap;
    tap.pressedEdge.set(keyIndex);
    tap.releasedEdge.set(keyIndex);
    latch.BeginFrame(tap);
    const eg::InputSnapshot tapTick = latch.ConsumeForTick();
    Check(tapTick.pressedEdge.test(keyIndex) && tapTick.releasedEdge.test(keyIndex),
          "a tap that went down and up inside one frame is delivered");

    eg::InputLatch many;
    eg::InputSnapshot held;
    held.down.set(keyIndex);
    many.BeginFrame(held);
    std::size_t pressEdges = 0;
    for (int tick = 0; tick < 8; ++tick)
        pressEdges += many.ConsumeForTick().pressedEdge.test(keyIndex) ? 1 : 0;
    Check(pressEdges == 1, "a frame with eight ticks delivers the press edge once");
    Check(many.ConsumeForTick().down.test(keyIndex),
          "the level state stays on for every tick of the frame");

    many.ReleaseAll();
    const eg::InputSnapshot cleared = many.ConsumeForTick();
    Check(!cleared.down.test(keyIndex) && cleared.releasedEdge.test(keyIndex) &&
              !cleared.pressedEdge.test(keyIndex),
          "release-all drops held keys and reports their release");
    // The physical key is still held after focus returns: no press edge.
    many.BeginFrame(held);
    const eg::InputSnapshot stillHeld = many.ConsumeForTick();
    Check(!stillHeld.down.test(keyIndex) && !stillHeld.pressedEdge.test(keyIndex),
          "a held key after release-all does not fabricate a press edge");
    many.BeginFrame(eg::InputSnapshot{});
    many.ConsumeForTick();
    many.BeginFrame(held);
    const eg::InputSnapshot pressedAgain = many.ConsumeForTick();
    Check(pressedAgain.down.test(keyIndex) && pressedAgain.pressedEdge.test(keyIndex),
          "a real press works again after the key was released");
    // Releasing while no tick runs still delivers the edge on the next one.
    many.ReleaseAll();
    many.BeginFrame(eg::InputSnapshot{});
    const eg::InputSnapshot lateRelease = many.ConsumeForTick();
    Check(lateRelease.releasedEdge.test(keyIndex),
          "a release survives a frame with no ticks");
}

void TestMouseLatch()
{
    const std::uint8_t left = eg::MouseButtonMask(eg::MouseButton::Left);
    const std::uint8_t right = eg::MouseButtonMask(eg::MouseButton::Right);

    eg::InputLatch latch;
    eg::InputSnapshot frame;
    frame.mouse.down = left;
    latch.BeginFrame(frame);
    const eg::InputSnapshot firstTick = latch.ConsumeForTick();
    Check(firstTick.mouse.down == left && firstTick.mouse.pressedEdge == left,
          "the first tick sees the mouse press edge");
    const eg::InputSnapshot secondTick = latch.ConsumeForTick();
    Check(secondTick.mouse.down == left && secondTick.mouse.pressedEdge == 0,
          "later ticks keep the mouse level but not the edge");

    latch.BeginFrame(frame);
    Check(latch.ConsumeForTick().mouse.pressedEdge == 0,
          "a held mouse button does not repeat its press edge");

    // Motion and wheel are delivered once even with eight ticks in a frame.
    frame.mouse.deltaX = 10.0F;
    frame.mouse.deltaY = -4.0F;
    frame.mouse.wheel = 1.0F;
    latch.BeginFrame(frame);
    float totalDeltaX = 0.0F;
    float totalDeltaY = 0.0F;
    float totalWheel = 0.0F;
    for (int tick = 0; tick < 8; ++tick) {
        const eg::InputSnapshot tickInput = latch.ConsumeForTick();
        totalDeltaX += tickInput.mouse.deltaX;
        totalDeltaY += tickInput.mouse.deltaY;
        totalWheel += tickInput.mouse.wheel;
    }
    Check(NearlyEqual(totalDeltaX, 10.0F) && NearlyEqual(totalDeltaY, -4.0F) &&
              NearlyEqual(totalWheel, 1.0F),
          "motion and wheel are delivered once per frame, not once per tick");

    // A frame with no ticks keeps its motion for the next one.
    eg::InputLatch noTick;
    eg::InputSnapshot moved;
    moved.mouse.deltaX = 7.0F;
    noTick.BeginFrame(moved);
    noTick.BeginFrame(eg::InputSnapshot{});
    Check(NearlyEqual(noTick.ConsumeForTick().mouse.deltaX, 7.0F),
          "motion survives frames with zero ticks");
    Check(NearlyEqual(noTick.ConsumeForTick().mouse.deltaX, 0.0F),
          "the motion is delivered once");

    eg::InputLatch clamped;
    eg::InputSnapshot huge;
    huge.mouse.deltaX = 1e9F;
    huge.mouse.wheel = -1e9F;
    clamped.BeginFrame(huge);
    const eg::InputSnapshot clampedTick = clamped.ConsumeForTick();
    Check(NearlyEqual(clampedTick.mouse.deltaX, eg::kMaxMouseDeltaPerFrame) &&
              NearlyEqual(clampedTick.mouse.wheel, -eg::kMaxMouseWheelPerFrame),
          "huge motion and wheel values are clamped");

    eg::InputLatch nonFinite;
    eg::InputSnapshot bad;
    bad.mouse.deltaX = std::numeric_limits<float>::quiet_NaN();
    bad.mouse.wheel = std::numeric_limits<float>::infinity();
    bad.mouse.x = std::numeric_limits<float>::quiet_NaN();
    nonFinite.BeginFrame(bad);
    const eg::InputSnapshot badTick = nonFinite.ConsumeForTick();
    Check(badTick.mouse.deltaX == 0.0F && badTick.mouse.wheel == 0.0F &&
              badTick.mouse.x == 0.0F,
          "non-finite mouse values become zero");

    eg::InputLatch tapLatch;
    eg::InputSnapshot tap;
    tap.mouse.pressedEdge = left;
    tap.mouse.releasedEdge = left;
    tapLatch.BeginFrame(tap);
    const eg::InputSnapshot tapTick = tapLatch.ConsumeForTick();
    Check(tapTick.mouse.pressedEdge == left && tapTick.mouse.releasedEdge == left,
          "a mouse tap that went down and up inside one frame is delivered");

    eg::InputLatch released;
    eg::InputSnapshot held;
    held.mouse.down = static_cast<std::uint8_t>(left | right);
    released.BeginFrame(held);
    released.ConsumeForTick();
    released.ReleaseAll();
    const eg::InputSnapshot cleared = released.ConsumeForTick();
    Check(cleared.mouse.down == 0 &&
              cleared.mouse.releasedEdge == static_cast<std::uint8_t>(left | right) &&
              cleared.mouse.pressedEdge == 0,
          "release-all drops held buttons and reports their release");
    // The buttons are still physically held after focus returns: no press.
    released.BeginFrame(held);
    const eg::InputSnapshot stillHeld = released.ConsumeForTick();
    Check(stillHeld.mouse.down == 0 && stillHeld.mouse.pressedEdge == 0,
          "held buttons after release-all do not fabricate a press edge");
    released.BeginFrame(eg::InputSnapshot{});
    released.ConsumeForTick();
    released.BeginFrame(held);
    const eg::InputSnapshot pressedAgain = released.ConsumeForTick();
    Check(pressedAgain.mouse.down == static_cast<std::uint8_t>(left | right) &&
              pressedAgain.mouse.pressedEdge == static_cast<std::uint8_t>(left | right),
          "a real press works again after the buttons were released");

    eg::InputLatch mouseOnly;
    eg::InputSnapshot mixed;
    mixed.down.set(static_cast<std::size_t>(eg::KeyCode::W));
    mixed.mouse.down = left;
    mouseOnly.BeginFrame(mixed);
    mouseOnly.ConsumeForTick();
    mouseOnly.ReleaseMouse();
    const eg::InputSnapshot afterMouseRelease = mouseOnly.ConsumeForTick();
    Check(afterMouseRelease.mouse.down == 0 && afterMouseRelease.mouse.releasedEdge == left,
          "release-mouse drops held buttons and reports their release");
    Check(afterMouseRelease.down.test(static_cast<std::size_t>(eg::KeyCode::W)),
          "release-mouse leaves the keyboard alone");
    mouseOnly.BeginFrame(mixed);
    const eg::InputSnapshot mouseStillHeld = mouseOnly.ConsumeForTick();
    Check(mouseStillHeld.mouse.down == 0 && mouseStillHeld.mouse.pressedEdge == 0,
          "a held button after release-mouse does not fabricate a press edge");
}

struct EventFixture {
    eg::Event* event = nullptr;
    eg::Condition* condition = nullptr;
    eg::Action* action = nullptr;
};

EventFixture AddEventFixture(eg::Scene& scene)
{
    EventFixture fixture;
    fixture.event = scene.Events().AddEvent();
    fixture.condition = scene.Events().AddCondition(fixture.event->id);
    fixture.action = scene.Events().AddAction(fixture.event->id);
    return fixture;
}

eg::InputSnapshot Pressed(const eg::KeyCode key)
{
    eg::InputSnapshot input;
    input.down.set(static_cast<std::size_t>(key));
    input.anyDown = true;
    return input;
}

void TestEventRuntime()
{
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::KeyPressed;
        fixture.condition->key = eg::KeyCode::W;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->property = eg::ObjectProperty::PositionX;
        fixture.action->modify = eg::ModifyOp::Add;
        fixture.action->args = {"5 * TimeDelta"};

        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.5F, Pressed(eg::KeyCode::W));
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 2.5F),
              "a key condition drives an action");
        runtime.Tick(scene, 0.5F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 2.5F),
              "the event stops running when its condition is false");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::KeyJustPressed;
        fixture.condition->key = eg::KeyCode::Space;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->property = eg::ObjectProperty::PositionY;
        fixture.action->modify = eg::ModifyOp::Add;
        fixture.action->args = {"1"};

        eg::InputLatch latch;
        eg::InputSnapshot frame;
        frame.down.set(static_cast<std::size_t>(eg::KeyCode::Space));
        frame.pressedEdge.set(static_cast<std::size_t>(eg::KeyCode::Space));
        frame.anyDown = true;
        frame.anyPressedEdge = true;
        latch.BeginFrame(frame);
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, latch.ConsumeForTick());
        runtime.Tick(scene, 1.0F / 60.0F, latch.ConsumeForTick());
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.y, 1.0F),
              "a just-pressed condition fires once");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::KeyPressed;
        fixture.condition->key = eg::KeyCode::A;
        fixture.condition->negate = true;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->property = eg::ObjectProperty::PositionZ;
        fixture.action->modify = eg::ModifyOp::Add;
        fixture.action->args = {"1"};

        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.z, 1.0F),
              "a negated condition runs when the key is up");
        runtime.Tick(scene, 1.0F / 60.0F, Pressed(eg::KeyCode::A));
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.z, 1.0F),
              "the negated event stops when the key is down");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* first = scene.Events().AddCondition(event->id);
        first->kind = eg::ConditionKind::KeyPressed;
        first->key = eg::KeyCode::W;
        eg::Condition* second = scene.Events().AddCondition(event->id);
        second->kind = eg::ConditionKind::ObjectNumber;
        second->objectId = cubeId;
        second->property = eg::ObjectProperty::PositionX;
        second->compare = eg::CompareOp::Greater;
        second->value = "100";
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = cubeId;
        action->property = eg::ObjectProperty::PositionY;
        action->modify = eg::ModifyOp::Add;
        action->args = {"1"};

        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, Pressed(eg::KeyCode::W));
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.y, 0.0F),
              "every condition must pass before the actions run");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* set = scene.Events().AddAction(event->id);
        set->kind = eg::ActionKind::ObjectNumber;
        set->objectId = cubeId;
        set->property = eg::ObjectProperty::PositionX;
        set->modify = eg::ModifyOp::Set;
        set->args = {"1"};
        eg::Action* multiply = scene.Events().AddAction(event->id);
        multiply->kind = eg::ActionKind::ObjectNumber;
        multiply->objectId = cubeId;
        multiply->property = eg::ObjectProperty::PositionX;
        multiply->modify = eg::ModifyOp::Multiply;
        multiply->args = {"3"};

        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 3.0F),
              "actions run in order (set 1, then multiply by 3)");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->enabled = false;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->property = eg::ObjectProperty::PositionX;
        fixture.action->modify = eg::ModifyOp::Add;
        fixture.action->args = {"1"};

        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 0.0F),
              "a disabled event is dropped at compile time");
        Check(runtime.Sheet().events.empty(), "the disabled event is not compiled");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* condition = scene.Events().AddCondition(event->id);
        condition->kind = eg::ConditionKind::ObjectNumber;
        condition->objectId = 9999;
        condition->negate = true;
        condition->value = "0";
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = 9999;
        action->args = {"1"};

        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        Check(runtime.Sheet().conditions[0].opcode == eg::ConditionOp::AlwaysFalse,
              "a missing object condition compiles to always-false");
        Check(runtime.Sheet().actions.empty(), "a missing object action is skipped");
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 0.0F),
              "a missing object never crashes or moves another object");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::KeyPressed;
        fixture.condition->key = eg::KeyCode::W;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->property = eg::ObjectProperty::PositionX;
        fixture.action->modify = eg::ModifyOp::Divide;
        fixture.action->args = {"0"};

        std::vector<eg::EventLogEntry> logs;
        eg::EventRuntimeSettings settings;
        settings.logSink = [](void* context, const eg::EventLogEntry& entry) {
            static_cast<std::vector<eg::EventLogEntry>*>(context)->push_back(entry);
        };
        settings.logContext = &logs;
        eg::EventRuntime runtime;
        runtime.Start(scene, settings);
        runtime.Tick(scene, 1.0F / 60.0F, Pressed(eg::KeyCode::W));
        runtime.Tick(scene, 1.0F / 60.0F, Pressed(eg::KeyCode::W));
        Check(logs.size() == 1 && logs[0].kind == eg::EventLogKind::DivideByZero &&
                  logs[0].rowId == fixture.action->id,
              "a divide by zero is logged once per action");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->conditions.clear();
        fixture.action->kind = eg::ActionKind::SetPosition;
        fixture.action->objectId = cubeId;
        fixture.action->args = {"1", "2", "3"};

        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        const eg::Vec3 position = scene.FindObject(cubeId)->transform.position;
        Check(NearlyEqual(position.x, 1.0F) && NearlyEqual(position.y, 2.0F) &&
                  NearlyEqual(position.z, 3.0F),
              "a vector action writes all three components");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->transform.position = {10.0F, 0.0F, 0.0F};
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->conditions.clear();
        fixture.action->kind = eg::ActionKind::SetCenterPosition;
        fixture.action->objectId = cubeId;
        fixture.action->args = {"0", "0", "0"};

        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 0.0F),
              "setting the center moves the position by the delta");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::KeyPressed;
        fixture.condition->key = eg::KeyCode::W;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->property = eg::ObjectProperty::PositionX;
        fixture.action->modify = eg::ModifyOp::Add;
        fixture.action->args = {"TimeDelta * 2"};

        eg::Action* rotate = scene.Events().AddAction(fixture.event->id);
        rotate->kind = eg::ActionKind::RotateLocal;
        rotate->objectId = cubeId;
        rotate->localAxis = 1;
        rotate->args = {"TimeDelta * 45"};
        // Invalid condition and invalid write paths must not allocate either.
        const std::uint64_t secondId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* invalidEvent = scene.Events().AddEvent();
        eg::Condition* invalidCondition = scene.Events().AddCondition(invalidEvent->id);
        invalidCondition->kind = eg::ConditionKind::ObjectNumber;
        invalidCondition->objectId = secondId;
        invalidCondition->property = eg::ObjectProperty::PositionX;
        invalidCondition->compare = eg::CompareOp::Less;
        invalidCondition->value = "sqrt(obj(" + std::to_string(secondId) + ").X - 100)";
        eg::Action* invalidWrite = scene.Events().AddAction(invalidEvent->id);
        invalidWrite->kind = eg::ActionKind::ObjectNumber;
        invalidWrite->objectId = secondId;
        invalidWrite->property = eg::ObjectProperty::Width;
        invalidWrite->modify = eg::ModifyOp::Set;
        invalidWrite->args = {"-5"};
        eg::Event* collisionEvent = scene.Events().AddEvent();
        eg::Condition* collisionCondition = scene.Events().AddCondition(collisionEvent->id);
        collisionCondition->kind = eg::ConditionKind::ObjectCollision;
        collisionCondition->objectId = cubeId;
        collisionCondition->otherObjectId = secondId;
        collisionCondition->mode = 1;
        eg::Action* collisionAction = scene.Events().AddAction(collisionEvent->id);
        collisionAction->kind = eg::ActionKind::ObjectNumber;
        collisionAction->objectId = cubeId;
        collisionAction->property = eg::ObjectProperty::PositionZ;
        collisionAction->modify = eg::ModifyOp::Add;
        collisionAction->args = {"0"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        const eg::InputSnapshot input = Pressed(eg::KeyCode::W);
        g_allocationCount = 0;
        g_countAllocations = true;
        for (int tick = 0; tick < 1000; ++tick)
            runtime.Tick(scene, 1.0F / 60.0F, input);
        g_countAllocations = false;
        Check(g_allocationCount == 0, "a thousand runtime ticks allocate nothing");
    }
    {
        eg::Scene scene;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        Check(runtime.Sheet().empty(), "an empty sheet compiles to nothing");
    }
    {
        eg::Scene edit;
        const std::uint64_t cubeId = edit.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(edit);
        fixture.condition->kind = eg::ConditionKind::KeyPressed;
        fixture.condition->key = eg::KeyCode::W;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->property = eg::ObjectProperty::PositionX;
        fixture.action->modify = eg::ModifyOp::Add;
        fixture.action->args = {"1"};

        eg::RuntimeSession session;
        session.Start(edit);
        eg::EventRuntime runtime;
        runtime.Start(*session.RuntimeScene(), {});
        const eg::InputSnapshot input = Pressed(eg::KeyCode::W);
        session.Advance(1.0 / 30.0, [&runtime, &input](eg::Scene& runtimeScene, double) {
            runtime.Tick(runtimeScene, 1.0F / 60.0F, input);
        });
        Check(NearlyEqual(edit.FindObject(cubeId)->transform.position.x, 0.0F),
              "the edit scene stays untouched while playing");
        Check(NearlyEqual(session.RuntimeScene()->FindObject(cubeId)->transform.position.x, 2.0F),
              "the runtime scene runs two fixed ticks");
        session.Stop();
        Check(session.State() == eg::RuntimeState::Stopped &&
                  NearlyEqual(edit.FindObject(cubeId)->transform.position.x, 0.0F),
              "Stop keeps the edit scene unchanged");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::KeyPressed;
        fixture.condition->key = eg::KeyCode::W;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->args = {"1"};

        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        const eg::InputSnapshot input = Pressed(eg::KeyCode::W);
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(runtime.FiredEvents().empty(), "event tracing is off by default");
        runtime.SetDebugTrace(true);
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(runtime.FiredEvents().size() == 1 &&
                  runtime.FiredEvents()[0] == fixture.event->id,
              "event tracing records the source event id");
        runtime.SetDebugTrace(false);
        Check(runtime.FiredEvents().empty(), "turning tracing off clears the record");
    }
    {
        // Release-all stops a held key from driving an event.
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::KeyPressed;
        fixture.condition->key = eg::KeyCode::W;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->property = eg::ObjectProperty::PositionX;
        fixture.action->modify = eg::ModifyOp::Add;
        fixture.action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        eg::InputLatch latch;
        eg::InputSnapshot held;
        held.down.set(static_cast<std::size_t>(eg::KeyCode::W));
        latch.BeginFrame(held);
        runtime.Tick(scene, 1.0F / 60.0F, latch.ConsumeForTick());
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 1.0F),
              "a held key runs the event");
        latch.ReleaseAll();
        runtime.Tick(scene, 1.0F / 60.0F, latch.ConsumeForTick());
        latch.BeginFrame(held);
        runtime.Tick(scene, 1.0F / 60.0F, latch.ConsumeForTick());
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 1.0F),
              "the event stops after release-all even while the key is held");
    }
}

void TestEventHierarchyRuntime()
{
    // A sub-event runs only after its parent's conditions passed.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::EventSheet& sheet = scene.Events();
        const std::uint64_t parent = sheet.AddEvent()->id;
        eg::Condition* gate = sheet.AddCondition(parent);
        gate->kind = eg::ConditionKind::KeyPressed;
        gate->key = eg::KeyCode::W;
        const std::uint64_t child = sheet.AddChildEvent(parent)->id;
        eg::Action* action = sheet.AddAction(child);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = cubeId;
        action->property = eg::ObjectProperty::PositionX;
        action->modify = eg::ModifyOp::Add;
        action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 0.0F),
              "a sub-event does not run when its parent condition fails");
        runtime.Tick(scene, 1.0F / 60.0F, Pressed(eg::KeyCode::W));
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 1.0F),
              "a sub-event runs after its parent");
    }
    // Parent actions run first, then children depth first in order.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::EventSheet& sheet = scene.Events();
        const auto addAction = [&sheet, cubeId](const std::uint64_t eventId,
                                               const char* amount) {
            eg::Action* action = sheet.AddAction(eventId);
            action->kind = eg::ActionKind::ObjectNumber;
            action->objectId = cubeId;
            action->property = eg::ObjectProperty::PositionX;
            action->modify = eg::ModifyOp::Add;
            action->args = {amount};
        };
        const std::uint64_t parent = sheet.AddEvent()->id;
        addAction(parent, "1");
        const std::uint64_t child = sheet.AddChildEvent(parent)->id;
        addAction(child, "10");
        const std::uint64_t grandChild = sheet.AddChildEvent(child)->id;
        addAction(grandChild, "100");
        const std::uint64_t secondChild = sheet.AddChildEvent(parent)->id;
        addAction(secondChild, "1000");
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 1111.0F),
              "a parent runs before its children, depth first in order");
    }
    // A disabled parent disables its subtree.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::EventSheet& sheet = scene.Events();
        const std::uint64_t parent = sheet.AddEvent()->id;
        sheet.FindEvent(parent)->enabled = false;
        const std::uint64_t child = sheet.AddChildEvent(parent)->id;
        eg::Action* action = sheet.AddAction(child);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = cubeId;
        action->property = eg::ObjectProperty::PositionX;
        action->modify = eg::ModifyOp::Add;
        action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 0.0F),
              "a disabled parent disables its subtree");
    }
    // A parent dropped for an invalid expression drops its subtree too.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::EventSheet& sheet = scene.Events();
        const std::uint64_t parent = sheet.AddEvent()->id;
        eg::Condition* broken = sheet.AddCondition(parent);
        broken->kind = eg::ConditionKind::ObjectNumber;
        broken->objectId = cubeId;
        broken->value = "(";
        const std::uint64_t child = sheet.AddChildEvent(parent)->id;
        eg::Action* action = sheet.AddAction(child);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = cubeId;
        action->property = eg::ObjectProperty::PositionX;
        action->modify = eg::ModifyOp::Add;
        action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        Check(runtime.DroppedRowCount() == 1, "the invalid parent row is reported once");
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 0.0F),
              "a dropped parent drops its subtree");
    }
    // A parent action is visible to a child condition in the same tick.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::EventSheet& sheet = scene.Events();
        const std::uint64_t parent = sheet.AddEvent()->id;
        eg::Action* setX = sheet.AddAction(parent);
        setX->kind = eg::ActionKind::ObjectNumber;
        setX->objectId = cubeId;
        setX->property = eg::ObjectProperty::PositionX;
        setX->modify = eg::ModifyOp::Set;
        setX->args = {"5"};
        const std::uint64_t child = sheet.AddChildEvent(parent)->id;
        eg::Condition* seesX = sheet.AddCondition(child);
        seesX->kind = eg::ConditionKind::ObjectNumber;
        seesX->objectId = cubeId;
        seesX->property = eg::ObjectProperty::PositionX;
        seesX->compare = eg::CompareOp::Equal;
        seesX->value = "5";
        eg::Action* bumpY = sheet.AddAction(child);
        bumpY->kind = eg::ActionKind::ObjectNumber;
        bumpY->objectId = cubeId;
        bumpY->property = eg::ObjectProperty::PositionY;
        bumpY->modify = eg::ModifyOp::Add;
        bumpY->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.y, 1.0F),
              "a child condition sees its parent's action in the same tick");
    }
    // The debug trace records the parent and each child that fired.
    {
        eg::Scene scene;
        eg::EventSheet& sheet = scene.Events();
        const std::uint64_t parent = sheet.AddEvent()->id;
        const std::uint64_t child = sheet.AddChildEvent(parent)->id;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.SetDebugTrace(true);
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(runtime.FiredEvents() == std::vector<std::uint64_t>({parent, child}),
              "the trace lists the parent before its child");
    }
    // Nested ticks allocate nothing.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::EventSheet& sheet = scene.Events();
        const std::uint64_t parent = sheet.AddEvent()->id;
        eg::Condition* gate = sheet.AddCondition(parent);
        gate->kind = eg::ConditionKind::KeyPressed;
        gate->key = eg::KeyCode::W;
        const std::uint64_t child = sheet.AddChildEvent(parent)->id;
        eg::Action* action = sheet.AddAction(child);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = cubeId;
        action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        const eg::InputSnapshot input = Pressed(eg::KeyCode::W);
        runtime.Tick(scene, 1.0F / 60.0F, input); // compile happened at Start
        g_allocationCount = 0;
        g_countAllocations = true;
        for (int tick = 0; tick < 1000; ++tick)
            runtime.Tick(scene, 1.0F / 60.0F, input);
        g_countAllocations = false;
        Check(g_allocationCount == 0, "a thousand nested runtime ticks allocate nothing");
    }
}

void TestMouseConditions()
{
    std::string error;
    eg::Scene scene;
    eg::Event* event = scene.Events().AddEvent();
    const std::uint64_t eventId = event->id;
    const auto addCondition = [&](const eg::ConditionKind kind, const eg::MouseButton button,
                                  const std::uint8_t mode) {
        eg::Condition* condition = scene.Events().AddCondition(eventId);
        Check(condition != nullptr, "the mouse condition is added");
        condition->kind = kind;
        condition->button = button;
        condition->mode = mode;
        return condition;
    };
    addCondition(eg::ConditionKind::AnyMouseButtonPressed, eg::MouseButton::None, 0);
    addCondition(eg::ConditionKind::AnyMouseButtonReleased, eg::MouseButton::None, 0);
    addCondition(eg::ConditionKind::MouseButtonJustPressed, eg::MouseButton::Left, 0);
    addCondition(eg::ConditionKind::MouseButtonPressed, eg::MouseButton::Right, 0);
    addCondition(eg::ConditionKind::MouseButtonReleased, eg::MouseButton::Middle, 0);
    addCondition(eg::ConditionKind::MouseWheel, eg::MouseButton::None, 1);
    addCondition(eg::ConditionKind::MouseMoved, eg::MouseButton::None, 0);
    addCondition(eg::ConditionKind::MouseInViewport, eg::MouseButton::None, 0);

    Check(eg::ValidateEventSheet(scene.Events(), &error),
          "the mouse sheet validates: " + error);
    std::string document;
    Check(eg::SerializeScene(scene, document, &error),
          "a scene with mouse events serializes: " + error);
    Check(document.find("\"button\": \"Left\"") != std::string::npos,
          "the file stores the stable button name");
    eg::Scene loaded;
    Check(eg::DeserializeScene(document, loaded, &error),
          "the mouse sheet loads back: " + error);
    Check(loaded.Events() == scene.Events(), "mouse rows round trip identically");

    const auto withReplacement = [](std::string text, const std::string& from,
                                    const std::string& to) {
        const std::size_t position = text.find(from);
        Check(position != std::string::npos, "test fixture contains " + from);
        text.replace(position, from.size(), to);
        return text;
    };
    {
        eg::Scene rejected;
        Check(!eg::DeserializeScene(withReplacement(document, "\"button\": \"Left\"",
                                                   "\"button\": \"NoSuchButton\""),
                                    rejected, &error),
              "an unknown mouse button is rejected");
    }
    {
        eg::EventSheet invalid;
        eg::Event* invalidEvent = invalid.AddEvent();
        eg::Condition* row = invalid.AddCondition(invalidEvent->id);
        row->kind = eg::ConditionKind::MouseButtonPressed;
        Check(!eg::ValidateEventSheet(invalid, &error),
              "a button condition without a button is rejected");
        row->button = eg::MouseButton::Left;
        Check(eg::ValidateEventSheet(invalid, &error),
              "the same row validates with a button");
        row->kind = eg::ConditionKind::MouseWheel;
        row->mode = 2;
        Check(!eg::ValidateEventSheet(invalid, &error),
              "the mouse wheel mode is limited to up and down");
        row->mode = 1;
        Check(eg::ValidateEventSheet(invalid, &error), "wheel down validates");
    }

    // Runtime: every button kind with a hand-made snapshot.
    {
        eg::Scene runtimeScene;
        const std::uint64_t cubeId = runtimeScene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture pressFixture = AddEventFixture(runtimeScene);
        pressFixture.condition->kind = eg::ConditionKind::MouseButtonJustPressed;
        pressFixture.condition->button = eg::MouseButton::Left;
        pressFixture.action->kind = eg::ActionKind::ObjectNumber;
        pressFixture.action->objectId = cubeId;
        pressFixture.action->property = eg::ObjectProperty::PositionX;
        pressFixture.action->modify = eg::ModifyOp::Add;
        pressFixture.action->args = {"1"};

        eg::EventRuntime runtime;
        runtime.Start(runtimeScene, {});
        Check(runtime.Sheet().usesMouse(),
              "a mouse row marks the sheet as using the mouse");
        eg::InputSnapshot input;
        input.mouse.pressedEdge = eg::MouseButtonMask(eg::MouseButton::Left);
        runtime.Tick(runtimeScene, 1.0F / 60.0F, input);
        Check(NearlyEqual(runtimeScene.FindObject(cubeId)->transform.position.x, 1.0F),
              "the left press edge runs the action");
        runtime.Tick(runtimeScene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(runtimeScene.FindObject(cubeId)->transform.position.x, 1.0F),
              "the action stops without the edge");
        input.mouse.pressedEdge = eg::MouseButtonMask(eg::MouseButton::Right);
        runtime.Tick(runtimeScene, 1.0F / 60.0F, input);
        Check(NearlyEqual(runtimeScene.FindObject(cubeId)->transform.position.x, 1.0F),
              "another button does not fire the left condition");
    }
    {
        eg::Scene heldScene;
        const std::uint64_t cubeId = heldScene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture held = AddEventFixture(heldScene);
        held.condition->kind = eg::ConditionKind::MouseButtonPressed;
        held.condition->button = eg::MouseButton::Right;
        held.action->kind = eg::ActionKind::ObjectNumber;
        held.action->objectId = cubeId;
        held.action->property = eg::ObjectProperty::PositionX;
        held.action->modify = eg::ModifyOp::Add;
        held.action->args = {"1"};
        const EventFixture released = AddEventFixture(heldScene);
        released.condition->kind = eg::ConditionKind::MouseButtonReleased;
        released.condition->button = eg::MouseButton::Middle;
        released.action->kind = eg::ActionKind::ObjectNumber;
        released.action->objectId = cubeId;
        released.action->property = eg::ObjectProperty::PositionY;
        released.action->modify = eg::ModifyOp::Add;
        released.action->args = {"1"};

        eg::EventRuntime runtime;
        runtime.Start(heldScene, {});
        eg::InputSnapshot input;
        input.mouse.down = eg::MouseButtonMask(eg::MouseButton::Right);
        input.mouse.releasedEdge = eg::MouseButtonMask(eg::MouseButton::Middle);
        runtime.Tick(heldScene, 1.0F / 60.0F, input);
        Check(NearlyEqual(heldScene.FindObject(cubeId)->transform.position.x, 1.0F) &&
                  NearlyEqual(heldScene.FindObject(cubeId)->transform.position.y, 1.0F),
              "a held button and a release edge drive their rows");
    }
    {
        eg::Scene wheelScene;
        const std::uint64_t cubeId = wheelScene.AddObject(eg::ObjectType::Cube).id;
        const auto addWheelRow = [&](const std::uint8_t mode, const char* amount) {
            const EventFixture fixture = AddEventFixture(wheelScene);
            fixture.condition->kind = eg::ConditionKind::MouseWheel;
            fixture.condition->mode = mode;
            fixture.action->kind = eg::ActionKind::ObjectNumber;
            fixture.action->objectId = cubeId;
            fixture.action->property = eg::ObjectProperty::PositionY;
            fixture.action->modify = eg::ModifyOp::Add;
            fixture.action->args = {amount};
        };
        addWheelRow(0, "1");
        addWheelRow(1, "10");

        eg::EventRuntime runtime;
        runtime.Start(wheelScene, {});
        eg::InputSnapshot input;
        input.mouse.wheel = 1.0F;
        runtime.Tick(wheelScene, 1.0F / 60.0F, input);
        Check(NearlyEqual(wheelScene.FindObject(cubeId)->transform.position.y, 1.0F),
              "wheel up runs only the up row");
        input.mouse.wheel = -1.0F;
        runtime.Tick(wheelScene, 1.0F / 60.0F, input);
        Check(NearlyEqual(wheelScene.FindObject(cubeId)->transform.position.y, 11.0F),
              "wheel down runs only the down row");
    }
    {
        eg::Scene stateScene;
        const std::uint64_t cubeId = stateScene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture moved = AddEventFixture(stateScene);
        moved.condition->kind = eg::ConditionKind::MouseMoved;
        moved.action->kind = eg::ActionKind::ObjectNumber;
        moved.action->objectId = cubeId;
        moved.action->property = eg::ObjectProperty::PositionZ;
        moved.action->modify = eg::ModifyOp::Add;
        moved.action->args = {"1"};
        const EventFixture inside = AddEventFixture(stateScene);
        inside.condition->kind = eg::ConditionKind::MouseInViewport;
        inside.action->kind = eg::ActionKind::ObjectNumber;
        inside.action->objectId = cubeId;
        inside.action->property = eg::ObjectProperty::PositionY;
        inside.action->modify = eg::ModifyOp::Add;
        inside.action->args = {"1"};

        eg::EventRuntime runtime;
        runtime.Start(stateScene, {});
        eg::InputSnapshot input;
        input.mouse.deltaX = 3.0F;
        input.mouse.inViewport = true;
        runtime.Tick(stateScene, 1.0F / 60.0F, input);
        Check(NearlyEqual(stateScene.FindObject(cubeId)->transform.position.z, 1.0F) &&
                  NearlyEqual(stateScene.FindObject(cubeId)->transform.position.y, 1.0F),
              "motion and viewport state drive their rows");
        runtime.Tick(stateScene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(stateScene.FindObject(cubeId)->transform.position.z, 1.0F) &&
                  NearlyEqual(stateScene.FindObject(cubeId)->transform.position.y, 1.0F),
              "no motion and a cursor outside stop them");
    }
    {
        eg::Scene anyScene;
        const std::uint64_t cubeId = anyScene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture pressed = AddEventFixture(anyScene);
        pressed.condition->kind = eg::ConditionKind::AnyMouseButtonPressed;
        pressed.action->kind = eg::ActionKind::ObjectNumber;
        pressed.action->objectId = cubeId;
        pressed.action->property = eg::ObjectProperty::PositionX;
        pressed.action->modify = eg::ModifyOp::Add;
        pressed.action->args = {"1"};
        const EventFixture released = AddEventFixture(anyScene);
        released.condition->kind = eg::ConditionKind::AnyMouseButtonReleased;
        released.action->kind = eg::ActionKind::ObjectNumber;
        released.action->objectId = cubeId;
        released.action->property = eg::ObjectProperty::PositionY;
        released.action->modify = eg::ModifyOp::Add;
        released.action->args = {"1"};

        eg::EventRuntime runtime;
        runtime.Start(anyScene, {});
        eg::InputSnapshot input;
        input.mouse.down = eg::MouseButtonMask(eg::MouseButton::Right);
        input.mouse.releasedEdge = eg::MouseButtonMask(eg::MouseButton::X1);
        runtime.Tick(anyScene, 1.0F / 60.0F, input);
        Check(NearlyEqual(anyScene.FindObject(cubeId)->transform.position.x, 1.0F) &&
                  NearlyEqual(anyScene.FindObject(cubeId)->transform.position.y, 1.0F),
              "any button press and release drive their rows");
    }
    {
        eg::Scene keyboardScene;
        const EventFixture fixture = AddEventFixture(keyboardScene);
        fixture.condition->kind = eg::ConditionKind::KeyPressed;
        fixture.condition->key = eg::KeyCode::W;
        eg::EventRuntime runtime;
        runtime.Start(keyboardScene, {});
        Check(!runtime.Sheet().usesMouse(),
              "a keyboard-only sheet does not use the mouse");
    }
}

void TestMouseExpressions()
{
    eg::MouseSnapshot mouse;
    mouse.hasRay = true;
    mouse.x = 120.0F;
    mouse.y = 80.0F;
    mouse.nx = 0.25F;
    mouse.ny = 0.5F;
    mouse.deltaX = -3.0F;
    mouse.deltaY = 4.0F;
    mouse.wheel = 2.0F;
    mouse.rayOrigin[0] = 3.0F;
    mouse.rayOrigin[1] = 10.0F;
    mouse.rayOrigin[2] = -2.0F;
    mouse.rayDir[1] = -1.0F;

    eg::ExpressionEnvironment environment;
    environment.mouse = &mouse;
    Check(NearlyEqual(EvaluateText("MouseX", environment), 120.0F),
          "MouseX reads the position");
    Check(NearlyEqual(EvaluateText("mousey", environment), 80.0F),
          "mouse names are case-insensitive");
    Check(NearlyEqual(EvaluateText("MouseNX", environment), 0.25F),
          "MouseNX reads the normalized x");
    Check(NearlyEqual(EvaluateText("MouseNY", environment), 0.5F),
          "MouseNY reads the normalized y");
    Check(NearlyEqual(EvaluateText("MouseDX", environment), -3.0F),
          "MouseDX reads the motion");
    Check(NearlyEqual(EvaluateText("MouseDY", environment), 4.0F),
          "MouseDY reads the motion");
    Check(NearlyEqual(EvaluateText("MouseWheel", environment), 2.0F),
          "MouseWheel reads the wheel");
    Check(NearlyEqual(EvaluateText("MouseGroundX", environment), 3.0F) &&
              NearlyEqual(EvaluateText("MouseGroundZ", environment), -2.0F),
          "a vertical ray from (3, 10, -2) hits the ground at (3, -2)");

    eg::ExpressionEnvironment noMouse;
    for (const char* name : {"MouseX", "MouseY", "MouseNX", "MouseNY", "MouseDX", "MouseDY",
                             "MouseWheel", "MouseGroundX", "MouseGroundZ"})
        Check(NearlyEqual(EvaluateText(name, noMouse), 0.0F),
              std::string("without a snapshot ") + name + " reads 0");

    eg::MouseSnapshot parallel = mouse;
    parallel.rayDir[0] = 1.0F;
    parallel.rayDir[1] = 0.0F;
    eg::ExpressionEnvironment parallelEnvironment;
    parallelEnvironment.mouse = &parallel;
    Check(NearlyEqual(EvaluateText("MouseGroundX", parallelEnvironment), 0.0F),
          "a ray parallel to the ground reads 0");

    // Mouse values are never constant-folded (like random) and carry their
    // documented ranges for the analysis.
    eg::CompiledExpression expression;
    eg::ExpressionError error;
    eg::ExpressionAnalysis analysis;
    Check(eg::CompileExpression("MouseNX", {}, expression, &error, &analysis),
          "a mouse expression compiles: " + error.message);
    Check(!expression.isConstant, "a mouse value is not folded to a constant");
    Check(NearlyEqual(analysis.range.lo, 0.0F) &&
              NearlyEqual(analysis.range.hi, 1.0F),
          "the normalized mouse range is 0..1");
    Check(eg::CompileExpression("MouseDX", {}, expression, &error, &analysis),
          "the motion expression compiles");
    Check(NearlyEqual(analysis.range.lo, -eg::kMaxMouseDeltaPerFrame) &&
              NearlyEqual(analysis.range.hi, eg::kMaxMouseDeltaPerFrame),
          "the motion range is the per-frame clamp");

    // MouseOnGround tells a real 0 apart from no intersection.
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::MouseOnGround;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->property = eg::ObjectProperty::PositionY;
        fixture.action->modify = eg::ModifyOp::Add;
        fixture.action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        eg::InputSnapshot input;
        input.mouse.hasRay = true;
        input.mouse.rayOrigin[1] = 10.0F;
        input.mouse.rayDir[1] = -1.0F;
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.y, 1.0F),
              "the ground condition is true when the ray hits the plane");
        eg::InputSnapshot noGround;
        noGround.mouse.hasRay = true;
        noGround.mouse.rayDir[0] = 1.0F;
        runtime.Tick(scene, 1.0F / 60.0F, noGround);
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.y, 1.0F),
              "the ground condition is false for a parallel ray");
    }
}

void TestMousePicking()
{
    // The ray math now lives in the engine.
    {
        float distance = 0.0F;
        Check(eg::RayBox({0, 0, 10}, {0, 0, -1}, {-0.5F, -0.5F, -0.5F},
                         {0.5F, 0.5F, 0.5F}, distance) && NearlyEqual(distance, 9.5F),
              "the engine ray hits the unit box");
        Check(!eg::RayBox({2, 2, 10}, {0, 0, -1}, {-0.5F, -0.5F, -0.5F},
                          {0.5F, 0.5F, 0.5F}, distance),
              "a ray beside the box misses");
        Check(eg::RaySphere({0, 0, 10}, {0, 0, -1}, {0, 0, 0}, 0.5F, distance) &&
                  NearlyEqual(distance, 9.5F),
              "the engine ray hits the unit sphere");
        Check(eg::RayCylinder({0, 0, 10}, {0, 0, -1}, distance) &&
                  NearlyEqual(distance, 9.5F),
              "the engine ray hits the unit cylinder");
        Check(eg::RayCapsule({0, 0, 10}, {0, 0, -1}, distance) &&
                  NearlyEqual(distance, 9.5F),
              "the engine ray hits the unit capsule");
    }

    const auto hoverTick = [](const bool inViewport) {
        eg::InputSnapshot input;
        input.mouse.inViewport = inViewport;
        input.mouse.hasRay = true;
        input.mouse.rayOrigin[2] = 10.0F;
        input.mouse.rayDir[2] = -1.0F;
        return input;
    };
    const auto addHoverRow = [](eg::Scene& scene, const std::uint64_t objectId,
                                const std::uint8_t mode) {
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::MouseOverObject;
        fixture.condition->objectId = objectId;
        fixture.condition->mode = mode;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = objectId;
        fixture.action->property = eg::ObjectProperty::PositionY;
        fixture.action->modify = eg::ModifyOp::Add;
        fixture.action->args = {"1"};
    };
    const auto makePairScene = [&](eg::Scene& scene, const std::uint8_t mode,
                                   std::uint64_t& nearId, std::uint64_t& farId) {
        nearId = scene.AddObject(eg::ObjectType::Cube).id;
        farId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(farId)->transform.position = {0.0F, 0.0F, -5.0F};
        addHoverRow(scene, nearId, mode);
        addHoverRow(scene, farId, mode);
    };
    {
        eg::Scene scene;
        std::uint64_t nearId = 0;
        std::uint64_t farId = 0;
        makePairScene(scene, 0, nearId, farId);
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        eg::InputSnapshot input = hoverTick(true);
        input.mouse.frame = 1;
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(NearlyEqual(scene.FindObject(nearId)->transform.position.y, 1.0F) &&
                  NearlyEqual(scene.FindObject(farId)->transform.position.y, 0.0F),
              "topmost hover only matches the nearest object");
    }
    {
        eg::Scene scene;
        std::uint64_t nearId = 0;
        std::uint64_t farId = 0;
        makePairScene(scene, 1, nearId, farId);
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        eg::InputSnapshot input = hoverTick(true);
        input.mouse.frame = 1;
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(NearlyEqual(scene.FindObject(nearId)->transform.position.y, 1.0F) &&
                  NearlyEqual(scene.FindObject(farId)->transform.position.y, 1.0F),
              "ignore-occlusion hover matches both objects");
    }
    {
        // Started/Ended edge states roll once per tick even when an earlier
        // event short-circuits.
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture blocker = AddEventFixture(scene);
        blocker.condition->kind = eg::ConditionKind::KeyPressed;
        blocker.condition->key = eg::KeyCode::W;
        blocker.action->kind = eg::ActionKind::ObjectNumber;
        blocker.action->objectId = cubeId;
        blocker.action->property = eg::ObjectProperty::PositionX;
        blocker.action->modify = eg::ModifyOp::Add;
        blocker.action->args = {"100"};
        const EventFixture started = AddEventFixture(scene);
        started.condition->kind = eg::ConditionKind::MouseOverStarted;
        started.condition->objectId = cubeId;
        started.action->kind = eg::ActionKind::ObjectNumber;
        started.action->objectId = cubeId;
        started.action->property = eg::ObjectProperty::PositionY;
        started.action->modify = eg::ModifyOp::Add;
        started.action->args = {"1"};
        const EventFixture ended = AddEventFixture(scene);
        ended.condition->kind = eg::ConditionKind::MouseOverEnded;
        ended.condition->objectId = cubeId;
        ended.action->kind = eg::ActionKind::ObjectNumber;
        ended.action->objectId = cubeId;
        ended.action->property = eg::ObjectProperty::PositionZ;
        ended.action->modify = eg::ModifyOp::Add;
        ended.action->args = {"1"};

        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        eg::InputSnapshot input = hoverTick(true);
        input.mouse.frame = 1;
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.y, 0.0F),
              "the first tick has no hover history");
        input = hoverTick(false);
        input.mouse.frame = 2;
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.z, 1.0F),
              "leaving the object ends the hover even after a blocking event");
        input = hoverTick(true);
        input.mouse.frame = 3;
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.y, 1.0F),
              "hovering again starts it");
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 0.0F),
              "the blocking event never ran");
    }
    {
        // Drag: capture survives leaving the object and clears on release;
        // deleting the object mid-drag is safe.
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture drag = AddEventFixture(scene);
        drag.condition->kind = eg::ConditionKind::ObjectDragging;
        drag.condition->objectId = cubeId;
        drag.condition->button = eg::MouseButton::Left;
        drag.action->kind = eg::ActionKind::ObjectNumber;
        drag.action->objectId = cubeId;
        drag.action->property = eg::ObjectProperty::PositionZ;
        drag.action->modify = eg::ModifyOp::Add;
        drag.action->args = {"1"};

        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        eg::InputSnapshot input = hoverTick(true);
        input.mouse.frame = 1;
        input.mouse.down = eg::MouseButtonMask(eg::MouseButton::Left);
        input.mouse.pressedEdge = eg::MouseButtonMask(eg::MouseButton::Left);
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.z, 1.0F),
              "a press on the object starts the drag");
        input = hoverTick(false); // the cursor left the object
        input.mouse.frame = 2;
        input.mouse.down = eg::MouseButtonMask(eg::MouseButton::Left);
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.z, 2.0F),
              "the drag keeps going after leaving the object");
        input = eg::InputSnapshot{};
        input.mouse.frame = 3;
        input.mouse.releasedEdge = eg::MouseButtonMask(eg::MouseButton::Left);
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.z, 2.0F),
              "releasing the button ends the drag");
        input = hoverTick(true);
        input.mouse.frame = 4;
        input.mouse.down = eg::MouseButtonMask(eg::MouseButton::Left);
        input.mouse.pressedEdge = eg::MouseButtonMask(eg::MouseButton::Left);
        runtime.Tick(scene, 1.0F / 60.0F, input);
        scene.RemoveObject(cubeId);
        input = eg::InputSnapshot{};
        input.mouse.frame = 5;
        input.mouse.down = eg::MouseButtonMask(eg::MouseButton::Left);
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(runtime.Sheet().conditions[0].opcode == eg::ConditionOp::AlwaysFalse,
              "the row of a deleted dragged object becomes always false");
    }
    {
        // One frame with eight ticks runs one pick.
        eg::Scene scene;
        std::uint64_t nearId = 0;
        std::uint64_t farId = 0;
        makePairScene(scene, 0, nearId, farId);
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        eg::InputSnapshot input = hoverTick(true);
        input.mouse.frame = 7;
        for (int tick = 0; tick < 8; ++tick)
            runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(runtime.Stats().mousePickFrames == 1,
              "eight ticks of one frame run one pick");
    }
    {
        // A sheet without mouse rows does no picking.
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::KeyPressed;
        fixture.condition->key = eg::KeyCode::W;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        eg::InputSnapshot input = hoverTick(true);
        input.mouse.frame = 1;
        runtime.Tick(scene, 1.0F / 60.0F, input);
        Check(runtime.Stats().mousePickTests == 0,
              "a sheet without mouse rows does no picking");
    }
    {
        // The same snapshot sequence gives the same result twice.
        const auto run = [&]() {
            eg::Scene scene;
            std::uint64_t nearId = 0;
            std::uint64_t farId = 0;
            makePairScene(scene, 0, nearId, farId);
            eg::EventRuntime runtime;
            runtime.Start(scene, {});
            for (std::uint32_t frame = 1; frame <= 5; ++frame) {
                eg::InputSnapshot input = hoverTick(frame % 2 == 1);
                input.mouse.frame = frame;
                runtime.Tick(scene, 1.0F / 60.0F, input);
            }
            return std::pair{scene.FindObject(nearId)->transform.position.y,
                             runtime.Stats().mousePickTests};
        };
        const auto first = run();
        const auto second = run();
        Check(NearlyEqual(first.first, second.first) && first.second == second.second,
              "the same snapshot sequence gives the same result");
    }
}

void TestCursorLock()
{
    std::string error;
    eg::Scene scene;
    eg::Event* event = scene.Events().AddEvent();
    eg::Condition* condition = scene.Events().AddCondition(event->id);
    condition->kind = eg::ConditionKind::CursorLocked;
    condition->negate = true;
    eg::Action* action = scene.Events().AddAction(event->id);
    action->kind = eg::ActionKind::SetCursorMode;
    action->mode = static_cast<std::uint8_t>(eg::CursorMode::Locked);
    Check(eg::ValidateEventSheet(scene.Events(), &error),
          "the cursor sheet validates: " + error);
    std::string document;
    Check(eg::SerializeScene(scene, document, &error),
          "a scene with cursor rows serializes: " + error);
    eg::Scene loaded;
    Check(eg::DeserializeScene(document, loaded, &error),
          "the cursor sheet loads back: " + error);
    Check(loaded.Events() == scene.Events(), "cursor rows round trip identically");
    {
        eg::EventSheet invalid;
        eg::Event* invalidEvent = invalid.AddEvent();
        eg::Action* row = invalid.AddAction(invalidEvent->id);
        row->kind = eg::ActionKind::SetCursorMode;
        row->mode = static_cast<std::uint8_t>(eg::CursorMode::Count);
        Check(!eg::ValidateEventSheet(invalid, &error),
              "a cursor mode past the enum is rejected");
        row->mode = static_cast<std::uint8_t>(eg::CursorMode::Hidden);
        Check(eg::ValidateEventSheet(invalid, &error), "a real cursor mode validates");
    }

    {
        // Start/Stop reset and the last write of the frame wins.
        eg::Scene runtimeScene;
        const EventFixture fixture = AddEventFixture(runtimeScene);
        fixture.condition->kind = eg::ConditionKind::AnyMouseButtonPressed;
        fixture.action->kind = eg::ActionKind::SetCursorMode;
        fixture.action->mode = static_cast<std::uint8_t>(eg::CursorMode::Hidden);
        eg::Action* second = runtimeScene.Events().AddAction(fixture.event->id);
        second->kind = eg::ActionKind::SetCursorMode;
        second->mode = static_cast<std::uint8_t>(eg::CursorMode::Locked);
        eg::EventRuntime runtime;
        runtime.Start(runtimeScene, {});
        Check(runtime.RequestedCursorMode() == eg::CursorMode::Normal,
              "a new run starts with the normal cursor");
        eg::InputSnapshot input;
        input.mouse.down = eg::MouseButtonMask(eg::MouseButton::Left);
        runtime.Tick(runtimeScene, 1.0F / 60.0F, input);
        Check(runtime.RequestedCursorMode() == eg::CursorMode::Locked,
              "the last cursor write of the frame wins");
        runtime.Stop();
        Check(runtime.RequestedCursorMode() == eg::CursorMode::Normal,
              "stopping the runtime resets the requested cursor");
    }
    {
        // The CursorLocked condition reads the snapshot.
        eg::Scene runtimeScene;
        const std::uint64_t cubeId = runtimeScene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(runtimeScene);
        fixture.condition->kind = eg::ConditionKind::CursorLocked;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->property = eg::ObjectProperty::PositionY;
        fixture.action->modify = eg::ModifyOp::Add;
        fixture.action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(runtimeScene, {});
        eg::InputSnapshot input;
        runtime.Tick(runtimeScene, 1.0F / 60.0F, input);
        Check(NearlyEqual(runtimeScene.FindObject(cubeId)->transform.position.y, 0.0F),
              "the locked condition is false when the mouse is free");
        input.mouse.locked = true;
        runtime.Tick(runtimeScene, 1.0F / 60.0F, input);
        Check(NearlyEqual(runtimeScene.FindObject(cubeId)->transform.position.y, 1.0F),
              "the locked condition reads the snapshot");

        eg::Scene negatedScene;
        const std::uint64_t negatedCube = negatedScene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture negated = AddEventFixture(negatedScene);
        negated.condition->kind = eg::ConditionKind::CursorLocked;
        negated.condition->negate = true;
        negated.action->kind = eg::ActionKind::ObjectNumber;
        negated.action->objectId = negatedCube;
        negated.action->property = eg::ObjectProperty::PositionY;
        negated.action->modify = eg::ModifyOp::Add;
        negated.action->args = {"1"};
        eg::EventRuntime negatedRuntime;
        negatedRuntime.Start(negatedScene, {});
        eg::InputSnapshot lockedInput;
        lockedInput.mouse.locked = true;
        negatedRuntime.Tick(negatedScene, 1.0F / 60.0F, lockedInput);
        Check(NearlyEqual(negatedScene.FindObject(negatedCube)->transform.position.y, 0.0F),
              "the negated locked condition is false while locked");
        negatedRuntime.Tick(negatedScene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(negatedScene.FindObject(negatedCube)->transform.position.y, 1.0F),
              "the negated locked condition runs when the cursor is free");
    }
    {
        // A lock-only sheet is the cheap path: mouse used, no ray or pick.
        eg::Scene runtimeScene;
        const EventFixture fixture = AddEventFixture(runtimeScene);
        fixture.condition->kind = eg::ConditionKind::CursorLocked;
        eg::EventRuntime runtime;
        runtime.Start(runtimeScene, {});
        Check(runtime.Sheet().usesMouse() && !runtime.Sheet().mouse.objectPick &&
                  !runtime.Sheet().mouse.ground,
              "a lock-only sheet uses the mouse but needs no ray or pick");
    }
    {
        eg::Scene keyboardScene;
        const EventFixture fixture = AddEventFixture(keyboardScene);
        fixture.condition->kind = eg::ConditionKind::KeyPressed;
        eg::EventRuntime runtime;
        runtime.Start(keyboardScene, {});
        Check(!runtime.Sheet().usesMouse(),
              "a keyboard-only sheet still does not use the mouse");
    }

    // The pure policy table.
    {
        const auto check = [](const eg::CursorLockInputs& inputs,
                              const eg::CursorMode previous, const eg::CursorMode effective,
                              const bool lockedByGame, const bool discard,
                              const char* message) {
            const eg::CursorLockDecision decision = eg::ResolveCursorLock(inputs, previous);
            Check(decision.effective == effective && decision.lockedByGame == lockedByGame &&
                      decision.discardNextDelta == discard, message);
        };
        eg::CursorLockInputs inputs;
        inputs.requested = eg::CursorMode::Locked;
        inputs.playing = true;
        check(inputs, eg::CursorMode::Normal, eg::CursorMode::Locked, true, true,
              "a focused playing lock request locks the cursor");
        check(inputs, eg::CursorMode::Locked, eg::CursorMode::Locked, true, false,
              "staying locked does not discard the delta");
        eg::CursorLockInputs stopped = inputs;
        stopped.playing = false;
        check(stopped, eg::CursorMode::Locked, eg::CursorMode::Normal, false, true,
              "Stop releases the cursor");
        eg::CursorLockInputs paused = inputs;
        paused.paused = true;
        check(paused, eg::CursorMode::Locked, eg::CursorMode::Normal, false, true,
              "Pause releases the cursor");
        eg::CursorLockInputs unfocused = inputs;
        unfocused.windowFocused = false;
        check(unfocused, eg::CursorMode::Locked, eg::CursorMode::Normal, false, true,
              "losing focus releases the cursor");
        eg::CursorLockInputs alt = inputs;
        alt.altHeld = true;
        check(alt, eg::CursorMode::Locked, eg::CursorMode::Normal, false, true,
              "Alt releases the cursor");
        check(inputs, eg::CursorMode::Normal, eg::CursorMode::Locked, true, true,
              "letting go of Alt locks the cursor again");
        eg::CursorLockInputs popup = inputs;
        popup.blockedByUi = true;
        check(popup, eg::CursorMode::Locked, eg::CursorMode::Normal, false, true,
              "an open popup releases the cursor");
        eg::CursorLockInputs flying = inputs;
        flying.cameraFlying = true;
        check(flying, eg::CursorMode::Normal, eg::CursorMode::Locked, false, true,
              "a flying camera locks the cursor, but not for the game");
        eg::CursorLockInputs editFly = inputs;
        editFly.playing = false;
        editFly.cameraFlying = true;
        check(editFly, eg::CursorMode::Normal, eg::CursorMode::Locked, false, true,
              "the camera fly locks in edit mode too");
        eg::CursorLockInputs hidden = inputs;
        hidden.requested = eg::CursorMode::Hidden;
        check(hidden, eg::CursorMode::Normal, eg::CursorMode::Hidden, false, true,
              "a hidden request hides without locking");
    }
}

void TestEventHistory()
{
    eg::Scene scene;
    scene.AddObject(eg::ObjectType::Cube);
    eg::editor::EditorHistory history;

    const eg::EventSheet before = scene.Events();
    eg::Event* event = scene.Events().AddEvent();
    scene.Events().AddCondition(event->id)->kind = eg::ConditionKind::KeyPressed;
    const eg::EventSheet after = scene.Events();

    history.PushEventSheetEdit(before, after);
    Check(history.Undo(scene), "an event sheet edit can be undone");
    Check(scene.Events() == before, "undo restores the sheet exactly");
    Check(history.Redo(scene), "an event sheet edit can be redone");
    Check(scene.Events() == after, "redo restores the edited sheet");

    history.PushEventSheetEdit(scene.Events(), scene.Events());
    Check(history.Undo(scene), "an identical edit is not pushed");
    Check(scene.Events() == before, "the previous edit is still the one undone");

    const eg::editor::SceneSnapshot snapshotBefore{
        scene.Objects(), scene.HemisphereLights(), scene.Events()};
    scene.Events().AddEvent();
    const eg::editor::SceneSnapshot snapshotAfter{
        scene.Objects(), scene.HemisphereLights(), scene.Events()};
    history.PushSceneSnapshot(snapshotBefore, snapshotAfter);
    Check(history.Undo(scene) && scene.Events() == snapshotBefore.eventSheet,
          "snapshot undo restores the event sheet");
    Check(history.Redo(scene) && scene.Events() == snapshotAfter.eventSheet,
          "snapshot redo restores the edited sheet");

    // Dirty detection is a serialized comparison, so a sheet edit changes the
    // document and saving the scene clears it again.
    std::string saved;
    std::string error;
    Check(eg::SerializeScene(scene, saved, &error), "the scene serializes: " + error);
    eg::Scene savedScene = scene;
    scene.Events().AddEvent();
    std::string edited;
    Check(eg::SerializeScene(scene, edited, &error), "the edited scene serializes: " + error);
    Check(edited != saved, "a sheet edit makes the scene dirty");
    savedScene = scene; // the save
    std::string resaved;
    Check(eg::SerializeScene(savedScene, resaved, &error), "the saved scene serializes: " + error);
    Check(resaved == edited, "saving clears the dirty state");
}

void TestEventSheetInvariants()
{
    // Random edit sequences through the helper API must never break the
    // validated invariants (unique ids, limits, id counter, round trip).
    std::uint32_t seed = 0x12345678U;
    const auto next = [&seed]() {
        seed ^= seed << 13U;
        seed ^= seed >> 17U;
        seed ^= seed << 5U;
        return seed;
    };
    eg::EventSheet sheet;
    for (int operation = 0; operation < 4000; ++operation) {
        const std::uint32_t choice = next() % 13U;
        eg::Event* event =
            sheet.events.empty() ? nullptr : &sheet.events[next() % sheet.events.size()];
        switch (choice) {
        case 0: sheet.AddEvent(); break;
        case 1: if (event) sheet.DuplicateEvent(event->id); break;
        case 2: if (event) sheet.RemoveEvent(event->id); break;
        case 3: if (event) sheet.MoveEvent(event->id, (next() & 1U) != 0 ? 1 : -1); break;
        case 4: if (event) sheet.AddCondition(event->id); break;
        case 5:
            if (event && !event->conditions.empty())
                sheet.DuplicateCondition(
                    event->id, event->conditions[next() % event->conditions.size()].id);
            break;
        case 6:
            if (event && !event->conditions.empty())
                sheet.RemoveCondition(
                    event->id, event->conditions[next() % event->conditions.size()].id);
            break;
        case 7:
            if (event && !event->conditions.empty())
                sheet.MoveCondition(
                    event->id, event->conditions[next() % event->conditions.size()].id,
                    (next() & 1U) != 0 ? 1 : -1);
            break;
        case 8: if (event) sheet.AddAction(event->id); break;
        case 9:
            if (event && !event->actions.empty())
                sheet.DuplicateAction(event->id,
                                      event->actions[next() % event->actions.size()].id);
            break;
        case 10:
            if (event && !event->actions.empty())
                sheet.RemoveAction(event->id,
                                   event->actions[next() % event->actions.size()].id);
            break;
        case 11:
            if (event && !event->actions.empty())
                sheet.MoveAction(event->id, event->actions[next() % event->actions.size()].id,
                                 (next() & 1U) != 0 ? 1 : -1);
            break;
        case 12: {
            if (sheet.events.empty())
                break;
            eg::Scene scene;
            scene.SetEventSheet(sheet);
            std::string document;
            std::string error;
            Check(eg::SerializeScene(scene, document, &error),
                  "a fuzzed sheet serializes: " + error);
            eg::Scene reloaded;
            Check(eg::DeserializeScene(document, reloaded, &error),
                  "a fuzzed sheet loads back: " + error);
            Check(reloaded.Events() == sheet, "the fuzzed sheet round trips exactly");
            sheet = reloaded.Events();
            break;
        }
        default: break;
        }
        std::string error;
        if (!eg::ValidateEventSheet(sheet, &error)) {
            std::cerr << "fuzz failure at operation " << operation << " (choice "
                      << choice << "): " << error << '\n';
            Check(false, "event sheet invariants hold after every operation");
        }
    }
}

void TestNumericPolicy()
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float infinity = std::numeric_limits<float>::infinity();

    Check(NearlyEqual(eg::SafeClamp(5.0F, 10.0F, 0.0F), 5.0F),
          "reversed clamp bounds are swapped");
    Check(NearlyEqual(eg::SafeClamp(-5.0F, 10.0F, 0.0F), 0.0F),
          "a value below the swapped range clamps to the minimum");
    Check(NearlyEqual(eg::SafeClamp(15.0F, 10.0F, 0.0F), 10.0F),
          "a value above the swapped range clamps to the maximum");
    Check(std::isnan(eg::SafeClamp(nan, 0.0F, 1.0F)), "clamping NaN stays NaN");
    Check(std::isnan(eg::SafeClamp(0.5F, nan, 1.0F)), "a NaN bound makes the result NaN");
    Check(std::isnan(eg::SafeClamp(0.5F, 0.0F, infinity)),
          "an infinite bound makes the result NaN");

    for (std::size_t index = 0; index < static_cast<std::size_t>(eg::CompareOp::Count); ++index) {
        const auto op = static_cast<eg::CompareOp>(index);
        Check(!eg::Compare(nan, op, 1.0F), "NaN never satisfies a comparison");
        Check(!eg::Compare(1.0F, op, nan), "NaN on the right never satisfies a comparison");
    }
    Check(eg::Compare(1.0F, eg::CompareOp::Equal, 1.0F + 1.0e-6F),
          "equality uses the relative tolerance");

    float result = 0.0F;
    Check(!eg::SafeDivide(1.0F, 0.0F, result), "dividing by zero is refused");
    Check(!eg::SafeDivide(1.0F, -0.0F, result), "dividing by negative zero is refused");
    Check(!eg::SafeDivide(1.0F, 1.0e-20F, result), "a near-zero divisor is refused");
    Check(eg::SafeDivide(6.0F, 3.0F, result) && NearlyEqual(result, 2.0F),
          "a valid division returns its result");

    float target = 7.0F;
    Check(!eg::CheckedWrite(target, nan) && target == 7.0F, "a NaN write is refused");
    Check(!eg::CheckedWrite(target, infinity) && target == 7.0F,
          "an infinite write is refused");
    Check(!eg::CheckedWrite(target, 1.0e8F) && target == 7.0F,
          "an oversized write is refused");
    Check(eg::CheckedWrite(target, 5.0F) && target == 5.0F, "a valid write is applied");

    // Invalid values are injected at run time through a reader: constant
    // forms such as sqrt(-1) are compile errors after the math-safety work.
    const auto readerFromContext = [](void* context, std::uint64_t, eg::ObjectProperty) {
        return *static_cast<const float*>(context);
    };
    const auto evaluateWith = [readerFromContext](const char* text, const float value) {
        eg::CompiledExpression expression;
        eg::ExpressionError error;
        Check(eg::CompileExpression(text, {}, expression, &error),
              std::string("expression compiles: ") + text);
        eg::ExpressionEnvironment environment;
        environment.readObject = readerFromContext;
        environment.objectContext = const_cast<float*>(&value);
        return eg::EvaluateExpression(expression, environment);
    };
    Check(std::isnan(evaluateWith("sqrt(obj(1).X)", -1.0F)),
          "sqrt of a negative is NaN, not a crash");
    Check(std::isnan(evaluateWith("ln(obj(1).X)", 0.0F)), "ln(0) is undefined, not infinite");
    Check(std::isnan(evaluateWith("asin(obj(1).X)", 2.0F)),
          "asin outside [-1, 1] is undefined");
    Check(std::isnan(evaluateWith("pow(obj(1).X, -1)", 0.0F)),
          "pow overflow is undefined, not infinite");
    Check(NearlyEqual(EvaluateText("clamp(5, 10, 0)"), 5.0F),
          "expression clamp swaps reversed bounds");
    Check(std::isnan(evaluateWith("clamp(1, 0, obj(1).X)", nan)),
          "expression clamp with a NaN bound stays NaN");
    Check(std::isnan(evaluateWith("sqrt(obj(1).X) / 2", -1.0F)),
          "a NaN propagates through arithmetic");

    // Every modification against hostile operands either writes a finite,
    // bounded transform or leaves it bit-identical.
    for (std::size_t opIndex = 0; opIndex < static_cast<std::size_t>(eg::ModifyOp::Count);
         ++opIndex) {
        const auto modify = static_cast<eg::ModifyOp>(opIndex);
        for (const float value : {0.0F, -0.0F, 1.0e-20F, 1.0F, nan, 1.0e30F * 1.0e30F}) {
            for (std::size_t propertyIndex = 0;
                 propertyIndex < static_cast<std::size_t>(eg::ObjectProperty::Count);
                 ++propertyIndex) {
                const auto property = static_cast<eg::ObjectProperty>(propertyIndex);
                eg::SceneObject object;
                object.type = eg::ObjectType::Cube;
                object.transform.position = {1.5F, -2.0F, 3.5F};
                object.transform.scale = {2.0F, 3.0F, 4.0F};
                const eg::Vec3 position = object.transform.position;
                const eg::Vec3 scale = object.transform.scale;
                const bool written = eg::WriteObjectProperty(object, property, modify, value, {});
                if (!written) {
                    Check(object.transform.position == position &&
                              object.transform.scale == scale,
                          "a rejected write leaves the transform untouched");
                } else {
                    const eg::Vec3& writtenPosition = object.transform.position;
                    const eg::Vec3& writtenScale = object.transform.scale;
                    Check(std::isfinite(writtenPosition.x) &&
                              std::isfinite(writtenPosition.y) &&
                              std::isfinite(writtenPosition.z) &&
                              std::isfinite(writtenScale.x) && std::isfinite(writtenScale.y) &&
                              std::isfinite(writtenScale.z) &&
                              std::abs(writtenPosition.x) <= eg::kMaximumTransformValue &&
                              std::abs(writtenPosition.y) <= eg::kMaximumTransformValue &&
                              std::abs(writtenPosition.z) <= eg::kMaximumTransformValue &&
                              std::abs(writtenScale.x) <= eg::kMaximumTransformValue &&
                              std::abs(writtenScale.y) <= eg::kMaximumTransformValue &&
                              std::abs(writtenScale.z) <= eg::kMaximumTransformValue,
                          "an accepted write stays finite and bounded");
                }
            }
        }
    }
}

void TestDistanceConditionWithInvalidConstant()
{
    for (std::size_t index = 0; index < static_cast<std::size_t>(eg::CompareOp::Count); ++index) {
        const auto op = static_cast<eg::CompareOp>(index);
        eg::Scene scene;
        const std::uint64_t first = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t second = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(second)->transform.position = {3.0F, 4.0F, 0.0F};
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* condition = scene.Events().AddCondition(event->id);
        condition->kind = eg::ConditionKind::ObjectDistance;
        condition->objectId = first;
        condition->otherObjectId = second;
        condition->compare = op;
        condition->value = "sqrt(-1)"; // NaN constant
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = first;
        action->property = eg::ObjectProperty::PositionY;
        action->modify = eg::ModifyOp::Add;
        action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        for (int tick = 0; tick < 5; ++tick)
            runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(first)->transform.position.y, 0.0F),
              "a NaN distance constant never satisfies any comparison");
    }
    {
        // A finite negative constant is decided without the squared path.
        eg::Scene scene;
        const std::uint64_t first = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t second = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(second)->transform.position = {3.0F, 4.0F, 0.0F};
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* condition = scene.Events().AddCondition(event->id);
        condition->kind = eg::ConditionKind::ObjectDistance;
        condition->objectId = first;
        condition->otherObjectId = second;
        condition->compare = eg::CompareOp::Greater;
        condition->value = "-1";
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = first;
        action->property = eg::ObjectProperty::PositionY;
        action->modify = eg::ModifyOp::Add;
        action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(first)->transform.position.y, 1.0F),
              "a distance greater than a negative constant is always true");
    }
}

void TestObjectIdsAreNotReused()
{
    eg::Scene scene;
    scene.AddObject(eg::ObjectType::Cube);
    scene.AddObject(eg::ObjectType::Cube);
    const std::uint64_t doomed = scene.AddObject(eg::ObjectType::Cube).id;
    Check(scene.RemoveObject(doomed), "the highest object id is deleted");

    std::string document;
    std::string error;
    Check(eg::SerializeScene(scene, document, &error), "the scene serializes: " + error);
    Check(document.find("\"nextIds\"") != std::string::npos,
          "the id counters are part of the document");
    eg::Scene reloaded;
    Check(eg::DeserializeScene(document, reloaded, &error), "the scene loads: " + error);
    const std::uint64_t fresh = reloaded.AddObject(eg::ObjectType::Cube).id;
    Check(fresh != doomed, "a deleted object's id is never reused after reload");
    Check(fresh > doomed, "the id counter continues past the deleted id");

    // Older v10 documents without the counters fall back to max id + 1 and
    // can reuse the deleted top id - a documented limitation.
    const auto start = document.find(",\n  \"nextIds\"");
    Check(start != std::string::npos, "the counter block can be located");
    const auto end = document.find('}', start);
    Check(end != std::string::npos, "the counter block ends");
    document.erase(start, end - start + 1);
    eg::Scene fallback;
    Check(eg::DeserializeScene(document, fallback, &error),
          "a v10 document without counters still loads: " + error);
    const std::uint64_t fallbackId = fallback.AddObject(eg::ObjectType::Cube).id;
    Check(fallbackId == doomed,
          "without the stored counter the deleted id is reused (documented limitation)");
}

void TestRotationProperties()
{
    const eg::BoundsProvider noProvider;
    eg::SceneObject cube;
    cube.type = eg::ObjectType::Cube;
    cube.transform.rotation = {30.0F, 190.0F, -45.0F};
    float value = 0.0F;
    Check(eg::ReadObjectProperty(cube, eg::ObjectProperty::RotationX, noProvider, value) &&
              NearlyEqual(value, 30.0F),
          "rotation X reads the stored pitch");
    Check(eg::ReadObjectProperty(cube, eg::ObjectProperty::RotationY, noProvider, value) &&
              NearlyEqual(value, -170.0F),
          "rotation Y reads wrapped to [-180, 180)");
    Check(eg::ReadObjectProperty(cube, eg::ObjectProperty::RotationZ, noProvider, value) &&
              NearlyEqual(value, -45.0F),
          "rotation Z reads the stored roll");

    Check(eg::WriteObjectProperty(cube, eg::ObjectProperty::RotationY, eg::ModifyOp::Set, 270.0F,
                                  noProvider),
          "a rotation can be written");
    Check(NearlyEqual(cube.transform.rotation.y, -90.0F),
          "written rotations are stored wrapped");
    Check(eg::WriteObjectProperty(cube, eg::ObjectProperty::RotationY, eg::ModifyOp::Add, 350.0F,
                                  noProvider),
          "a rotation can be added to");
    Check(NearlyEqual(cube.transform.rotation.y, -100.0F),
          "adding a rotation wraps across the seam");
    Check(!eg::WriteObjectProperty(cube, eg::ObjectProperty::RotationX, eg::ModifyOp::Set,
                                   std::numeric_limits<float>::quiet_NaN(), noProvider),
          "a non-finite rotation is rejected");
    Check(NearlyEqual(cube.transform.rotation.x, 30.0F),
          "the rejected write leaves the rotation untouched");

    Check(eg::ObjectPropertyFromString("rotation_y") == eg::ObjectProperty::RotationY,
          "rotation properties have stable file names");
    eg::CompiledExpression expression;
    eg::ExpressionError error;
    Check(eg::CompileExpression("obj(1).Yaw", {}, expression, &error) &&
              expression.code.size() == 1 &&
              expression.code[0].property == eg::ObjectProperty::RotationY,
          "Yaw is an expression alias for rotation Y");
    Check(eg::CompileExpression("obj(1).Pitch", {}, expression, &error) &&
              expression.code[0].property == eg::ObjectProperty::RotationX,
          "Pitch is an expression alias for rotation X");
    Check(eg::CompileExpression("obj(1).Roll", {}, expression, &error) &&
              expression.code[0].property == eg::ObjectProperty::RotationZ,
          "Roll is an expression alias for rotation Z");
}

void TestAngleActions()
{
    const auto forwardOf = [](const eg::SceneObject& object) {
        return eg::RotateVector(eg::RotationMatrix(object.transform.rotation),
                                {0.0F, 0.0F, 1.0F});
    };
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->conditions.clear();
        fixture.action->kind = eg::ActionKind::SetRotation;
        fixture.action->objectId = cubeId;
        fixture.action->args = {"10", "190", "-30"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        const eg::Vec3 rotation = scene.FindObject(cubeId)->transform.rotation;
        Check(NearlyEqual(rotation.x, 10.0F) && NearlyEqual(rotation.y, -170.0F) &&
                  NearlyEqual(rotation.z, -30.0F),
              "set rotation stores wrapped Euler angles");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->transform.rotation = {20.0F, 30.0F, 10.0F};
        const eg::Vec3 beforeUp = eg::RotateVector(
            eg::RotationMatrix(scene.FindObject(cubeId)->transform.rotation),
            {0.0F, 1.0F, 0.0F});
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->conditions.clear();
        fixture.action->kind = eg::ActionKind::RotateLocal;
        fixture.action->objectId = cubeId;
        fixture.action->localAxis = 1;
        fixture.action->args = {"45"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        const eg::Vec3 afterUp = eg::RotateVector(
            eg::RotationMatrix(scene.FindObject(cubeId)->transform.rotation),
            {0.0F, 1.0F, 0.0F});
        Check(NearlyEqual(beforeUp.x, afterUp.x) && NearlyEqual(beforeUp.y, afterUp.y) &&
                  NearlyEqual(beforeUp.z, afterUp.z),
              "a local rotation keeps the object's own axis fixed");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->transform.rotation = {20.0F, 30.0F, 10.0F};
        const eg::Vec3 beforeForward = forwardOf(*scene.FindObject(cubeId));
        const eg::Vec3 expected =
            eg::RotateVector(eg::AxisRotation(1, 90.0F), beforeForward);
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->conditions.clear();
        fixture.action->kind = eg::ActionKind::RotateWorld;
        fixture.action->objectId = cubeId;
        fixture.action->localAxis = 1;
        fixture.action->args = {"90"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        Check(eg::AngleBetweenDirections(expected, forwardOf(*scene.FindObject(cubeId))) <=
                  0.01F,
              "a world rotation applies after the object's rotation");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t sphereId = scene.AddObject(eg::ObjectType::Sphere).id;
        scene.FindObject(sphereId)->transform.rotation = {70.0F, -80.0F, 190.0F};
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->conditions.clear();
        fixture.action->kind = eg::ActionKind::MatchRotation;
        fixture.action->objectId = cubeId;
        fixture.action->otherObjectId = sphereId;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        const eg::Vec3 rotation = scene.FindObject(cubeId)->transform.rotation;
        Check(NearlyEqual(rotation.x, 70.0F) && NearlyEqual(rotation.y, -80.0F) &&
                  NearlyEqual(rotation.z, -170.0F),
              "match rotation copies the other object's wrapped rotation");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t sphereId = scene.AddObject(eg::ObjectType::Sphere).id;
        scene.FindObject(sphereId)->transform.position = {10.0F, 0.0F, 0.0F};
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->conditions.clear();
        fixture.action->kind = eg::ActionKind::LookAtObject;
        fixture.action->objectId = cubeId;
        fixture.action->otherObjectId = sphereId;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        Check(eg::AngleBetweenDirections(forwardOf(*scene.FindObject(cubeId)),
                                         {1.0F, 0.0F, 0.0F}) <= 0.1F,
              "look at object points local forward at it");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->conditions.clear();
        fixture.action->kind = eg::ActionKind::LookAtPosition;
        fixture.action->objectId = cubeId;
        fixture.action->args = {"0", "5", "0"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        Check(eg::AngleBetweenDirections(forwardOf(*scene.FindObject(cubeId)),
                                         {0.0F, 1.0F, 0.0F}) <= 0.1F,
              "look at position points local forward at the target");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->transform.rotation = {0.0F, 170.0F, 0.0F};
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->conditions.clear();
        fixture.action->kind = eg::ActionKind::RotateTowardAngle;
        fixture.action->objectId = cubeId;
        fixture.action->localAxis = 1;
        fixture.action->args = {"-170", "15"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.rotation.y, -175.0F),
              "rotate toward angle steps across the seam");
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.rotation.y, -170.0F),
              "rotate toward angle never overshoots");
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.rotation.y, -170.0F),
              "rotate toward angle stays at the target");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->transform.rotation = {5.0F, 6.0F, 7.0F};
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->conditions.clear();
        fixture.action->kind = eg::ActionKind::SetRotation;
        fixture.action->objectId = cubeId;
        fixture.action->args = {"sqrt(obj(" + std::to_string(cubeId) + ").X - 100)", "0", "0"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        const eg::Vec3 rotation = scene.FindObject(cubeId)->transform.rotation;
        Check(NearlyEqual(rotation.x, 5.0F) && NearlyEqual(rotation.y, 6.0F) &&
                  NearlyEqual(rotation.z, 7.0F),
              "a non-finite rotation result is skipped");
    }
}

void TestAngleConditions()
{
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->transform.rotation = {0.0F, 190.0F, 0.0F};
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::ObjectAngle;
        fixture.condition->objectId = cubeId;
        fixture.condition->axis = 1;
        fixture.condition->compare = eg::CompareOp::Greater;
        fixture.condition->value = "45";
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->property = eg::ObjectProperty::PositionX;
        fixture.action->modify = eg::ModifyOp::Set;
        fixture.action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 0.0F),
              "an angle condition reads the wrapped rotation (190 reads as -170)");
        scene.FindObject(cubeId)->transform.rotation.y = 90.0F;
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.x, 1.0F),
              "the angle condition passes when the angle matches");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t sphereId = scene.AddObject(eg::ObjectType::Sphere).id;
        scene.FindObject(sphereId)->transform.position = {0.0F, 0.0F, 10.0F};
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::ObjectFacingObject;
        fixture.condition->objectId = cubeId;
        fixture.condition->otherObjectId = sphereId;
        fixture.condition->axis = 2;
        fixture.condition->compare = eg::CompareOp::Less;
        fixture.condition->value = "5";
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->property = eg::ObjectProperty::PositionY;
        fixture.action->modify = eg::ModifyOp::Set;
        fixture.action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.y, 1.0F),
              "facing another object passes when it is in front");
        scene.FindObject(sphereId)->transform.position = {0.0F, 0.0F, -10.0F};
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.y, 1.0F),
              "facing another object fails when it is behind");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t sphereId = scene.AddObject(eg::ObjectType::Sphere).id;
        scene.FindObject(sphereId)->transform.rotation = {0.0F, 30.0F, 0.0F};
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::ObjectAngleBetween;
        fixture.condition->objectId = cubeId;
        fixture.condition->otherObjectId = sphereId;
        fixture.condition->compare = eg::CompareOp::Less;
        fixture.condition->value = "45";
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = cubeId;
        fixture.action->property = eg::ObjectProperty::PositionZ;
        fixture.action->modify = eg::ModifyOp::Set;
        fixture.action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.z, 1.0F),
              "the angle between two rotations is measured");
        scene.FindObject(sphereId)->transform.rotation.y = 60.0F;
        runtime.Tick(scene, 0.016F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->transform.position.z, 1.0F),
              "the angle-between condition stops matching a larger angle");
    }
    {
        eg::Scene scene;
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* condition = scene.Events().AddCondition(event->id);
        condition->kind = eg::ConditionKind::ObjectFacingObject;
        condition->objectId = 1;
        condition->otherObjectId = 2;
        condition->axis = 2;
        condition->compare = eg::CompareOp::Less;
        condition->value = "30";
        std::string document;
        std::string error;
        Check(eg::SerializeScene(scene, document, &error),
              "a scene with an axis condition serializes: " + error);
        Check(document.find("\"axis\": 2") != std::string::npos,
              "the condition axis is written");
        eg::Scene loaded;
        Check(eg::DeserializeScene(document, loaded, &error),
              "the document loads back: " + error);
        Check(loaded.Events() == scene.Events(), "the condition axis round trips");
    }
}

void TestTransparencyConditions()
{
    eg::Material material;
    Check(NearlyEqual(eg::EffectiveOpacity(material), 1.0F),
          "an opaque material is fully opaque");
    material.opacity = 0.25F;
    Check(NearlyEqual(eg::EffectiveOpacity(material), 1.0F),
          "opacity is ignored for opaque surfaces");
    material.surfaceType = eg::SurfaceType::Cutout;
    Check(NearlyEqual(eg::EffectiveOpacity(material), 1.0F),
          "cutout surfaces output alpha one");
    material.surfaceType = eg::SurfaceType::Fade;
    Check(NearlyEqual(eg::EffectiveOpacity(material), 0.25F),
          "fade surfaces use the material opacity");
    material.opacity = 2.0F;
    Check(NearlyEqual(eg::EffectiveOpacity(material), 1.0F), "opacity clamps to one");
    material.opacity = -1.0F;
    Check(NearlyEqual(eg::EffectiveOpacity(material), 0.0F), "opacity clamps to zero");

    eg::SceneObject cube;
    cube.type = eg::ObjectType::Cube;
    cube.material.surfaceType = eg::SurfaceType::Fade;
    cube.material.opacity = 0.4F;
    float opacity = 0.0F;
    Check(eg::ObjectOpacity(cube, opacity) && NearlyEqual(opacity, 0.4F),
          "a primitive reads its material");
    Check(eg::ObjectBlends(cube) && !eg::ObjectFullyOpaque(cube),
          "a fade object blends and is not fully opaque");

    eg::SceneObject model;
    model.type = eg::ObjectType::Model;
    Check(eg::ObjectOpacity(model, opacity) && NearlyEqual(opacity, 1.0F),
          "a model with no slots reads as opaque");
    eg::Material slotA;
    slotA.surfaceType = eg::SurfaceType::Fade;
    slotA.opacity = 0.5F;
    eg::Material slotB;
    model.materialSlots = {slotA, slotB};
    Check(eg::ObjectOpacity(model, opacity) && NearlyEqual(opacity, 0.5F),
          "model opacity is the minimum over slots");
    Check(eg::ObjectBlends(model), "a model blends when any slot blends");
    Check(!eg::ObjectFullyOpaque(model), "a model is opaque only when all slots are");

    eg::SceneObject light;
    light.type = eg::ObjectType::DirectionalLight;
    Check(!eg::ObjectOpacity(light, opacity), "a light has no opacity");
    Check(!eg::ReadObjectProperty(light, eg::ObjectProperty::Transmission, {}, opacity),
          "a light has no transparency properties");
    Check(!eg::WriteObjectProperty(cube, eg::ObjectProperty::Opacity, eg::ModifyOp::Set, 0.5F,
                                   {}),
          "opacity is read-only from events");
    Check(eg::ReadObjectProperty(cube, eg::ObjectProperty::Opacity, {}, opacity) &&
              NearlyEqual(opacity, 0.4F),
          "opacity reads through the object property reader");

    const auto runWithCondition = [](const eg::ConditionKind kind, const std::uint8_t mode,
                                     const eg::ObjectType type, const bool negate,
                                     const eg::SurfaceType surfaceType,
                                     const float materialOpacity) {
        eg::Scene scene;
        const std::uint64_t objectId = scene.AddObject(type).id;
        scene.FindObject(objectId)->material.surfaceType = surfaceType;
        scene.FindObject(objectId)->material.opacity = materialOpacity;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = kind;
        fixture.condition->objectId = objectId;
        fixture.condition->mode = mode;
        fixture.condition->negate = negate;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = objectId;
        fixture.action->property = eg::ObjectProperty::PositionY;
        fixture.action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        return NearlyEqual(scene.FindObject(objectId)->transform.position.y, 1.0F);
    };
    Check(runWithCondition(eg::ConditionKind::ObjectSurfaceType, 2, eg::ObjectType::Cube, false,
                           eg::SurfaceType::Fade, 0.5F),
          "the surface type condition fires for a matching material");
    Check(!runWithCondition(eg::ConditionKind::ObjectSurfaceType, 2, eg::ObjectType::Cube, false,
                            eg::SurfaceType::Opaque, 0.5F),
          "the surface type condition does not fire for another type");
    Check(runWithCondition(eg::ConditionKind::ObjectTransparencyState, 1,
                           eg::ObjectType::Cube, false, eg::SurfaceType::Fade, 0.5F),
          "the partially transparent state fires");
    Check(runWithCondition(eg::ConditionKind::ObjectTransparencyState, 3,
                           eg::ObjectType::Cube, false, eg::SurfaceType::Transparent, 0.8F),
          "the blending state fires");
    Check(!runWithCondition(eg::ConditionKind::ObjectSurfaceType, 0,
                            eg::ObjectType::DirectionalLight, true, eg::SurfaceType::Opaque,
                            1.0F),
          "a light never fires a transparency condition, even under NOT");
}

void TestCollisionAndTransparencyModel()
{
    const std::pair<eg::ConditionKind, std::uint8_t> kinds[] = {
        {eg::ConditionKind::ObjectCollision, 2},
        {eg::ConditionKind::ObjectCollisionStarted, 1},
        {eg::ConditionKind::ObjectCollisionEnded, 0},
        {eg::ConditionKind::ObjectInside, 1},
        {eg::ConditionKind::ObjectSurfaceType, 3},
        {eg::ConditionKind::ObjectTransparencyState, 2},
    };
    eg::Scene scene;
    eg::Event* event = scene.Events().AddEvent();
    for (const auto& [kind, mode] : kinds) {
        eg::Condition* condition = scene.Events().AddCondition(event->id);
        condition->kind = kind;
        condition->objectId = 1;
        condition->otherObjectId = 2;
        condition->mode = mode;
    }
    std::string document;
    std::string error;
    Check(eg::SerializeScene(scene, document, &error),
          "a scene with the new conditions serializes: " + error);
    Check(document.find("\"mode\": 2") != std::string::npos, "the condition mode is written");
    eg::Scene loaded;
    Check(eg::DeserializeScene(document, loaded, &error), "the document loads back: " + error);
    Check(loaded.Events() == scene.Events(), "the new condition kinds and modes round trip");

    eg::Scene plain;
    eg::Event* plainEvent = plain.Events().AddEvent();
    eg::Condition* plainCondition = plain.Events().AddCondition(plainEvent->id);
    plainCondition->kind = eg::ConditionKind::ObjectCollision;
    Check(eg::SerializeScene(plain, document, &error), "a zero mode serializes");
    Check(document.find("\"mode\"") == std::string::npos, "a zero mode is not written");
    eg::Scene plainLoaded;
    Check(eg::DeserializeScene(document, plainLoaded, &error) &&
              plainLoaded.Events() == plain.Events(),
          "a document without a mode loads with the default");

    const auto withMode = [](const std::string& text, const std::string& mode) {
        std::string result = text;
        const std::string from = "\"type\": \"object_collision\"";
        const auto position = result.find(from);
        Check(position != std::string::npos, "the test document has a collision condition");
        result.replace(position, from.size(), from + ", " + mode);
        return result;
    };
    {
        eg::Scene rejected;
        Check(!eg::DeserializeScene(withMode(document, "\"mode\": 9"), rejected, &error),
              "a mode above the format range is rejected");
    }
    {
        eg::Scene rejected;
        Check(!eg::DeserializeScene(withMode(document, "\"mode\": 3"), rejected, &error),
              "a mode above the kind's range is rejected");
    }

    Check(eg::ToString(eg::ConditionKind::ObjectCollision) == "object_collision" &&
              eg::ToString(eg::ConditionKind::ObjectTransparencyState) ==
                  "object_transparency_state" &&
              eg::ToString(eg::ObjectProperty::Opacity) == "opacity" &&
              eg::ToString(eg::ObjectProperty::AlphaCutoff) == "alpha_cutoff" &&
              eg::ToString(eg::ObjectProperty::Transmission) == "transmission",
          "the new stable names are spelled as documented");
    for (std::size_t index = 0; index < static_cast<std::size_t>(eg::ConditionKind::Count);
         ++index) {
        for (std::size_t other = index + 1;
             other < static_cast<std::size_t>(eg::ConditionKind::Count); ++other)
            Check(eg::ToString(static_cast<eg::ConditionKind>(index)) !=
                      eg::ToString(static_cast<eg::ConditionKind>(other)),
                  "condition kind names are unique");
    }
    for (std::size_t index = 0; index < static_cast<std::size_t>(eg::ObjectProperty::Count);
         ++index) {
        for (std::size_t other = index + 1;
             other < static_cast<std::size_t>(eg::ObjectProperty::Count); ++other)
            Check(eg::ToString(static_cast<eg::ObjectProperty>(index)) !=
                      eg::ToString(static_cast<eg::ObjectProperty>(other)),
                  "object property names are unique");
    }

    const std::string collisionSentence =
        eg::DescribeCondition(scene, scene.Events().events[0].conditions[0]);
    Check(collisionSentence.find("colliding") != std::string::npos &&
              collisionSentence.find("mesh") != std::string::npos,
          "the collision sentence names the objects and the shape");
    eg::Condition surface;
    surface.kind = eg::ConditionKind::ObjectSurfaceType;
    surface.mode = 2;
    Check(eg::DescribeCondition(scene, surface).find("Fade") != std::string::npos,
          "the surface type sentence names the mode");
}

// Moves `movedId` to the target object's X every tick through a real
// SetPosition action, so the runtime's caches are invalidated the way they
// are during play (direct scene edits are not seen by the runtime).
std::uint64_t AddPositionDriver(eg::Scene& scene, const std::uint64_t movedId)
{
    const std::uint64_t targetId = scene.AddObject(eg::ObjectType::Cube).id;
    eg::Event* event = scene.Events().AddEvent();
    eg::Action* action = scene.Events().AddAction(event->id);
    action->kind = eg::ActionKind::SetPosition;
    action->objectId = movedId;
    action->args = {"obj(" + std::to_string(targetId) + ").X", "0", "0"};
    return targetId;
}

void TestCollisionConditions()
{
    const auto tick = [](eg::Scene& scene, eg::EventRuntime& runtime, const int count = 1,
                         const eg::InputSnapshot& input = eg::InputSnapshot{}) {
        for (int index = 0; index < count; ++index)
            runtime.Tick(scene, 1.0F / 60.0F, input);
    };
    {
        eg::Scene scene;
        const std::uint64_t first = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t second = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t target = AddPositionDriver(scene, second);
        const std::uint64_t counter = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(counter)->transform.position = {100.0F, 0.0F, 0.0F};
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::ObjectCollision;
        fixture.condition->objectId = first;
        fixture.condition->otherObjectId = second;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = counter;
        fixture.action->property = eg::ObjectProperty::PositionY;
        fixture.action->modify = eg::ModifyOp::Add;
        fixture.action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        scene.FindObject(target)->transform.position = {0.5F, 0.0F, 0.0F};
        tick(scene, runtime);
        Check(scene.FindObject(counter)->transform.position.y == 1.0F,
              "overlapping cubes collide");
        scene.FindObject(target)->transform.position = {1.0F, 0.0F, 0.0F};
        tick(scene, runtime);
        Check(scene.FindObject(counter)->transform.position.y == 1.0F,
              "touching cubes do not collide");
        scene.FindObject(target)->transform.position = {2.0F, 0.0F, 0.0F};
        tick(scene, runtime);
        Check(scene.FindObject(counter)->transform.position.y == 1.0F,
              "separated cubes do not collide");
        scene.FindObject(target)->transform.position = {0.5F, 0.0F, 0.0F};
        tick(scene, runtime);
        Check(scene.FindObject(counter)->transform.position.y == 2.0F,
              "the pair collides again after moving back");

        fixture.condition->mode = 1; // oriented box
        tick(scene, runtime);
        Check(scene.FindObject(counter)->transform.position.y == 3.0F,
              "the oriented box mode collides for overlapping boxes");
    }
    {
        eg::Scene scene;
        const std::uint64_t first = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t second = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t target = AddPositionDriver(scene, second);
        const std::uint64_t counter = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(counter)->transform.position = {100.0F, 0.0F, 0.0F};
        const EventFixture started = AddEventFixture(scene);
        started.condition->kind = eg::ConditionKind::ObjectCollisionStarted;
        started.condition->objectId = first;
        started.condition->otherObjectId = second;
        started.action->kind = eg::ActionKind::ObjectNumber;
        started.action->objectId = counter;
        started.action->property = eg::ObjectProperty::PositionY;
        started.action->modify = eg::ModifyOp::Add;
        started.action->args = {"1"};
        const EventFixture ended = AddEventFixture(scene);
        ended.condition->kind = eg::ConditionKind::ObjectCollisionEnded;
        ended.condition->objectId = first;
        ended.condition->otherObjectId = second;
        ended.action->kind = eg::ActionKind::ObjectNumber;
        ended.action->objectId = counter;
        ended.action->property = eg::ObjectProperty::PositionZ;
        ended.action->modify = eg::ModifyOp::Add;
        ended.action->args = {"1"};
        eg::EventRuntime runtime;
        scene.FindObject(target)->transform.position = {2.0F, 0.0F, 0.0F};
        scene.FindObject(second)->transform.position = {2.0F, 0.0F, 0.0F};
        runtime.Start(scene, {});
        tick(scene, runtime, 2);
        Check(scene.FindObject(counter)->transform.position.y == 0.0F,
              "started does not fire while separated");
        scene.FindObject(target)->transform.position = {0.5F, 0.0F, 0.0F};
        tick(scene, runtime, 2);
        Check(scene.FindObject(counter)->transform.position.y == 1.0F,
              "started fires on entry");
        tick(scene, runtime, 3);
        Check(scene.FindObject(counter)->transform.position.y == 1.0F,
              "started fires exactly once");
        scene.FindObject(target)->transform.position = {2.0F, 0.0F, 0.0F};
        tick(scene, runtime, 2);
        Check(scene.FindObject(counter)->transform.position.z == 1.0F,
              "ended fires on exit");
        tick(scene, runtime, 2);
        Check(scene.FindObject(counter)->transform.position.z == 1.0F,
              "ended fires exactly once");
    }
    {
        // The edge state is rolled every tick, so an earlier false condition
        // (short-circuit) cannot make a later tick look like a new start.
        eg::Scene scene;
        const std::uint64_t first = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t second = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t target = AddPositionDriver(scene, second);
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* key = scene.Events().AddCondition(event->id);
        key->kind = eg::ConditionKind::KeyPressed;
        key->key = eg::KeyCode::W;
        eg::Condition* started = scene.Events().AddCondition(event->id);
        started->kind = eg::ConditionKind::ObjectCollisionStarted;
        started->objectId = first;
        started->otherObjectId = second;
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = first;
        action->property = eg::ObjectProperty::PositionY;
        action->modify = eg::ModifyOp::Add;
        action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        scene.FindObject(target)->transform.position = {2.0F, 0.0F, 0.0F};
        tick(scene, runtime);
        scene.FindObject(target)->transform.position = {0.5F, 0.0F, 0.0F};
        tick(scene, runtime, 2);
        eg::InputSnapshot pressed;
        pressed.down.set(static_cast<std::size_t>(eg::KeyCode::W));
        pressed.anyDown = true;
        tick(scene, runtime, 1, pressed);
        Check(scene.FindObject(first)->transform.position.y == 0.0F,
              "a start that happened while the event was short-circuited is not replayed");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        const EventFixture missing = AddEventFixture(scene);
        missing.condition->kind = eg::ConditionKind::ObjectCollision;
        missing.condition->objectId = cubeId;
        missing.condition->otherObjectId = 999;
        missing.condition->negate = true;
        missing.action->kind = eg::ActionKind::ObjectNumber;
        missing.action->objectId = cubeId;
        missing.action->property = eg::ObjectProperty::PositionY;
        missing.action->args = {"1"};
        const EventFixture light = AddEventFixture(scene);
        light.condition->kind = eg::ConditionKind::ObjectCollision;
        light.condition->objectId = cubeId;
        light.condition->otherObjectId = lightId;
        light.condition->negate = true;
        light.action->kind = eg::ActionKind::ObjectNumber;
        light.action->objectId = cubeId;
        light.action->property = eg::ObjectProperty::PositionY;
        light.action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        tick(scene, runtime, 3);
        Check(scene.FindObject(cubeId)->transform.position.y == 0.0F,
              "a missing object or a light never collides, even under NOT");
    }
    {
        // A structure change recompiles and resets the edge state.
        eg::Scene scene;
        const std::uint64_t first = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t second = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t target = AddPositionDriver(scene, second);
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::ObjectCollisionStarted;
        fixture.condition->objectId = first;
        fixture.condition->otherObjectId = second;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = first;
        fixture.action->property = eg::ObjectProperty::PositionY;
        fixture.action->modify = eg::ModifyOp::Add;
        fixture.action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        scene.FindObject(target)->transform.position = {2.0F, 0.0F, 0.0F};
        tick(scene, runtime, 2);
        scene.FindObject(target)->transform.position = {0.5F, 0.0F, 0.0F};
        tick(scene, runtime, 2);
        Check(scene.FindObject(first)->transform.position.y == 1.0F, "the start fired once");
        scene.AddObject(eg::ObjectType::Cube); // structure revision changes
        tick(scene, runtime);
        Check(scene.FindObject(first)->transform.position.y == 1.0F,
              "a recompile does not replay a start");
    }
    {
        // The pair cache: static pairs are hits; a moved object recomputes.
        eg::Scene scene;
        const std::uint64_t first = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t second = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* condition = scene.Events().AddCondition(event->id);
        condition->kind = eg::ConditionKind::ObjectCollision;
        condition->objectId = first;
        condition->otherObjectId = second;
        eg::Event* mover = scene.Events().AddEvent();
        eg::Condition* key = scene.Events().AddCondition(mover->id);
        key->kind = eg::ConditionKind::KeyPressed;
        key->key = eg::KeyCode::W;
        eg::Action* move = scene.Events().AddAction(mover->id);
        move->kind = eg::ActionKind::ObjectNumber;
        move->objectId = second;
        move->property = eg::ObjectProperty::PositionX;
        move->modify = eg::ModifyOp::Add;
        move->args = {"0.1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        tick(scene, runtime);
        Check(runtime.Stats().aabbTests == 1 && runtime.Stats().cacheHits == 0,
              "the first pair test fills the cache");
        tick(scene, runtime, 3);
        Check(runtime.Stats().aabbTests == 1 && runtime.Stats().cacheHits == 3,
              "a static pair is served from the cache");
        eg::InputSnapshot pressed;
        pressed.down.set(static_cast<std::size_t>(eg::KeyCode::W));
        pressed.anyDown = true;
        tick(scene, runtime, 1, pressed);
        tick(scene, runtime);
        Check(runtime.Stats().aabbTests == 2,
              "moving an object invalidates its cached pair");
        // A direct edit does not bump the transform stamp, so the cached pair
        // is reused until the editor invalidates it explicitly.
        const std::uint64_t aabbBefore = runtime.Stats().aabbTests;
        scene.FindObject(second)->transform.position = {5.0F, 0.0F, 0.0F};
        tick(scene, runtime);
        Check(runtime.Stats().aabbTests == aabbBefore,
              "a direct edit reuses the stale cached pair");
        runtime.InvalidateTransforms();
        tick(scene, runtime);
        Check(runtime.Stats().aabbTests == aabbBefore + 1,
              "InvalidateTransforms forces a recompute");
    }
    {
        // A self-separation is a no-op; it used to push the object every tick.
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->conditions.clear();
        fixture.action->kind = eg::ActionKind::SeparateObjects;
        fixture.action->objectId = cubeId;
        fixture.action->otherObjectId = cubeId;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        tick(scene, runtime, 10);
        Check(scene.FindObject(cubeId)->transform.position == eg::Vec3{},
              "separating an object from itself does nothing");
    }
    {
        // Two overlapping objects are pushed apart, once they stop overlapping
        // nothing moves them any more.
        eg::Scene scene;
        const std::uint64_t first = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t second = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(second)->transform.position = {0.5F, 0.0F, 0.0F};
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->conditions.clear();
        fixture.action->kind = eg::ActionKind::SeparateObjects;
        fixture.action->objectId = first;
        fixture.action->otherObjectId = second;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        tick(scene, runtime, 10);
        const eg::Vec3 firstPosition = scene.FindObject(first)->transform.position;
        const eg::Vec3 secondPosition = scene.FindObject(second)->transform.position;
        Check(std::abs(firstPosition.x - secondPosition.x) >= 1.0F,
              "two overlapping objects are separated");
        tick(scene, runtime, 5);
        Check(scene.FindObject(first)->transform.position == firstPosition,
              "separation stops once the objects no longer overlap");
    }
}

eg::ModelData UnitCubeModel()
{
    eg::ModelData model;
    const float corners[8][3] = {{-0.5F, -0.5F, -0.5F}, {0.5F, -0.5F, -0.5F},
                                 {0.5F, 0.5F, -0.5F},   {-0.5F, 0.5F, -0.5F},
                                 {-0.5F, -0.5F, 0.5F},  {0.5F, -0.5F, 0.5F},
                                 {0.5F, 0.5F, 0.5F},    {-0.5F, 0.5F, 0.5F}};
    for (const auto& corner : corners) {
        eg::MeshVertex vertex;
        vertex.px = corner[0];
        vertex.py = corner[1];
        vertex.pz = corner[2];
        model.vertices.push_back(vertex);
    }
    model.indices = {4, 5, 6, 4, 6, 7, 0, 2, 1, 0, 3, 2, 0, 4, 7, 0, 7, 3,
                     1, 2, 6, 1, 6, 5, 3, 7, 6, 3, 6, 2, 0, 1, 5, 0, 5, 4};
    return model;

}

void TestMeshCollisionConditions()
{
    eg::CollisionMesh unitCube;
    Check(eg::BuildCollisionMesh(UnitCubeModel(), unitCube), "the test cube mesh builds");
    eg::ModelData largeCubeData = UnitCubeModel();
    for (eg::MeshVertex& vertex : largeCubeData.vertices) {
        vertex.px *= 4.0F;
        vertex.py *= 4.0F;
        vertex.pz *= 4.0F;
    }
    eg::CollisionMesh largeCube;
    Check(eg::BuildCollisionMesh(largeCubeData, largeCube), "the large cube mesh builds");

    struct MeshTable {
        std::uint64_t firstId = 0;
        std::uint64_t secondId = 0;
        const eg::CollisionMesh* first = nullptr;
        const eg::CollisionMesh* second = nullptr;
    };
    const auto findMesh = [](void* context,
                             const eg::SceneObject& object) -> const eg::CollisionMesh* {
        const auto& table = *static_cast<const MeshTable*>(context);
        if (object.id == table.firstId)
            return table.first;
        if (object.id == table.secondId)
            return table.second;
        return nullptr;
    };

    {
        eg::Scene scene;
        const std::uint64_t first = scene.AddObject(eg::ObjectType::Model).id;
        const std::uint64_t second = scene.AddObject(eg::ObjectType::Model).id;
        const std::uint64_t target = AddPositionDriver(scene, second);
        const std::uint64_t counter = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(counter)->transform.position = {100.0F, 0.0F, 0.0F};
        const EventFixture fixture = AddEventFixture(scene);
        fixture.condition->kind = eg::ConditionKind::ObjectCollision;
        fixture.condition->objectId = first;
        fixture.condition->otherObjectId = second;
        fixture.condition->mode = 2;
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = counter;
        fixture.action->property = eg::ObjectProperty::PositionY;
        fixture.action->modify = eg::ModifyOp::Add;
        fixture.action->args = {"1"};
        MeshTable table{first, second, &unitCube, &unitCube};
        eg::EventRuntimeSettings settings;
        settings.mesh = {&table, findMesh};
        eg::EventRuntime runtime;
        runtime.Start(scene, settings);
        scene.FindObject(target)->transform.position = {0.5F, 0.0F, 0.0F};
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.FindObject(counter)->transform.position.y == 1.0F,
              "overlapping meshes collide in mesh mode");
        Check(runtime.Stats().meshPairTests == 1, "the mesh pair test is counted");
        scene.FindObject(target)->transform.position = {2.0F, 0.0F, 0.0F};
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.FindObject(counter)->transform.position.y == 1.0F,
              "separated meshes do not collide");
    }
    {
        // Containment: a small mesh fully inside a large one, surfaces apart.
        eg::Scene scene;
        const std::uint64_t small = scene.AddObject(eg::ObjectType::Model).id;
        const std::uint64_t large = scene.AddObject(eg::ObjectType::Model).id;
        const std::uint64_t counter = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(counter)->transform.position = {100.0F, 0.0F, 0.0F};
        const EventFixture fixture = AddEventFixture(scene);
        fixture.event->conditions.clear();
        fixture.action->kind = eg::ActionKind::ObjectNumber;
        fixture.action->objectId = counter;
        fixture.action->property = eg::ObjectProperty::PositionY;
        fixture.action->args = {"1"};
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* condition = scene.Events().AddCondition(event->id);
        condition->kind = eg::ConditionKind::ObjectCollision;
        condition->objectId = small;
        condition->otherObjectId = large;
        condition->mode = 2;
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = counter;
        action->property = eg::ObjectProperty::PositionY;
        action->modify = eg::ModifyOp::Add;
        action->args = {"1"};
        MeshTable table{small, large, &unitCube, &largeCube};
        eg::EventRuntimeSettings settings;
        settings.mesh = {&table, findMesh};
        eg::EventRuntime runtime;
        runtime.Start(scene, settings);
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.FindObject(counter)->transform.position.y == 2.0F,
              "a closed mesh inside another collides through containment");
    }
    {
        // Without mesh data the oriented box is the documented fallback.
        eg::Scene scene;
        const std::uint64_t first = scene.AddObject(eg::ObjectType::Model).id;
        const std::uint64_t second = scene.AddObject(eg::ObjectType::Model).id;
        const std::uint64_t counter = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(counter)->transform.position = {100.0F, 0.0F, 0.0F};
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* condition = scene.Events().AddCondition(event->id);
        condition->kind = eg::ConditionKind::ObjectCollision;
        condition->objectId = first;
        condition->otherObjectId = second;
        condition->mode = 2;
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = counter;
        action->property = eg::ObjectProperty::PositionY;
        action->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.FindObject(counter)->transform.position.y == 1.0F,
              "missing mesh data falls back to the oriented box");
        Check(runtime.Stats().obbTests == 1, "the fallback is counted as an oriented box test");
    }
}

void TestActionArgumentCounts()
{
    using eg::ActionKind;
    Check(eg::ActionArgumentCount(ActionKind::ObjectNumber) == 1, "object number takes one arg");
    Check(eg::ActionArgumentCount(ActionKind::SetPosition) == 3, "set position takes three args");
    Check(eg::ActionArgumentCount(ActionKind::SetCenterPosition) == 3,
          "set center takes three args");
    Check(eg::ActionArgumentCount(ActionKind::SetSize) == 3, "set size takes three args");
    Check(eg::ActionArgumentCount(ActionKind::SetScale) == 3, "set scale takes three args");
    Check(eg::ActionArgumentCount(ActionKind::PutAroundObject) == 3,
          "put around object takes three args");
    Check(eg::ActionArgumentCount(ActionKind::PutAroundPosition) == 6,
          "put around position takes six args");
    Check(eg::ActionArgumentCount(ActionKind::SeparateObjects) == 0,
          "separate objects takes no args");
    Check(eg::ActionArgumentCount(ActionKind::MoveLocal) == 1, "move local takes one arg");
    Check(eg::ActionArgumentCount(ActionKind::SetRotation) == 3, "set rotation takes three args");
    Check(eg::ActionArgumentCount(ActionKind::RotateLocal) == 1, "rotate local takes one arg");
    Check(eg::ActionArgumentCount(ActionKind::RotateWorld) == 1, "rotate world takes one arg");
    Check(eg::ActionArgumentCount(ActionKind::MatchRotation) == 0,
          "match rotation takes no args");
    Check(eg::ActionArgumentCount(ActionKind::LookAtObject) == 0, "look at object takes no args");
    Check(eg::ActionArgumentCount(ActionKind::LookAtPosition) == 3,
          "look at position takes three args");
    Check(eg::ActionArgumentCount(ActionKind::RotateTowardAngle) == 2,
          "rotate toward angle takes two args");
    for (std::size_t index = 0; index < static_cast<std::size_t>(ActionKind::Count); ++index)
        Check(eg::ActionArgumentCount(static_cast<ActionKind>(index)) <=
                  eg::EventSheet::MaxArgsPerAction,
              "every kind fits the argument limit");
}

void BenchmarkAngleEvents()
{
    eg::Scene scene;
    for (int index = 0; index < 100; ++index)
        scene.AddObject(eg::ObjectType::Cube);
    for (int index = 0; index < 100; ++index) {
        eg::Event* event = scene.Events().AddEvent();
        const std::uint64_t objectId = scene.Objects()[static_cast<std::size_t>(index)].id;
        eg::Condition* condition = scene.Events().AddCondition(event->id);
        condition->kind = eg::ConditionKind::ObjectAngle;
        condition->objectId = objectId;
        condition->axis = 1;
        condition->compare = eg::CompareOp::GreaterEqual;
        condition->value = "-180";
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::RotateLocal;
        action->objectId = objectId;
        action->localAxis = 1;
        action->args = {"0.5"};
    }
    eg::EventRuntime runtime;
    runtime.Start(scene, {});
    constexpr int kTicks = 500;
    const auto start = std::chrono::steady_clock::now();
    for (int tick = 0; tick < kTicks; ++tick)
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
    const auto end = std::chrono::steady_clock::now();
    const double milliseconds = std::chrono::duration<double, std::milli>(end - start).count();
    const double runs = static_cast<double>(scene.Events().events.size()) * kTicks;
    std::cout << "Benchmark: 100 angle events x " << kTicks << " ticks in " << milliseconds
              << " ms (" << milliseconds * 1000.0 / runs << " us per event tick)\n";
}

void TestMaterialEventModel()
{
    std::string error;
    eg::Scene scene;
    eg::Event* event = scene.Events().AddEvent();
    const std::uint64_t eventId = event->id;

    const auto addCondition = [&](const eg::ConditionKind kind, const std::string_view property,
                                  const std::uint8_t slot, const std::uint8_t mode,
                                  const std::string& text) {
        eg::Condition* condition = scene.Events().AddCondition(eventId);
        Check(condition != nullptr, "the material condition is added");
        condition->kind = kind;
        condition->materialProperty = eg::MaterialPropertyIndex(property);
        condition->slot = slot;
        condition->mode = mode;
        condition->text = text;
        return condition;
    };
    const auto addAction = [&](const eg::ActionKind kind, const std::string_view property,
                               const std::uint8_t slot, const std::uint8_t mode,
                               const std::string& text,
                               const std::vector<std::string>& args) {
        eg::Action* action = scene.Events().AddAction(eventId);
        Check(action != nullptr, "the material action is added");
        action->kind = kind;
        action->materialProperty = eg::MaterialPropertyIndex(property);
        action->slot = slot;
        action->mode = mode;
        action->text = text;
        action->args = args;
        return action;
    };

    eg::Condition* numberCondition =
        addCondition(eg::ConditionKind::MaterialNumber, "roughness", 2, 0, "");
    numberCondition->value = "0.3";
    numberCondition->compare = eg::CompareOp::Less;
    eg::Condition* colorCondition =
        addCondition(eg::ConditionKind::MaterialColor, "baseColor", 0, 0, "");
    colorCondition->axis = 1;
    colorCondition->value = "0.5";
    addCondition(eg::ConditionKind::MaterialChoice, "surfaceType", 0, 2, "");
    addCondition(eg::ConditionKind::MaterialChoice, "triplanar", 0, 1, "");
    addCondition(eg::ConditionKind::MaterialChoice, "aoChannel", 0, 3, "");
    addCondition(eg::ConditionKind::MaterialTexture, "albedoMap", 1, 1, "textures/brick.png");
    addCondition(eg::ConditionKind::MaterialTweening, "opacity", 0, 0, "");
    addCondition(eg::ConditionKind::MaterialTweening, "", 0, 0, "");

    addAction(eg::ActionKind::SetMaterialNumber, "roughness", 0, 0, "", {"0.5"});
    addAction(eg::ActionKind::SetMaterialColor, "baseColor", 1, 0, "", {"1", "0.2", "0.2"});
    addAction(eg::ActionKind::SetMaterialChoice, "surfaceType", 0, 2, "", {});
    addAction(eg::ActionKind::SetMaterialTexture, "albedoMap", 0, 0, "textures/brick.png", {});
    addAction(eg::ActionKind::SetMaterialTexture, "normalMap", 0, 0, "", {});
    addAction(eg::ActionKind::TweenMaterialNumber, "roughness", 0, 1, "", {"0.1", "1.5"});
    addAction(eg::ActionKind::TweenMaterialColor, "baseColor", 0, 2, "",
               {"1", "0.2", "0.2", "1.5"});
    addAction(eg::ActionKind::ResetMaterialProperty, "opacity", 0, 0, "", {});
    addAction(eg::ActionKind::ResetMaterialProperty, "", 0, 0, "", {});

    Check(eg::ValidateEventSheet(scene.Events(), &error),
          "the material sheet validates: " + error);
    std::string document;
    Check(eg::SerializeScene(scene, document, &error),
          "a scene with material events serializes: " + error);
    Check(document.find("\"materialProperty\": \"roughness\"") != std::string::npos,
          "the file stores the stable property id, not the table index");
    eg::Scene loaded;
    Check(eg::DeserializeScene(document, loaded, &error),
          "the material sheet loads back: " + error);
    Check(loaded.Events() == scene.Events(), "material rows round trip identically");

    const auto withReplacement = [](std::string text, const std::string& from,
                                    const std::string& to) {
        const std::size_t position = text.find(from);
        Check(position != std::string::npos, "test fixture contains " + from);
        text.replace(position, from.size(), to);
        return text;
    };
    {
        eg::Scene rejected;
        Check(!eg::DeserializeScene(
                  withReplacement(document, "\"materialProperty\": \"roughness\"",
                                  "\"materialProperty\": \"nonsense\""),
                  rejected, &error),
              "an unknown material property id is rejected");
    }
    {
        eg::Scene rejected;
        Check(!eg::DeserializeScene(withReplacement(document, "\"slot\": 2", "\"slot\": -1"),
                                    rejected, &error),
              "a negative material slot is rejected");
    }

    const auto checkTexturePath = [](const std::string& path) {
        eg::EventSheet sheet;
        eg::Event* textureEvent = sheet.AddEvent();
        eg::Action* action = sheet.AddAction(textureEvent->id);
        action->kind = eg::ActionKind::SetMaterialTexture;
        action->materialProperty = eg::MaterialPropertyIndex("albedoMap");
        action->text = path;
        return eg::ValidateEventSheet(sheet);
    };
    Check(checkTexturePath("textures/brick.png"), "a project texture path is valid");
    Check(checkTexturePath(""), "clearing a texture is valid");
    Check(!checkTexturePath("C:\\textures\\brick.png"), "a drive path is rejected");
    Check(!checkTexturePath("textures\\brick.png"), "backslashes are rejected");
    Check(!checkTexturePath("../brick.png"), "a parent segment is rejected");
    Check(!checkTexturePath("/textures/brick.png"), "an absolute path is rejected");
    Check(!checkTexturePath("textures//brick.png"), "an empty segment is rejected");
    Check(!checkTexturePath("textures/brick.bmp"), "an unknown extension is rejected");
    Check(!checkTexturePath(std::string(eg::EventSheet::MaxMaterialTextLength, 'a') + ".png"),
          "an over-long path is rejected");

    {
        eg::EventSheet sheet;
        eg::Event* badEvent = sheet.AddEvent();
        eg::Condition* condition = sheet.AddCondition(badEvent->id);
        condition->kind = eg::ConditionKind::MaterialNumber;
        condition->materialProperty = eg::MaterialPropertyIndex("albedoMap");
        Check(!eg::ValidateEventSheet(sheet),
              "a number condition rejects a texture property");
        condition->materialProperty = static_cast<std::uint16_t>(999);
        Check(!eg::ValidateEventSheet(sheet), "an unknown property index is rejected");
        condition->materialProperty = eg::MaterialPropertyIndex("roughness");
        Check(eg::ValidateEventSheet(sheet),
              "the same row is valid with a number property");
    }
    {
        eg::EventSheet sheet;
        eg::Event* badEvent = sheet.AddEvent();
        eg::Action* action = sheet.AddAction(badEvent->id);
        action->kind = eg::ActionKind::TweenMaterialNumber;
        action->materialProperty = eg::MaterialPropertyIndex("roughness");
        action->mode = 4;
        Check(!eg::ValidateEventSheet(sheet), "an unknown easing is rejected");
        action->mode = 3;
        Check(eg::ValidateEventSheet(sheet), "every easing 0..3 is accepted");
    }

    {
        eg::Scene named;
        eg::SceneObject& object = named.AddObject(eg::ObjectType::Cube);
        object.name = "Car";
        eg::Event* described = named.Events().AddEvent();
        eg::Condition* condition = named.Events().AddCondition(described->id);
        condition->kind = eg::ConditionKind::MaterialNumber;
        condition->materialProperty = eg::MaterialPropertyIndex("roughness");
        condition->objectId = object.id;
        condition->slot = 2;
        condition->compare = eg::CompareOp::Less;
        condition->value = "0.3";
        Check(eg::DescribeCondition(named, *condition) ==
                  "Roughness of \"Car\" (slot 2) is less than 0.3",
              "the condition sentence is registry driven");
        eg::Action* action = named.Events().AddAction(described->id);
        action->kind = eg::ActionKind::TweenMaterialColor;
        action->materialProperty = eg::MaterialPropertyIndex("baseColor");
        action->objectId = object.id;
        action->args = {"1", "0.2", "0.2", "1.5"};
        action->mode = 1;
        Check(eg::DescribeAction(named, *action) ==
                  "Tween Base color of \"Car\" to (1, 0.2, 0.2) over 1.5 seconds "
                  "(smooth step)",
              "the tween sentence names the property, target and easing");
    }
}

// Adds one event with a material condition and a marker action, runs one tick
// and reports whether the event ran (the marker cube moved).
bool MaterialConditionRuns(eg::Scene& scene, const eg::ConditionKind kind,
                           const std::string_view property, const std::uint8_t slot,
                           const std::uint8_t mode, const std::string& text,
                           const std::uint64_t objectId, const eg::CompareOp compare,
                           const std::string& value, std::vector<eg::EventLogEntry>* logs,
                           const bool negate = false, const std::uint8_t axis = 0)
{
    const std::uint64_t markerId = scene.AddObject(eg::ObjectType::Cube).id;
    eg::Event* event = scene.Events().AddEvent();
    eg::Condition* condition = scene.Events().AddCondition(event->id);
    condition->kind = kind;
    condition->materialProperty = eg::MaterialPropertyIndex(property);
    condition->slot = slot;
    condition->mode = mode;
    condition->text = text;
    condition->objectId = objectId;
    condition->compare = compare;
    condition->value = value;
    condition->negate = negate;
    condition->axis = axis;
    eg::Action* action = scene.Events().AddAction(event->id);
    action->kind = eg::ActionKind::ObjectNumber;
    action->objectId = markerId;
    action->property = eg::ObjectProperty::PositionX;
    action->modify = eg::ModifyOp::Add;
    action->args = {"1"};
    eg::EventRuntimeSettings settings;
    if (logs != nullptr) {
        settings.logSink = [](void* context, const eg::EventLogEntry& entry) {
            static_cast<std::vector<eg::EventLogEntry>*>(context)->push_back(entry);
        };
        settings.logContext = logs;
    }
    eg::EventRuntime runtime;
    runtime.Start(scene, settings);
    runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
    return NearlyEqual(scene.FindObject(markerId)->transform.position.x, 1.0F);
}

void TestMaterialConditions()
{
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        Check(MaterialConditionRuns(scene, eg::ConditionKind::MaterialNumber, "roughness", 0, 0,
                                    "", cubeId, eg::CompareOp::Less, "0.6", nullptr),
              "a material number condition reads the default roughness");
        scene.FindObject(cubeId)->material.roughness = 0.9F;
        Check(!MaterialConditionRuns(scene, eg::ConditionKind::MaterialNumber, "roughness", 0,
                                     0, "", cubeId, eg::CompareOp::Less, "0.6", nullptr),
              "the condition reads the live material value");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->material.roughness = std::numeric_limits<float>::quiet_NaN();
        std::vector<eg::EventLogEntry> logs;
        Check(!MaterialConditionRuns(scene, eg::ConditionKind::MaterialNumber, "roughness", 0,
                                     0, "", cubeId, eg::CompareOp::Less, "1", &logs),
              "a NaN material value never satisfies the condition");
        Check(logs.size() == 1 && logs[0].kind == eg::EventLogKind::InvalidCondition,
              "the NaN read is logged once as an invalid condition");
    }
    {
        eg::Scene scene;
        const std::uint64_t modelId = scene.AddObject(eg::ObjectType::Model).id;
        eg::SceneObject* model = scene.FindObject(modelId);
        model->materialSlots = {eg::Material{}, eg::Material{}};
        model->materialSlots[0].roughness = 0.2F;
        model->materialSlots[1].roughness = 0.8F;
        model->materialSlots[0].opacity = 0.9F;
        model->materialSlots[1].opacity = 0.4F;
        Check(MaterialConditionRuns(scene, eg::ConditionKind::MaterialNumber, "roughness", 0, 0,
                                    "", modelId, eg::CompareOp::Equal, "0.2", nullptr),
              "slot 0 aggregates numbers with the First rule");
        Check(MaterialConditionRuns(scene, eg::ConditionKind::MaterialNumber, "opacity", 0, 0,
                                    "", modelId, eg::CompareOp::Equal, "0.4", nullptr),
              "slot 0 aggregates opacity with the Min rule");
        Check(MaterialConditionRuns(scene, eg::ConditionKind::MaterialNumber, "roughness", 2, 0,
                                    "", modelId, eg::CompareOp::Equal, "0.8", nullptr),
              "slot 2 reads the second slot");
        std::vector<eg::EventLogEntry> logs;
        Check(!MaterialConditionRuns(scene, eg::ConditionKind::MaterialNumber, "roughness", 3, 0,
                                     "", modelId, eg::CompareOp::Equal, "0.8", &logs),
              "a slot past the slot count is false");
        Check(logs.size() == 1 && logs[0].kind == eg::EventLogKind::InvalidCondition,
              "the invalid slot is logged once");
        std::vector<eg::EventLogEntry> negatedLogs;
        Check(!MaterialConditionRuns(scene, eg::ConditionKind::MaterialNumber, "roughness", 3,
                                     0, "", modelId, eg::CompareOp::Equal, "0.8",
                                     &negatedLogs, true),
              "an invalid slot stays false even when negated");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        Check(MaterialConditionRuns(scene, eg::ConditionKind::MaterialNumber, "roughness", 1, 0,
                                    "", cubeId, eg::CompareOp::Greater, "-1", nullptr),
              "a primitive accepts slot 1");
        std::vector<eg::EventLogEntry> logs;
        Check(!MaterialConditionRuns(scene, eg::ConditionKind::MaterialNumber, "roughness", 2, 0,
                                     "", cubeId, eg::CompareOp::Greater, "-1", &logs),
              "a primitive has no slot 2");
    }
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        std::vector<eg::EventLogEntry> logs;
        Check(!MaterialConditionRuns(scene, eg::ConditionKind::MaterialNumber, "roughness", 0, 0,
                                     "", lightId, eg::CompareOp::Less, "1", &logs),
              "a light has no material to read");
        Check(logs.size() == 1 && logs[0].kind == eg::EventLogKind::InvalidCondition,
              "a material read on a light is logged");
        Check(MaterialConditionRuns(scene, eg::ConditionKind::MaterialChoice, "castShadow", 0, 1,
                                    "", lightId, eg::CompareOp::Equal, "", nullptr),
              "the object shadow property reads the light's flag");
        scene.FindObject(lightId)->castShadow = false;
        Check(!MaterialConditionRuns(scene, eg::ConditionKind::MaterialChoice, "castShadow", 0,
                                     1, "", lightId, eg::CompareOp::Equal, "", nullptr),
              "the object shadow property follows the scene flag");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->material.baseColor = {0.2F, 0.5F, 0.8F};
        Check(MaterialConditionRuns(scene, eg::ConditionKind::MaterialColor, "baseColor", 0, 0,
                                    "", cubeId, eg::CompareOp::Equal, "0.5", nullptr, false, 1),
              "a color condition compares the G channel");
        Check(!MaterialConditionRuns(scene, eg::ConditionKind::MaterialColor, "baseColor", 0, 0,
                                     "", cubeId, eg::CompareOp::Equal, "0.5", nullptr, false, 2),
              "the B channel is 0.8, not 0.5");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::SceneObject* cube = scene.FindObject(cubeId);
        cube->material.surfaceType = eg::SurfaceType::Fade;
        cube->material.triplanar = false;
        Check(MaterialConditionRuns(scene, eg::ConditionKind::MaterialChoice, "surfaceType", 0,
                                    2, "", cubeId, eg::CompareOp::Equal, "", nullptr),
              "a choice condition matches the enum value");
        Check(!MaterialConditionRuns(scene, eg::ConditionKind::MaterialChoice, "surfaceType", 0,
                                     0, "", cubeId, eg::CompareOp::Equal, "", nullptr),
              "a choice condition rejects another enum value");
        Check(MaterialConditionRuns(scene, eg::ConditionKind::MaterialChoice, "triplanar", 0, 0,
                                    "", cubeId, eg::CompareOp::Equal, "", nullptr),
              "a choice condition reads a bool property");
        Check(MaterialConditionRuns(scene, eg::ConditionKind::MaterialChoice, "aoChannel", 0, 1,
                                    "", cubeId, eg::CompareOp::Equal, "", nullptr),
              "a channel mode is the stored value plus one");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->material.albedoMap = "textures/brick.png";
        Check(MaterialConditionRuns(scene, eg::ConditionKind::MaterialTexture, "albedoMap", 0,
                                    0, "", cubeId, eg::CompareOp::Equal, "", nullptr),
              "a texture condition sees a set texture");
        Check(MaterialConditionRuns(scene, eg::ConditionKind::MaterialTexture, "albedoMap", 0,
                                    1, "textures/brick.png", cubeId, eg::CompareOp::Equal, "",
                                    nullptr),
              "a texture condition matches the exact path");
        Check(!MaterialConditionRuns(scene, eg::ConditionKind::MaterialTexture, "albedoMap", 0,
                                     1, "textures/other.png", cubeId, eg::CompareOp::Equal, "",
                                     nullptr),
              "a texture condition rejects another path");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* number = scene.Events().AddCondition(event->id);
        number->kind = eg::ConditionKind::MaterialNumber;
        number->materialProperty = eg::MaterialPropertyIndex("roughness");
        number->objectId = cubeId;
        number->compare = eg::CompareOp::Less;
        number->value = "1";
        eg::Condition* color = scene.Events().AddCondition(event->id);
        color->kind = eg::ConditionKind::MaterialColor;
        color->materialProperty = eg::MaterialPropertyIndex("baseColor");
        color->objectId = cubeId;
        color->compare = eg::CompareOp::Greater;
        color->value = "-1";
        eg::Condition* choice = scene.Events().AddCondition(event->id);
        choice->kind = eg::ConditionKind::MaterialChoice;
        choice->materialProperty = eg::MaterialPropertyIndex("surfaceType");
        choice->mode = 0;
        choice->objectId = cubeId;
        eg::Condition* texture = scene.Events().AddCondition(event->id);
        texture->kind = eg::ConditionKind::MaterialTexture;
        texture->materialProperty = eg::MaterialPropertyIndex("albedoMap");
        texture->objectId = cubeId;
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::ObjectNumber;
        action->objectId = cubeId;
        action->property = eg::ObjectProperty::PositionY;
        action->modify = eg::ModifyOp::Add;
        action->args = {"0"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        g_allocationCount = 0;
        g_countAllocations = true;
        for (int tick = 0; tick < 1000; ++tick)
            runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        g_countAllocations = false;
        Check(g_allocationCount == 0, "a thousand material condition ticks allocate nothing");
    }
}

// Adds one event with a single material action, runs it for the given number
// of fixed ticks and returns the runtime stats.
eg::EventRuntimeStats RunMaterialAction(eg::Scene& scene, const eg::ActionKind kind,
                                        const std::string_view property,
                                        const eg::ModifyOp modify, const std::uint8_t mode,
                                        const std::string& text, const std::uint64_t objectId,
                                        const std::uint8_t slot, std::vector<std::string> args,
                                        std::vector<eg::EventLogEntry>& logs,
                                        const int ticks = 1)
{
    eg::Event* event = scene.Events().AddEvent();
    eg::Action* action = scene.Events().AddAction(event->id);
    action->kind = kind;
    action->materialProperty = eg::MaterialPropertyIndex(property);
    action->modify = modify;
    action->mode = mode;
    action->text = text;
    action->objectId = objectId;
    action->slot = slot;
    action->args = std::move(args);
    eg::EventRuntimeSettings settings;
    settings.logSink = [](void* context, const eg::EventLogEntry& entry) {
        static_cast<std::vector<eg::EventLogEntry>*>(context)->push_back(entry);
    };
    settings.logContext = &logs;
    eg::EventRuntime runtime;
    runtime.Start(scene, settings);
    for (int tick = 0; tick < ticks; ++tick)
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
    return runtime.Stats();
}

void TestMaterialWrites()
{
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        std::vector<eg::EventLogEntry> logs;
        const eg::EventRuntimeStats stats =
            RunMaterialAction(scene, eg::ActionKind::SetMaterialNumber, "roughness",
                              eg::ModifyOp::Set, 0, "", cubeId, 0, {"0.25"}, logs);
        Check(NearlyEqual(scene.FindObject(cubeId)->material.roughness, 0.25F),
              "a set action writes the material number");
        Check(stats.materialWrites == 1 && logs.empty(), "the write is counted and quiet");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        std::vector<eg::EventLogEntry> logs;
        // 0.5 + 0.75 clamps to 1; on the second tick it clamps to the same
        // value, so it is a no-op write but still an out-of-range request.
        const eg::EventRuntimeStats stats =
            RunMaterialAction(scene, eg::ActionKind::SetMaterialNumber, "roughness",
                              eg::ModifyOp::Add, 0, "", cubeId, 0, {"0.75"}, logs, 2);
        Check(NearlyEqual(scene.FindObject(cubeId)->material.roughness, 1.0F),
              "an out-of-range result is clamped");
        Check(stats.clampedWrites == 2 && stats.materialWrites == 1 &&
                  stats.skippedWrites == 1 && logs.size() == 1 &&
                  logs[0].kind == eg::EventLogKind::OutOfRange,
              "the clamp is counted and logged once per row");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        std::vector<eg::EventLogEntry> logs;
        RunMaterialAction(scene, eg::ActionKind::SetMaterialNumber, "roughness",
                          eg::ModifyOp::Divide, 0, "", cubeId, 0, {"0"}, logs);
        Check(NearlyEqual(scene.FindObject(cubeId)->material.roughness, 0.5F) &&
                  logs.size() == 1 && logs[0].kind == eg::EventLogKind::DivideByZero,
              "dividing a material value by zero is skipped and logged");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        std::vector<eg::EventLogEntry> logs;
        RunMaterialAction(scene, eg::ActionKind::SetMaterialNumber, "roughness",
                          eg::ModifyOp::Set, 0, "", cubeId, 0,
                          {"obj(" + std::to_string(lightId) + ").Width"}, logs);
        Check(NearlyEqual(scene.FindObject(cubeId)->material.roughness, 0.5F) &&
                  logs.size() == 1 && logs[0].kind == eg::EventLogKind::NonFiniteResult,
              "a non-finite material write is skipped and logged");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        std::vector<eg::EventLogEntry> logs;
        const eg::EventRuntimeStats stats =
            RunMaterialAction(scene, eg::ActionKind::SetMaterialNumber, "roughness",
                              eg::ModifyOp::Set, 0, "", cubeId, 0, {"0.5"}, logs);
        Check(stats.skippedWrites == 1 && stats.materialWrites == 0 && logs.empty(),
              "writing the current value is a counted no-op");
    }
    {
        eg::Scene scene;
        const std::uint64_t modelId = scene.AddObject(eg::ObjectType::Model).id;
        eg::SceneObject* model = scene.FindObject(modelId);
        model->materialSlots = {eg::Material{}, eg::Material{}};
        model->materialSlots[0].roughness = 0.2F;
        model->materialSlots[1].roughness = 0.8F;
        std::vector<eg::EventLogEntry> logs;
        RunMaterialAction(scene, eg::ActionKind::SetMaterialNumber, "roughness",
                          eg::ModifyOp::Add, 0, "", modelId, 0, {"0.1"}, logs);
        Check(NearlyEqual(model->materialSlots[0].roughness, 0.3F) &&
                  NearlyEqual(model->materialSlots[1].roughness, 0.9F),
              "an all-slots write applies to each slot independently");
    }
    {
        eg::Scene scene;
        const std::uint64_t modelId = scene.AddObject(eg::ObjectType::Model).id;
        eg::SceneObject* model = scene.FindObject(modelId);
        model->materialSlots = {eg::Material{}, eg::Material{}};
        model->materialSlots[0].roughness = 0.2F;
        model->materialSlots[1].roughness = 0.8F;
        std::vector<eg::EventLogEntry> logs;
        RunMaterialAction(scene, eg::ActionKind::SetMaterialNumber, "roughness",
                          eg::ModifyOp::Set, 0, "", modelId, 2, {"0.4"}, logs);
        Check(NearlyEqual(model->materialSlots[0].roughness, 0.2F) &&
                  NearlyEqual(model->materialSlots[1].roughness, 0.4F),
              "a slot-specific write touches one slot only");
        RunMaterialAction(scene, eg::ActionKind::SetMaterialNumber, "roughness",
                          eg::ModifyOp::Set, 0, "", modelId, 5, {"0.4"}, logs);
        Check(logs.size() == 1 && logs[0].kind == eg::EventLogKind::UnsupportedWrite,
              "a slot past the slot count is skipped and logged");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->material.roughnessMap = "textures/roughness.png";
        std::vector<eg::EventLogEntry> logs;
        RunMaterialAction(scene, eg::ActionKind::SetMaterialNumber, "roughness",
                          eg::ModifyOp::Set, 0, "", cubeId, 0, {"0.1"}, logs);
        Check(NearlyEqual(scene.FindObject(cubeId)->material.roughness, 0.5F) &&
                  logs.size() == 1 && logs[0].kind == eg::EventLogKind::UnsupportedWrite,
              "a roughness write is refused while a separate map bakes it");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        std::vector<eg::EventLogEntry> logs;
        RunMaterialAction(scene, eg::ActionKind::SetMaterialChoice, "surfaceType",
                          eg::ModifyOp::Set, 2, "", cubeId, 0, {}, logs);
        Check(scene.FindObject(cubeId)->material.surfaceType == eg::SurfaceType::Fade,
              "a choice action writes the enum value");
        RunMaterialAction(scene, eg::ActionKind::SetMaterialChoice, "triplanar",
                          eg::ModifyOp::Set, 1, "", cubeId, 0, {}, logs);
        Check(scene.FindObject(cubeId)->material.triplanar,
              "a choice action writes a bool property");
        RunMaterialAction(scene, eg::ActionKind::SetMaterialChoice, "aoChannel",
                          eg::ModifyOp::Set, 3, "", cubeId, 0, {}, logs);
        Check(scene.FindObject(cubeId)->material.aoChannel == 2,
              "a channel mode is the stored value plus one");
    }
    {
        eg::Scene scene;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        std::vector<eg::EventLogEntry> logs;
        RunMaterialAction(scene, eg::ActionKind::SetMaterialChoice, "castShadow",
                          eg::ModifyOp::Set, 0, "", lightId, 0, {}, logs);
        Check(!scene.FindObject(lightId)->castShadow,
              "cast shadow is written on the object, not the material");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->material.roughness = 0.9F;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* set = scene.Events().AddAction(event->id);
        set->kind = eg::ActionKind::SetMaterialNumber;
        set->materialProperty = eg::MaterialPropertyIndex("roughness");
        set->objectId = cubeId;
        set->args = {"0.2"};
        eg::Action* reset = scene.Events().AddAction(event->id);
        reset->kind = eg::ActionKind::ResetMaterialProperty;
        reset->materialProperty = eg::MaterialPropertyIndex("roughness");
        reset->objectId = cubeId;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->material.roughness, 0.9F),
              "reset restores the value taken at Compile");
        Check(runtime.Stats().resets == 1, "the reset is counted");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::SceneObject* cube = scene.FindObject(cubeId);
        cube->material.baseColor = {0.1F, 0.2F, 0.3F};
        cube->material.metallic = 0.7F;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* set = scene.Events().AddAction(event->id);
        set->kind = eg::ActionKind::SetMaterialColor;
        set->materialProperty = eg::MaterialPropertyIndex("baseColor");
        set->objectId = cubeId;
        set->args = {"1", "1", "1"};
        eg::Action* setNumber = scene.Events().AddAction(event->id);
        setNumber->kind = eg::ActionKind::SetMaterialNumber;
        setNumber->materialProperty = eg::MaterialPropertyIndex("metallic");
        setNumber->objectId = cubeId;
        setNumber->args = {"0.1"};
        eg::Action* reset = scene.Events().AddAction(event->id);
        reset->kind = eg::ActionKind::ResetMaterialProperty;
        reset->objectId = cubeId;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(cube->material.baseColor.x == 0.1F && cube->material.baseColor.y == 0.2F &&
                  cube->material.baseColor.z == 0.3F &&
                  NearlyEqual(cube->material.metallic, 0.7F),
              "reset with no property restores every value");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::SceneObject* cube = scene.FindObject(cubeId);
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* setOpacity = scene.Events().AddAction(event->id);
        setOpacity->kind = eg::ActionKind::SetMaterialNumber;
        setOpacity->materialProperty = eg::MaterialPropertyIndex("opacity");
        setOpacity->objectId = cubeId;
        setOpacity->args = {"0.5"};
        eg::Action* reset = scene.Events().AddAction(event->id);
        reset->kind = eg::ActionKind::ResetMaterialProperty;
        reset->materialProperty = eg::MaterialPropertyIndex("opacity");
        reset->objectId = cubeId;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(cube->material.surfaceType == eg::SurfaceType::Opaque &&
                  NearlyEqual(cube->material.opacity, 1.0F),
              "resetting opacity demotes the promoted surface back to opaque");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::SceneObject* cube = scene.FindObject(cubeId);
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* setOpacity = scene.Events().AddAction(event->id);
        setOpacity->kind = eg::ActionKind::SetMaterialNumber;
        setOpacity->materialProperty = eg::MaterialPropertyIndex("opacity");
        setOpacity->objectId = cubeId;
        setOpacity->args = {"0.5"};
        eg::Action* setSurface = scene.Events().AddAction(event->id);
        setSurface->kind = eg::ActionKind::SetMaterialChoice;
        setSurface->materialProperty = eg::MaterialPropertyIndex("surfaceType");
        setSurface->objectId = cubeId;
        setSurface->mode = 3;
        eg::Action* reset = scene.Events().AddAction(event->id);
        reset->kind = eg::ActionKind::ResetMaterialProperty;
        reset->materialProperty = eg::MaterialPropertyIndex("opacity");
        reset->objectId = cubeId;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(cube->material.surfaceType == eg::SurfaceType::Transparent,
              "an explicit surface type survives an opacity reset");
    }
    {
        eg::Scene edit;
        const std::uint64_t cubeId = edit.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = edit.Events().AddEvent();
        eg::Action* action = edit.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetMaterialNumber;
        action->materialProperty = eg::MaterialPropertyIndex("roughness");
        action->objectId = cubeId;
        action->args = {"0.1"};
        const eg::Material before = edit.FindObject(cubeId)->material;
        eg::RuntimeSession session;
        session.Start(edit);
        eg::EventRuntime runtime;
        runtime.Start(*session.RuntimeScene(), {});
        session.Advance(1.0 / 30.0, [&runtime](eg::Scene& runtimeScene, double) {
            runtime.Tick(runtimeScene, 1.0F / 60.0F, eg::InputSnapshot{});
        });
        Check(NearlyEqual(session.RuntimeScene()->FindObject(cubeId)->material.roughness, 0.1F),
              "the runtime writes its scene copy");
        session.Stop();
        Check(edit.FindObject(cubeId)->material == before,
              "Stop leaves the edit material untouched");
    }
    {
        // Every registry type goes through random writes; the result must
        // always be a material the serializer would accept.
        eg::Scene scene;
        std::vector<std::uint64_t> ids;
        for (int index = 0; index < 12; ++index) {
            eg::SceneObject& object = scene.AddObject(
                index % 3 == 0 ? eg::ObjectType::Model : eg::ObjectType::Cube);
            if (object.type == eg::ObjectType::Model)
                object.materialSlots = {eg::Material{}, eg::Material{}};
            ids.push_back(object.id);
        }
        std::uint32_t state = 0x12345678U;
        const auto next = [&state]() {
            state = state * 1664525U + 1013904223U;
            return state >> 8U;
        };
        const std::span<const eg::MaterialPropertyInfo> properties =
            eg::MaterialProperties();
        eg::Event* event = scene.Events().AddEvent();
        for (int index = 0; index < 200; ++index) {
            const std::size_t propertyIndex =
                static_cast<std::size_t>(next()) % properties.size();
            const eg::MaterialPropertyInfo& property = properties[propertyIndex];
            if (property.type == eg::MaterialPropertyType::Texture)
                continue;
            eg::Action* action = scene.Events().AddAction(event->id);
            action->objectId = ids[static_cast<std::size_t>(next()) % ids.size()];
            action->materialProperty = static_cast<std::uint16_t>(propertyIndex + 1);
            action->slot = static_cast<std::uint8_t>(next() % 4U);
            static const char* const kValues[] = {"0.5", "-2", "1e30", "TimeDelta * 1e10",
                                                  "0 - 1e30", "1 / (TimeDelta - TimeDelta)"};
            const std::string value = kValues[next() % 6U];
            switch (property.type) {
            case eg::MaterialPropertyType::Number:
            case eg::MaterialPropertyType::Color:
                action->kind = property.type == eg::MaterialPropertyType::Number
                    ? eg::ActionKind::SetMaterialNumber
                    : eg::ActionKind::SetMaterialColor;
                action->modify = static_cast<eg::ModifyOp>(next() % 5U);
                action->args = property.type == eg::MaterialPropertyType::Number
                    ? std::vector<std::string>{value}
                    : std::vector<std::string>{value, value, value};
                break;
            case eg::MaterialPropertyType::Choice:
            case eg::MaterialPropertyType::Bool:
            case eg::MaterialPropertyType::Channel:
                action->kind = eg::ActionKind::SetMaterialChoice;
                action->mode = static_cast<std::uint8_t>(next() % 4U);
                break;
            case eg::MaterialPropertyType::Texture:
                break;
            }
        }
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        for (int tick = 0; tick < 50; ++tick) {
            if (tick == 25)
                scene.AddObject(eg::ObjectType::Cube); // forces a recompile mid-run
            runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
            for (const eg::SceneObject& object : scene.Objects()) {
                Check(eg::IsValidMaterial(object.material),
                      "a material write keeps the single material valid");
                for (const eg::Material& slot : object.materialSlots)
                    Check(eg::IsValidMaterial(slot),
                          "a material write keeps every slot valid");
            }
        }
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* number = scene.Events().AddAction(event->id);
        number->kind = eg::ActionKind::SetMaterialNumber;
        number->materialProperty = eg::MaterialPropertyIndex("roughness");
        number->objectId = cubeId;
        number->args = {"0.1"};
        eg::Action* color = scene.Events().AddAction(event->id);
        color->kind = eg::ActionKind::SetMaterialColor;
        color->materialProperty = eg::MaterialPropertyIndex("baseColor");
        color->objectId = cubeId;
        color->args = {"0.5", "0.5", "0.5"};
        eg::Action* choice = scene.Events().AddAction(event->id);
        choice->kind = eg::ActionKind::SetMaterialChoice;
        choice->materialProperty = eg::MaterialPropertyIndex("surfaceType");
        choice->mode = 2;
        choice->objectId = cubeId;
        eg::Action* reset = scene.Events().AddAction(event->id);
        reset->kind = eg::ActionKind::ResetMaterialProperty;
        reset->materialProperty = eg::MaterialPropertyIndex("baseColor");
        reset->objectId = cubeId;
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        g_allocationCount = 0;
        g_countAllocations = true;
        for (int tick = 0; tick < 1000; ++tick)
            runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        g_countAllocations = false;
        Check(g_allocationCount == 0, "a thousand material write ticks allocate nothing");
    }
}

void AddTweenEvent(eg::Scene& scene, const eg::ActionKind kind, const std::string_view property,
                   const std::uint64_t objectId, std::vector<std::string> args,
                   const std::uint8_t easing = 0, const eg::KeyCode key = eg::KeyCode::None)
{
    eg::Event* event = scene.Events().AddEvent();
    if (key != eg::KeyCode::None) {
        eg::Condition* condition = scene.Events().AddCondition(event->id);
        condition->kind = eg::ConditionKind::KeyPressed;
        condition->key = key;
    }
    eg::Action* action = scene.Events().AddAction(event->id);
    action->kind = kind;
    action->materialProperty = eg::MaterialPropertyIndex(property);
    action->objectId = objectId;
    action->mode = easing;
    action->args = std::move(args);
}

void TestMaterialTweens()
{
    Check(eg::EasingFloat(0, 0.0F) == 0.0F && eg::EasingFloat(0, 0.25F) == 0.25F &&
              eg::EasingFloat(0, 0.5F) == 0.5F && eg::EasingFloat(0, 1.0F) == 1.0F,
          "linear easing is the identity");
    Check(NearlyEqual(eg::EasingFloat(1, 0.25F), 0.15625F) &&
              NearlyEqual(eg::EasingFloat(1, 0.5F), 0.5F) && eg::EasingFloat(1, 1.0F) == 1.0F,
          "smooth step easing is 3t^2 - 2t^3");
    Check(eg::EasingFloat(2, 0.5F) == 0.25F && eg::EasingFloat(2, 1.0F) == 1.0F,
          "ease in is t^2");
    Check(eg::EasingFloat(3, 0.5F) == 0.75F && eg::EasingFloat(3, 1.0F) == 1.0F,
          "ease out is t(2 - t)");
    Check(eg::EasingFloat(0, -1.0F) == 0.0F && eg::EasingFloat(0, 2.0F) == 1.0F,
          "easing clamps t");

    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->material.roughness = 0.0F;
        AddTweenEvent(scene, eg::ActionKind::TweenMaterialNumber, "roughness", cubeId,
                      {"1", "1"});
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.25F, eg::InputSnapshot{});
        Check(scene.FindObject(cubeId)->material.roughness == 0.0F,
              "a tween does not advance on the tick it starts");
        runtime.Tick(scene, 0.25F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->material.roughness, 0.25F),
              "the tween advances by the fixed delta");
        runtime.Tick(scene, 0.25F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->material.roughness, 0.5F),
              "a held action does not restart the tween");
        runtime.Tick(scene, 0.25F, eg::InputSnapshot{});
        runtime.Tick(scene, 0.25F, eg::InputSnapshot{});
        Check(scene.FindObject(cubeId)->material.roughness == 1.0F,
              "the final tick snaps to the exact target");
        Check(runtime.Stats().tweenUpdates == 4, "only active tweens are visited");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->material.roughness = 0.0F;
        AddTweenEvent(scene, eg::ActionKind::TweenMaterialNumber, "roughness", cubeId,
                      {"1", "2"});
        AddTweenEvent(scene, eg::ActionKind::TweenMaterialNumber, "roughness", cubeId,
                      {"0.9", "2"}, 0, eg::KeyCode::W);
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.5F, eg::InputSnapshot{});
        runtime.Tick(scene, 0.5F, Pressed(eg::KeyCode::W));
        Check(NearlyEqual(scene.FindObject(cubeId)->material.roughness, 0.25F),
              "the tween runs before the retarget");
        runtime.Tick(scene, 0.5F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->material.roughness, 0.4125F),
              "a retarget starts from the current value");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::SceneObject* cube = scene.FindObject(cubeId);
        cube->material.baseColor = {0.0F, 0.0F, 0.0F};
        AddTweenEvent(scene, eg::ActionKind::TweenMaterialColor, "baseColor", cubeId,
                      {"1", "0.5", "0.25", "1"});
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.5F, eg::InputSnapshot{});
        runtime.Tick(scene, 0.5F, eg::InputSnapshot{});
        Check(NearlyEqual(cube->material.baseColor.x, 0.5F) &&
                  NearlyEqual(cube->material.baseColor.y, 0.25F) &&
                  NearlyEqual(cube->material.baseColor.z, 0.125F),
              "a color tween interpolates every channel");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->material.metallic = 0.0F;
        AddTweenEvent(scene, eg::ActionKind::TweenMaterialNumber, "metallic", cubeId,
                      {"1", "0"});
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.FindObject(cubeId)->material.metallic == 1.0F,
              "a zero duration snaps immediately");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        const std::uint64_t lightId = scene.AddDirectionalLight();
        std::vector<eg::EventLogEntry> logs;
        AddTweenEvent(scene, eg::ActionKind::TweenMaterialNumber, "metallic", cubeId,
                      {"1", "obj(" + std::to_string(lightId) + ").Width"});
        eg::EventRuntimeSettings settings;
        settings.logSink = [](void* context, const eg::EventLogEntry& entry) {
            static_cast<std::vector<eg::EventLogEntry>*>(context)->push_back(entry);
        };
        settings.logContext = &logs;
        eg::EventRuntime runtime;
        runtime.Start(scene, settings);
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(logs.size() == 1 && logs[0].kind == eg::EventLogKind::NonFiniteResult,
              "a NaN duration is skipped and logged");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        AddTweenEvent(scene, eg::ActionKind::FadeOpacity, "opacity", cubeId, {"0.5", "1"});
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.5F, eg::InputSnapshot{});
        runtime.Tick(scene, 0.5F, eg::InputSnapshot{});
        Check(scene.FindObject(cubeId)->material.surfaceType == eg::SurfaceType::Fade,
              "fading opacity promotes an opaque surface");
        Check(NearlyEqual(scene.FindObject(cubeId)->material.opacity, 0.75F),
              "the fade tween moves opacity");
    }
    {
        eg::Scene scene;
        std::vector<std::uint64_t> ids;
        for (int index = 0; index < 10; ++index) {
            const std::uint64_t id = scene.AddObject(eg::ObjectType::Cube).id;
            scene.FindObject(id)->material.roughness = 0.0F;
            ids.push_back(id);
            AddTweenEvent(scene, eg::ActionKind::TweenMaterialNumber, "roughness", id,
                          {"0.5", "1"});
        }
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.5F, eg::InputSnapshot{});
        runtime.Tick(scene, 0.5F, eg::InputSnapshot{});
        for (const std::uint64_t id : ids)
            Check(NearlyEqual(scene.FindObject(id)->material.roughness, 0.25F),
                  "concurrent tweens all advance");
        Check(runtime.Stats().tweenUpdates == 10, "every active tween is visited once");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->material.roughness = 0.0F;
        AddTweenEvent(scene, eg::ActionKind::TweenMaterialNumber, "roughness", cubeId,
                      {"1", "1"});
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.25F, eg::InputSnapshot{});
        runtime.Tick(scene, 0.25F, eg::InputSnapshot{});
        scene.AddObject(eg::ObjectType::Cube); // structure revision change
        runtime.Tick(scene, 0.25F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(cubeId)->material.roughness, 0.5F),
              "an active tween survives a recompile");
    }
    {
        const auto run = []() {
            eg::Scene scene;
            const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
            scene.FindObject(cubeId)->material.roughness = 0.0F;
            AddTweenEvent(scene, eg::ActionKind::TweenMaterialNumber, "roughness", cubeId,
                          {"1", "3"}, 1);
            eg::EventRuntime runtime;
            runtime.Start(scene, {});
            for (int tick = 0; tick < 90; ++tick)
                runtime.Tick(scene, 1.0F / 30.0F, eg::InputSnapshot{});
            return scene.FindObject(cubeId)->material.roughness;
        };
        Check(run() == run(), "two identical runs give the same tween value");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        AddTweenEvent(scene, eg::ActionKind::TweenMaterialNumber, "roughness", cubeId,
                      {"1", "10"});
        eg::Event* event = scene.Events().AddEvent();
        eg::Condition* condition = scene.Events().AddCondition(event->id);
        condition->kind = eg::ConditionKind::MaterialTweening;
        condition->materialProperty = eg::MaterialPropertyIndex("roughness");
        condition->objectId = cubeId;
        const std::uint64_t markerId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Action* marker = scene.Events().AddAction(event->id);
        marker->kind = eg::ActionKind::ObjectNumber;
        marker->objectId = markerId;
        marker->property = eg::ObjectProperty::PositionX;
        marker->modify = eg::ModifyOp::Add;
        marker->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        runtime.Tick(scene, 0.5F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(markerId)->transform.position.x, 1.0F),
              "the tweening condition is true while the tween runs");
        runtime.Tick(scene, 20.0F, eg::InputSnapshot{});
        runtime.Tick(scene, 0.5F, eg::InputSnapshot{});
        Check(NearlyEqual(scene.FindObject(markerId)->transform.position.x, 1.0F),
              "the tweening condition is false after the tween ends");
    }
    {
        eg::Scene scene;
        for (int index = 0; index < 20; ++index) {
            const std::uint64_t id = scene.AddObject(eg::ObjectType::Cube).id;
            AddTweenEvent(scene, index % 2 == 0 ? eg::ActionKind::TweenMaterialNumber
                                               : eg::ActionKind::TweenMaterialColor,
                          index % 2 == 0 ? "roughness" : "baseColor", id,
                          index % 2 == 0 ? std::vector<std::string>{"0.2", "5"}
                                         : std::vector<std::string>{"1", "0.5", "0.2", "5"});
        }
        eg::EventRuntime runtime;
        runtime.Start(scene, {});
        g_allocationCount = 0;
        g_countAllocations = true;
        for (int tick = 0; tick < 1000; ++tick)
            runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        g_countAllocations = false;
        Check(g_allocationCount == 0, "a thousand tween ticks allocate nothing");
    }
}

void TestMaterialTextures()
{
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "eg-engine-material-textures";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "textures");
    const auto createTexture = [&root](const std::string& name) {
        std::ofstream file(root / "textures" / name, std::ios::binary);
        file << "not a real image";
    };
    createTexture("brick.png");
    createTexture("tile.png");
    for (int index = 0; index < 40; ++index)
        createTexture("many_" + std::to_string(index) + ".png");
    eg::EventRuntimeSettings settings;
    settings.projectRoot = root;

    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetMaterialTexture;
        action->materialProperty = eg::MaterialPropertyIndex("albedoMap");
        action->objectId = cubeId;
        action->text = "textures/brick.png";
        const std::uint64_t markerId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* check = scene.Events().AddEvent();
        eg::Condition* condition = scene.Events().AddCondition(check->id);
        condition->kind = eg::ConditionKind::MaterialTexture;
        condition->materialProperty = eg::MaterialPropertyIndex("albedoMap");
        condition->mode = 1;
        condition->text = "textures/brick.png";
        condition->objectId = cubeId;
        eg::Action* marker = scene.Events().AddAction(check->id);
        marker->kind = eg::ActionKind::ObjectNumber;
        marker->objectId = markerId;
        marker->property = eg::ObjectProperty::PositionX;
        marker->modify = eg::ModifyOp::Add;
        marker->args = {"1"};
        eg::EventRuntime runtime;
        runtime.Start(scene, settings);
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.FindObject(cubeId)->material.albedoMap == "textures/brick.png",
              "a texture action writes the path");
        Check(NearlyEqual(scene.FindObject(markerId)->transform.position.x, 1.0F),
              "the texture condition sees the swap in the same tick");
        Check(runtime.Stats().textureSwaps == 1, "the swap is counted");
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(runtime.Stats().skippedWrites >= 1,
              "a repeated swap to the same texture is a no-op");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        scene.FindObject(cubeId)->material.albedoMap = "textures/brick.png";
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* clear = scene.Events().AddAction(event->id);
        clear->kind = eg::ActionKind::SetMaterialTexture;
        clear->materialProperty = eg::MaterialPropertyIndex("albedoMap");
        clear->objectId = cubeId;
        eg::EventRuntime runtime;
        runtime.Start(scene, settings);
        runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        Check(scene.FindObject(cubeId)->material.albedoMap.empty(),
              "an empty texture path clears the slot");
    }
    {
        const auto droppedFor = [&settings](const std::string& path) {
            eg::Scene scene;
            const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
            eg::Event* event = scene.Events().AddEvent();
            eg::Action* action = scene.Events().AddAction(event->id);
            action->kind = eg::ActionKind::SetMaterialTexture;
            action->materialProperty = eg::MaterialPropertyIndex("albedoMap");
            action->objectId = cubeId;
            action->text = path;
            eg::EventRuntime runtime;
            runtime.Start(scene, settings);
            return runtime.DroppedRowCount() == 1;
        };
        Check(droppedFor("textures/missing.png"), "a missing texture file drops the row");
        Check(droppedFor("C:/textures/brick.png"), "a drive path drops the row");
        Check(droppedFor("../textures/brick.png"), "a parent path drops the row");
        Check(droppedFor("textures/brick.bmp"), "an unknown extension drops the row");
        Check(droppedFor(std::string(1025, 'a') + ".png"), "an over-long path drops the row");
        Check(!droppedFor("textures/brick.png"), "an existing project texture is accepted");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* first = scene.Events().AddAction(event->id);
        first->kind = eg::ActionKind::SetMaterialTexture;
        first->materialProperty = eg::MaterialPropertyIndex("albedoMap");
        first->objectId = cubeId;
        first->text = "textures/brick.png";
        eg::Action* second = scene.Events().AddAction(event->id);
        second->kind = eg::ActionKind::SetMaterialTexture;
        second->materialProperty = eg::MaterialPropertyIndex("albedoMap");
        second->objectId = cubeId;
        second->text = "textures/tile.png";
        eg::EventRuntime runtime;
        runtime.Start(scene, settings);
        g_allocationCount = 0;
        g_countAllocations = true;
        for (int tick = 0; tick < 1000; ++tick)
            runtime.Tick(scene, 1.0F / 60.0F, eg::InputSnapshot{});
        g_countAllocations = false;
        Check(g_allocationCount == 0, "a thousand texture swaps allocate nothing");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetMaterialTexture;
        action->materialProperty = eg::MaterialPropertyIndex("albedoMap");
        action->objectId = cubeId;
        action->text = "textures/brick.png";
        eg::EventRuntime runtime;
        runtime.Start(scene, settings);
        const std::vector<eg::MaterialPrewarmRequest>& requests = runtime.PrewarmRequests();
        bool hasBase = false;
        bool hasSwap = false;
        for (const eg::MaterialPrewarmRequest& request : requests) {
            if (request.material.albedoMap.empty())
                hasBase = true;
            if (request.material.albedoMap == "textures/brick.png")
                hasSwap = true;
        }
        Check(hasBase && hasSwap, "the base material and the single override are prewarmed");
        Check(!runtime.PrewarmOverflowed(), "a small sheet does not overflow the cap");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::SceneObject* cube = scene.FindObject(cubeId);
        cube->material.surfaceType = eg::SurfaceType::Opaque;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetMaterialChoice;
        action->materialProperty = eg::MaterialPropertyIndex("surfaceType");
        action->objectId = cubeId;
        action->mode = 3; // Transparent
        eg::EventRuntime runtime;
        runtime.Start(scene, settings);
        eg::Material fade = cube->material;
        fade.surfaceType = eg::SurfaceType::Transparent;
        const std::uint32_t expected =
            (1U << static_cast<unsigned>(eg::MaterialVariantIndex(cube->material))) |
            (1U << static_cast<unsigned>(eg::MaterialVariantIndex(fade)));
        bool found = false;
        for (const eg::MaterialPrewarmRequest& request : runtime.PrewarmRequests()) {
            if (request.material == cube->material)
                found = request.variantMask == expected;
        }
        Check(found, "a surface action prewarms both variants");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::SceneObject* cube = scene.FindObject(cubeId);
        cube->material.surfaceType = eg::SurfaceType::Opaque;
        eg::Event* event = scene.Events().AddEvent();
        eg::Action* action = scene.Events().AddAction(event->id);
        action->kind = eg::ActionKind::SetMaterialNumber;
        action->materialProperty = eg::MaterialPropertyIndex("opacity");
        action->objectId = cubeId;
        action->args = {"0.5"};
        eg::EventRuntime runtime;
        runtime.Start(scene, settings);
        eg::Material promoted = cube->material;
        promoted.surfaceType = eg::SurfaceType::Fade;
        bool found = false;
        for (const eg::MaterialPrewarmRequest& request : runtime.PrewarmRequests()) {
            if (request.material == cube->material)
                found = (request.variantMask &
                         (1U << static_cast<unsigned>(eg::MaterialVariantIndex(promoted)))) != 0;
        }
        Check(found, "an opacity action prewarms the fade variant");
    }
    {
        eg::Scene scene;
        const std::uint64_t cubeId = scene.AddObject(eg::ObjectType::Cube).id;
        eg::Event* event = scene.Events().AddEvent();
        for (int index = 0; index < 40; ++index) {
            eg::Action* action = scene.Events().AddAction(event->id);
            action->kind = eg::ActionKind::SetMaterialTexture;
            action->materialProperty = eg::MaterialPropertyIndex("albedoMap");
            action->objectId = cubeId;
            action->text = "textures/many_" + std::to_string(index) + ".png";
        }
        eg::EventRuntime runtime;
        runtime.Start(scene, settings);
        Check(runtime.PrewarmOverflowed(), "the prewarm cap reports overflow");
        Check(runtime.PrewarmRequests().size() <= 64, "the prewarm list stays under the cap");
    }
    std::filesystem::remove_all(root);
}

void TestMaterialSoak()
{
    eg::Scene scene;
    for (int index = 0; index < 2000; ++index) {
        eg::SceneObject& object = scene.AddObject(
            index % 5 == 0 ? eg::ObjectType::Model : eg::ObjectType::Cube);
        if (object.type == eg::ObjectType::Model)
            object.materialSlots = {eg::Material{}, eg::Material{}};
    }
    std::vector<std::uint64_t> ids;
    for (const eg::SceneObject& object : scene.Objects())
        ids.push_back(object.id);
    const std::span<const eg::MaterialPropertyInfo> properties = eg::MaterialProperties();
    std::uint32_t state = 0xabcdef01U;
    const auto next = [&state]() {
        state = state * 1664525U + 1013904223U;
        return state >> 8U;
    };
    const auto randomId = [&]() {
        return ids[static_cast<std::size_t>(next()) % ids.size()];
    };
    for (int eventIndex = 0; eventIndex < 500; ++eventIndex) {
        eg::Event* event = scene.Events().AddEvent();
        const int actionCount = 1 + static_cast<int>(next() % 3U);
        for (int index = 0; index < actionCount; ++index) {
            eg::Action* action = scene.Events().AddAction(event->id);
            action->objectId = randomId();
            const std::size_t propertyIndex =
                static_cast<std::size_t>(next()) % properties.size();
            const eg::MaterialPropertyInfo& property = properties[propertyIndex];
            action->materialProperty = static_cast<std::uint16_t>(propertyIndex + 1);
            action->slot = static_cast<std::uint8_t>(next() % 3U);
            switch (property.type) {
            case eg::MaterialPropertyType::Number:
                action->kind = next() % 2U == 0 ? eg::ActionKind::SetMaterialNumber
                                               : eg::ActionKind::TweenMaterialNumber;
                action->modify = static_cast<eg::ModifyOp>(next() % 5U);
                action->args = action->kind == eg::ActionKind::SetMaterialNumber
                    ? std::vector<std::string>{"0.5"}
                    : std::vector<std::string>{"0.5", "0.5"};
                break;
            case eg::MaterialPropertyType::Color:
                action->kind = next() % 2U == 0 ? eg::ActionKind::SetMaterialColor
                                               : eg::ActionKind::TweenMaterialColor;
                action->args = action->kind == eg::ActionKind::SetMaterialColor
                    ? std::vector<std::string>{"0.5", "0.5", "0.5"}
                    : std::vector<std::string>{"0.5", "0.5", "0.5", "0.5"};
                break;
            case eg::MaterialPropertyType::Choice:
            case eg::MaterialPropertyType::Bool:
            case eg::MaterialPropertyType::Channel:
                action->kind = eg::ActionKind::SetMaterialChoice;
                action->mode = static_cast<std::uint8_t>(next() % 4U);
                break;
            case eg::MaterialPropertyType::Texture:
                action->kind = eg::ActionKind::SetMaterialTexture;
                action->text = next() % 2U == 0 ? "textures/soak.png" : "";
                break;
            }
        }
        eg::Action* reset = scene.Events().AddAction(event->id);
        reset->kind = eg::ActionKind::ResetMaterialProperty;
        reset->objectId = randomId();
        reset->materialProperty = next() % 2U == 0
            ? static_cast<std::uint16_t>(0)
            : eg::MaterialPropertyIndex("roughness");
    }

    const auto run = [](eg::Scene& target) {
        eg::EventRuntime runtime;
        runtime.Start(target, {});
        for (int tick = 0; tick < 600; ++tick)
            runtime.Tick(target, 1.0F / 60.0F, eg::InputSnapshot{});
        return runtime.Stats();
    };
    eg::Scene first = scene;
    eg::Scene second = scene;
    eg::EventRuntime measured;
    measured.Start(first, {});
    g_allocationCount = 0;
    g_countAllocations = true;
    for (int tick = 0; tick < 600; ++tick)
        measured.Tick(first, 1.0F / 60.0F, eg::InputSnapshot{});
    g_countAllocations = false;
    const eg::EventRuntimeStats firstStats = measured.Stats();
    Check(g_allocationCount == 0, "the material soak allocates nothing per tick");
    const eg::EventRuntimeStats secondStats = run(second);
    Check(firstStats.tweenUpdates == secondStats.tweenUpdates &&
              firstStats.materialWrites == secondStats.materialWrites &&
              firstStats.textureSwaps == secondStats.textureSwaps,
          "two identical soak runs produce the same counters");
    for (std::size_t index = 0; index < first.Objects().size(); ++index) {
        const eg::SceneObject& left = first.Objects()[index];
        const eg::SceneObject& right = second.Objects()[index];
        Check(left.material == right.material, "the soak is deterministic");
        Check(left.materialSlots == right.materialSlots,
              "the soak is deterministic per slot");
        Check(eg::IsValidMaterial(left.material), "the soak keeps the material valid");
        for (const eg::Material& slot : left.materialSlots)
            Check(eg::IsValidMaterial(slot), "the soak keeps every slot valid");
    }
    Check(firstStats.tweenUpdates > 0, "the soak exercised tweens");
    Check(firstStats.skippedWrites > 0, "the soak exercised no-op writes");
    Check(firstStats.materialWrites > 0, "the soak exercised writes");
}

} // namespace

void TestMaterialKindHelpers()
{
    Check(eg::IsMaterialConditionKind(eg::ConditionKind::MaterialNumber),
          "material number is a material condition");
    Check(eg::IsMaterialConditionKind(eg::ConditionKind::MaterialTexture),
          "material texture is a material condition");
    Check(eg::IsMaterialConditionKind(eg::ConditionKind::ObjectOpacityFading),
          "opacity fading is a material condition");
    Check(!eg::IsMaterialConditionKind(eg::ConditionKind::ObjectNumber),
          "object number is not a material condition");
    Check(!eg::IsMaterialConditionKind(eg::ConditionKind::MouseWheel),
          "mouse wheel is not a material condition");
    Check(eg::IsMaterialActionKind(eg::ActionKind::SetMaterialNumber),
          "set material number is a material action");
    Check(eg::IsMaterialActionKind(eg::ActionKind::TweenMaterialColor),
          "tween material color is a material action");
    Check(eg::IsMaterialActionKind(eg::ActionKind::FadeOpacity),
          "fade opacity is a material action");
    Check(!eg::IsMaterialActionKind(eg::ActionKind::SetPosition),
          "set position is not a material action");
    Check(!eg::IsMaterialActionKind(eg::ActionKind::SetCursorMode),
          "set cursor mode is not a material action");
}

int main()
{
    TestEnumNames();
    TestIdsAreUniqueAndNeverReused();
    TestRowsAndDuplicates();
    TestRowOrder();
    TestSceneOwnsSheet();
    TestStructureRevision();
    TestLimits();
    TestEventSheetSerialization();
    TestEventSheetProjectRoundTrip();
    TestExpressions();
    TestMouseExpressions();
    TestExpressionNames();
    TestObjectMetrics();
    TestDirectionalLightEvents();
    TestDirectionalLightStateRows();
    TestCreateObjectActionModel();
    TestCreateObjectRuntime();
    TestCreateObjectRedirect();
    TestDeleteObjectModel();
    TestDeleteObjectRuntime();
    TestConditionTreeModel();
    TestConditionTreeRuntime();
    TestTriggerOnceAndCompareNumbersModel();
    TestTriggerOnceAndCompareNumbersRuntime();
    TestStringComparison();
    TestBasicSceneConditions();
    TestSceneStack();
    TestRotationProperties();
    TestInputLatch();
    TestMouseLatch();
    TestEventRuntime();
    TestEventHierarchyRuntime();
    TestMouseConditions();
    TestMousePicking();
    TestCursorLock();
    TestAngleActions();
    TestAngleConditions();
    TestEventHistory();
    TestEventSheetInvariants();
    TestActionArgumentCounts();
    TestMaterialKindHelpers();
    TestNumericPolicy();
    TestDistanceConditionWithInvalidConstant();
    TestObjectIdsAreNotReused();
    TestCollisionAndTransparencyModel();
    TestTransparencyConditions();
    TestCollisionConditions();
    TestMeshCollisionConditions();
    TestMaterialEventModel();
    TestMaterialConditions();
    TestMaterialWrites();
    TestMaterialTweens();
    TestMaterialTextures();
    TestMaterialSoak();
    BenchmarkAngleEvents();

    std::cout << "All event sheet checks passed\n";
    return EXIT_SUCCESS;
}
