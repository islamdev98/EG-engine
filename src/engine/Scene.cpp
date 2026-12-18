#include <eg/engine/Scene.hpp>
#include <eg/engine/MeshGeometry.hpp>

#include <algorithm>
#include <iterator>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace eg {

std::string_view ObjectTypeName(const ObjectType type)
{
    constexpr std::string_view names[] = {"cube", "capsule", "sphere", "plane",
                                          "cylinder", "cone", "torus", "pyramid",
                                          "mesh", "model"};
    const auto index = static_cast<std::size_t>(type);
    return index < std::size(names) ? names[index] : std::string_view{};
}

bool IsValidScriptPath(const std::string_view path)
{
    if (path.empty()) return true;
    constexpr std::size_t kMaxLength = 260;
    constexpr std::string_view kExtension = ".ar";
    if (path.size() > kMaxLength || path.size() <= kExtension.size()) return false;
    for (const char raw : path) {
        const auto c = static_cast<unsigned char>(raw);
        // Bytes >= 0x80 are UTF-8 (Arabic file names are expected here).
        if (c < 0x20 || c == 0x7F || raw == ':' || raw == '*' || raw == '?' ||
            raw == '"' || raw == '<' || raw == '>' || raw == '|')
            return false;
    }
    const std::string_view tail = path.substr(path.size() - kExtension.size());
    for (std::size_t i = 0; i < kExtension.size(); ++i) {
        const char lower = tail[i] >= 'A' && tail[i] <= 'Z'
            ? static_cast<char>(tail[i] - 'A' + 'a') : tail[i];
        if (lower != kExtension[i]) return false;
    }
    std::size_t start = 0;
    while (start <= path.size()) {
        std::size_t end = path.find_first_of("/\\", start);
        if (end == std::string_view::npos) end = path.size();
        const std::string_view part = path.substr(start, end - start);
        // Empty parts reject leading separators (absolute paths) and "a//b".
        if (part.empty() || part == "..") return false;
        if (end == path.size()) break;
        start = end + 1;
    }
    return true;
}

std::optional<ObjectType> ObjectTypeFromString(const std::string_view name)
{
    for (std::size_t index = 0; index < static_cast<std::size_t>(ObjectType::Count); ++index) {
        const auto type = static_cast<ObjectType>(index);
        if (ObjectTypeName(type) == name)
            return type;
    }
    return std::nullopt;
}

SceneObject& Scene::AddObject(const ObjectType type)
{
    SceneObject object;
    object.id = m_nextId++;
    object.type = type;
    object.transform = {}; // Every new object starts at the world origin.
    object.shape = DefaultShapeParameters(type);
    if (type == ObjectType::Mesh) object.mesh.revision = NextMeshRevision();

    const std::string_view typeName = ObjectTypeName(type);
    if (typeName.empty()) {
        object.type = ObjectType::Cube;
    }
    const std::string_view safeTypeName = typeName.empty() ? ObjectTypeName(ObjectType::Cube) : typeName;
    auto& typeCount = m_objectTypeCounts[static_cast<std::size_t>(object.type)];
    do {
        std::string displayName(safeTypeName);
        displayName.front() = static_cast<char>(displayName.front() - ('a' - 'A'));
        object.name = displayName + " " + std::to_string(++typeCount);
    }
    while (std::any_of(m_objects.begin(), m_objects.end(), [&object](const SceneObject& existing) {
        return existing.name == object.name;
    }));

    m_objects.push_back(std::move(object));
    return m_objects.back();
}

std::uint64_t Scene::FindOrCreateTemplate(const ObjectType type)
{
    if (ObjectTypeName(type).empty()) return 0;
    SceneObject prototype;
    prototype.type = type;
    prototype.shape = DefaultShapeParameters(type);
    if (type == ObjectType::Mesh) prototype.mesh.revision = NextMeshRevision();
    return FindOrCreateTemplate(prototype);
}

std::uint64_t Scene::FindOrCreateTemplate(const SceneObject& prototype)
{
    if (ObjectTypeName(prototype.type).empty()) return 0;
    const bool isModel = prototype.type == ObjectType::Model;
    const auto found = std::find_if(m_templates.begin(), m_templates.end(),
        [&prototype, isModel](const ObjectTemplate& item) {
            if (item.prototype.type != prototype.type) return false;
            if (isModel && prototype.modelHash != 0)
                return item.prototype.modelHash == prototype.modelHash;
            return item.prototype.material == Material{} &&
                item.prototype.materialSlots == prototype.materialSlots;
        });
    if (found != m_templates.end()) return found->id;

    ObjectTemplate objectTemplate;
    objectTemplate.id = m_nextTemplateId++;
    objectTemplate.name = prototype.name;
    if (objectTemplate.name.empty()) {
        objectTemplate.name.assign(ObjectTypeName(prototype.type));
        if (!objectTemplate.name.empty())
            objectTemplate.name.front() =
                static_cast<char>(objectTemplate.name.front() - ('a' - 'A'));
    }
    objectTemplate.prototype = prototype;
    objectTemplate.prototype.id = 0;
    objectTemplate.prototype.templateId = 0;
    objectTemplate.prototype.parentId = 0;
    objectTemplate.prototype.name = objectTemplate.name;
    m_templates.push_back(std::move(objectTemplate));
    return m_templates.back().id;
}

std::uint64_t Scene::Instantiate(const std::uint64_t templateId)
{
    const ObjectTemplate* source = FindTemplate(templateId);
    if (source == nullptr) return 0;
    const SceneObject prototype = source->prototype;
    SceneObject& added = AddObject(prototype.type);
    const std::uint64_t id = added.id;
    SceneObject instance = prototype;
    instance.id = id;
    instance.templateId = templateId;
    instance.name = added.name;
    instance.parentId = 0;
    instance.transform = {};
    *FindObject(id) = std::move(instance);
    return id;
}

ObjectTemplate* Scene::FindTemplate(const std::uint64_t templateId)
{
    const auto found = std::find_if(m_templates.begin(), m_templates.end(),
        [templateId](const ObjectTemplate& item) { return item.id == templateId; });
    return found == m_templates.end() ? nullptr : &*found;
}

const ObjectTemplate* Scene::FindTemplate(const std::uint64_t templateId) const
{
    const auto found = std::find_if(m_templates.begin(), m_templates.end(),
        [templateId](const ObjectTemplate& item) { return item.id == templateId; });
    return found == m_templates.end() ? nullptr : &*found;
}

bool Scene::ReplaceTemplates(std::vector<ObjectTemplate> templates)
{
    std::unordered_set<std::uint64_t> ids;
    std::uint64_t largestId = 0;
    for (const ObjectTemplate& objectTemplate : templates) {
        if (objectTemplate.id == 0 ||
            objectTemplate.id == std::numeric_limits<std::uint64_t>::max() ||
            !ids.insert(objectTemplate.id).second || objectTemplate.name.empty() ||
            ObjectTypeName(objectTemplate.prototype.type).empty())
            return false;
        largestId = (std::max)(largestId, objectTemplate.id);
    }
    m_templates = std::move(templates);
    m_nextTemplateId = (std::max)(m_nextTemplateId, largestId + 1);
    return true;
}

std::uint64_t Scene::DuplicateObject(const std::uint64_t id)
{
    const SceneObject* source = FindObject(id);
    if (source == nullptr)
        return 0;
    SceneObject duplicate = *source;
    const std::string sourceName = source->name;
    const ObjectType type = source->type;
    const Vec3 position = source->transform.position;

    SceneObject& added = AddObject(type);
    const std::uint64_t duplicateId = added.id;
    std::string duplicateName = sourceName + " Copy";
    std::uint32_t suffix = 2;
    while (std::any_of(m_objects.begin(), m_objects.end(), [&duplicateName](const SceneObject& item) {
        return item.name == duplicateName;
    })) {
        duplicateName = sourceName + " Copy " + std::to_string(suffix++);
    }

    duplicate.id = duplicateId;
    duplicate.name = std::move(duplicateName);
    duplicate.transform.position = {position.x + 1.0F, position.y, position.z};
    *FindObject(duplicateId) = std::move(duplicate);
    return duplicateId;
}

bool Scene::ReplaceObjects(std::vector<SceneObject> objects)
{
    std::unordered_set<std::uint64_t> ids;
    std::uint64_t largestId = 0;
    std::uint32_t typeCounts[static_cast<std::size_t>(ObjectType::Count)]{};
    for (const SceneObject& object : objects) {
        if (object.id == 0 || !ids.insert(object.id).second ||
            object.id == std::numeric_limits<std::uint64_t>::max())
            return false;
        largestId = (std::max)(largestId, object.id);
        if (ObjectTypeName(object.type).empty()) return false;
        ++typeCounts[static_cast<std::size_t>(object.type)];
    }

    for (const SceneObject& object : objects) {
        if (object.parentId != 0 && !ids.contains(object.parentId))
            return false;
        std::unordered_set<std::uint64_t> ancestry;
        std::uint64_t parentId = object.parentId;
        while (parentId != 0) {
            if (parentId == object.id || !ancestry.insert(parentId).second)
                return false;
            const auto parent = std::find_if(objects.begin(), objects.end(),
                [parentId](const SceneObject& candidate) { return candidate.id == parentId; });
            if (parent == objects.end()) return false;
            parentId = parent->parentId;
        }
    }

    m_objects = std::move(objects);
    m_nextId = (std::max)(m_nextId, largestId + 1);
    for (std::size_t index = 0; index < std::size(typeCounts); ++index)
        m_objectTypeCounts[index] = (std::max)(m_objectTypeCounts[index], typeCounts[index]);
    return true;
}

bool Scene::RemoveObject(const std::uint64_t id)
{
    const auto it = std::find_if(m_objects.begin(), m_objects.end(),
                                 [id](const SceneObject& object) { return object.id == id; });
    if (it == m_objects.end())
        return false;

    m_objects.erase(it);
    for (SceneObject& child : m_objects) {
        if (child.parentId == id) child.parentId = 0;
    }
    return true;
}

bool Scene::SetParent(const std::uint64_t id, const std::uint64_t parentId)
{
    SceneObject* object = FindObject(id);
    if (object == nullptr || id == parentId ||
        (parentId != 0 && FindObject(parentId) == nullptr))
        return false;
    std::uint64_t ancestorId = parentId;
    while (ancestorId != 0) {
        if (ancestorId == id) return false;
        const SceneObject* ancestor = FindObject(ancestorId);
        if (ancestor == nullptr) return false;
        ancestorId = ancestor->parentId;
    }
    object->parentId = parentId;
    return true;
}

SceneObject* Scene::FindObject(const std::uint64_t id)
{
    const auto it = std::find_if(m_objects.begin(), m_objects.end(),
                                 [id](const SceneObject& object) { return object.id == id; });
    return it == m_objects.end() ? nullptr : &*it;
}

const SceneObject* Scene::FindObject(const std::uint64_t id) const
{
    const auto it = std::find_if(m_objects.begin(), m_objects.end(),
                                 [id](const SceneObject& object) { return object.id == id; });
    return it == m_objects.end() ? nullptr : &*it;
}

} // namespace eg
