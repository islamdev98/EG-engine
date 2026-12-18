#include <eg/engine/SceneSerializer.hpp>
#include <eg/engine/assets/MaterialSerializer.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <locale>
#include <map>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace eg {
namespace {

constexpr std::uint64_t kSceneFormatVersion = 9;
constexpr std::size_t kMaximumDocumentBytes = 64U * 1024U * 1024U;

struct JsonValue {
    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue, std::less<>>;
    std::variant<std::nullptr_t, bool, double, std::string, Array, Object> value;
};

class JsonParser {
public:
    explicit JsonParser(const std::string_view input) : m_input(input) {}

    bool Parse(JsonValue& result, std::string& error)
    {
        SkipWhitespace();
        if (!ParseValue(result, 0)) {
            error = m_error;
            return false;
        }
        SkipWhitespace();
        if (m_position != m_input.size()) {
            Fail("Unexpected characters after the JSON document");
            error = m_error;
            return false;
        }
        return true;
    }

private:
    void SkipWhitespace()
    {
        while (m_position < m_input.size()) {
            const char c = m_input[m_position];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
                break;
            ++m_position;
        }
    }

    bool Fail(const char* message)
    {
        if (m_error.empty()) {
            m_error = message;
            m_error += " at byte ";
            m_error += std::to_string(m_position);
        }
        return false;
    }

    bool Consume(const char expected)
    {
        if (m_position >= m_input.size() || m_input[m_position] != expected)
            return Fail("Unexpected character");
        ++m_position;
        return true;
    }

    bool ParseValue(JsonValue& result, const unsigned depth)
    {
        if (depth > 64)
            return Fail("JSON nesting exceeds the supported limit");
        SkipWhitespace();
        if (m_position >= m_input.size())
            return Fail("Unexpected end of JSON input");
        switch (m_input[m_position]) {
        case '{': return ParseObject(result, depth + 1);
        case '[': return ParseArray(result, depth + 1);
        case '"': {
            std::string value;
            if (!ParseString(value)) return false;
            result.value = std::move(value);
            return true;
        }
        case 't': return ParseLiteral("true", JsonValue{true}, result);
        case 'f': return ParseLiteral("false", JsonValue{false}, result);
        case 'n': return ParseLiteral("null", JsonValue{nullptr}, result);
        default: return ParseNumber(result);
        }
    }

    bool ParseLiteral(const std::string_view literal, JsonValue value, JsonValue& result)
    {
        if (m_input.substr(m_position, literal.size()) != literal)
            return Fail("Invalid JSON literal");
        m_position += literal.size();
        result = std::move(value);
        return true;
    }

    static void AppendUtf8(std::string& output, const std::uint32_t codepoint)
    {
        if (codepoint <= 0x7fU) {
            output.push_back(static_cast<char>(codepoint));
        } else if (codepoint <= 0x7ffU) {
            output.push_back(static_cast<char>(0xc0U | (codepoint >> 6U)));
            output.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
        } else if (codepoint <= 0xffffU) {
            output.push_back(static_cast<char>(0xe0U | (codepoint >> 12U)));
            output.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3fU)));
            output.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
        } else {
            output.push_back(static_cast<char>(0xf0U | (codepoint >> 18U)));
            output.push_back(static_cast<char>(0x80U | ((codepoint >> 12U) & 0x3fU)));
            output.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3fU)));
            output.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
        }
    }

    bool ParseHex4(std::uint32_t& value)
    {
        value = 0;
        if (m_input.size() - m_position < 4)
            return Fail("Incomplete Unicode escape");
        for (unsigned i = 0; i < 4; ++i) {
            const char c = m_input[m_position++];
            unsigned digit = 0;
            if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') digit = static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A' + 10);
            else return Fail("Invalid Unicode escape");
            value = (value << 4U) | digit;
        }
        return true;
    }

    bool ParseString(std::string& result)
    {
        if (!Consume('"')) return false;
        while (m_position < m_input.size()) {
            const unsigned char c = static_cast<unsigned char>(m_input[m_position++]);
            if (c == '"') return true;
            if (c < 0x20U) return Fail("Unescaped control character in JSON string");
            if (c != '\\') {
                result.push_back(static_cast<char>(c));
                continue;
            }
            if (m_position >= m_input.size()) return Fail("Incomplete JSON escape");
            const char escaped = m_input[m_position++];
            switch (escaped) {
            case '"': result.push_back('"'); break;
            case '\\': result.push_back('\\'); break;
            case '/': result.push_back('/'); break;
            case 'b': result.push_back('\b'); break;
            case 'f': result.push_back('\f'); break;
            case 'n': result.push_back('\n'); break;
            case 'r': result.push_back('\r'); break;
            case 't': result.push_back('\t'); break;
            case 'u': {
                std::uint32_t codepoint = 0;
                if (!ParseHex4(codepoint)) return false;
                if (codepoint >= 0xd800U && codepoint <= 0xdbffU) {
                    if (m_input.size() - m_position < 6 || m_input[m_position] != '\\' ||
                        m_input[m_position + 1] != 'u')
                        return Fail("Missing low surrogate in Unicode escape");
                    m_position += 2;
                    std::uint32_t low = 0;
                    if (!ParseHex4(low)) return false;
                    if (low < 0xdc00U || low > 0xdfffU)
                        return Fail("Invalid low surrogate in Unicode escape");
                    codepoint = 0x10000U + ((codepoint - 0xd800U) << 10U) + (low - 0xdc00U);
                } else if (codepoint >= 0xdc00U && codepoint <= 0xdfffU) {
                    return Fail("Unexpected low surrogate in Unicode escape");
                }
                AppendUtf8(result, codepoint);
                break;
            }
            default: return Fail("Invalid JSON string escape");
            }
        }
        return Fail("Unterminated JSON string");
    }

    bool ParseNumber(JsonValue& result)
    {
        const std::size_t start = m_position;
        if (m_position < m_input.size() && m_input[m_position] == '-') ++m_position;
        if (m_position >= m_input.size()) return Fail("Incomplete JSON number");
        if (m_input[m_position] == '0') {
            ++m_position;
        } else if (m_input[m_position] >= '1' && m_input[m_position] <= '9') {
            while (m_position < m_input.size() && m_input[m_position] >= '0' &&
                   m_input[m_position] <= '9') ++m_position;
        } else {
            return Fail("Invalid JSON number");
        }
        if (m_position < m_input.size() && m_input[m_position] == '.') {
            ++m_position;
            const std::size_t fractionStart = m_position;
            while (m_position < m_input.size() && m_input[m_position] >= '0' &&
                   m_input[m_position] <= '9') ++m_position;
            if (fractionStart == m_position) return Fail("Invalid JSON fraction");
        }
        if (m_position < m_input.size() && (m_input[m_position] == 'e' || m_input[m_position] == 'E')) {
            ++m_position;
            if (m_position < m_input.size() && (m_input[m_position] == '+' || m_input[m_position] == '-'))
                ++m_position;
            const std::size_t exponentStart = m_position;
            while (m_position < m_input.size() && m_input[m_position] >= '0' &&
                   m_input[m_position] <= '9') ++m_position;
            if (exponentStart == m_position) return Fail("Invalid JSON exponent");
        }
        std::string token(m_input.substr(start, m_position - start));
        char* end = nullptr;
        const double value = std::strtod(token.c_str(), &end);
        if (end != token.c_str() + token.size() || !std::isfinite(value))
            return Fail("JSON number is not finite or representable");
        result.value = value;
        return true;
    }

    bool ParseArray(JsonValue& result, const unsigned depth)
    {
        ++m_position;
        JsonValue::Array array;
        SkipWhitespace();
        if (m_position < m_input.size() && m_input[m_position] == ']') {
            ++m_position;
            result.value = std::move(array);
            return true;
        }
        for (;;) {
            JsonValue item;
            if (!ParseValue(item, depth)) return false;
            array.push_back(std::move(item));
            SkipWhitespace();
            if (m_position >= m_input.size()) return Fail("Unterminated JSON array");
            if (m_input[m_position] == ']') {
                ++m_position;
                result.value = std::move(array);
                return true;
            }
            if (m_input[m_position++] != ',') return Fail("Expected comma in JSON array");
        }
    }

    bool ParseObject(JsonValue& result, const unsigned depth)
    {
        ++m_position;
        JsonValue::Object object;
        SkipWhitespace();
        if (m_position < m_input.size() && m_input[m_position] == '}') {
            ++m_position;
            result.value = std::move(object);
            return true;
        }
        for (;;) {
            SkipWhitespace();
            if (m_position >= m_input.size() || m_input[m_position] != '"')
                return Fail("Expected string key in JSON object");
            std::string key;
            if (!ParseString(key)) return false;
            SkipWhitespace();
            if (m_position >= m_input.size() || m_input[m_position++] != ':')
                return Fail("Expected colon after JSON object key");
            JsonValue item;
            if (!ParseValue(item, depth)) return false;
            if (!object.emplace(std::move(key), std::move(item)).second)
                return Fail("Duplicate key in JSON object");
            SkipWhitespace();
            if (m_position >= m_input.size()) return Fail("Unterminated JSON object");
            if (m_input[m_position] == '}') {
                ++m_position;
                result.value = std::move(object);
                return true;
            }
            if (m_input[m_position++] != ',') return Fail("Expected comma in JSON object");
        }
    }

    std::string_view m_input;
    std::size_t m_position = 0;
    std::string m_error;
};

void SetError(std::string* error, std::string message)
{
    if (error != nullptr) *error = std::move(message);
}

void WriteEscaped(std::ostream& stream, const std::string& value)
{
    constexpr char digits[] = "0123456789abcdef";
    stream.put('"');
    for (const unsigned char c : value) {
        switch (c) {
        case '"': stream << "\\\""; break;
        case '\\': stream << "\\\\"; break;
        case '\b': stream << "\\b"; break;
        case '\f': stream << "\\f"; break;
        case '\n': stream << "\\n"; break;
        case '\r': stream << "\\r"; break;
        case '\t': stream << "\\t"; break;
        default:
            if (c < 0x20U) {
                stream << "\\u00" << digits[c >> 4U] << digits[c & 0x0fU];
            } else {
                stream.put(static_cast<char>(c));
            }
        }
    }
    stream.put('"');
}

bool WriteFloat(std::ostream& stream, const float value)
{
    if (!std::isfinite(value)) return false;
    stream << std::setprecision(std::numeric_limits<float>::max_digits10) << value;
    return static_cast<bool>(stream);
}

bool WriteVec3(std::ostream& stream, const Vec3& value)
{
    stream.put('[');
    if (!WriteFloat(stream, value.x)) return false;
    stream.put(',');
    if (!WriteFloat(stream, value.y)) return false;
    stream.put(',');
    if (!WriteFloat(stream, value.z)) return false;
    stream.put(']');
    return static_cast<bool>(stream);
}

const JsonValue* Find(const JsonValue::Object& object, std::string_view key);

bool ReadFloat(const JsonValue::Object& object, const std::string_view key, float& result,
               const float minimum, const float maximum)
{
    const JsonValue* value = Find(object, key);
    const auto* number = value == nullptr ? nullptr : std::get_if<double>(&value->value);
    if (number == nullptr || !std::isfinite(*number) || *number < minimum || *number > maximum ||
        *number < -std::numeric_limits<float>::max() ||
        *number > std::numeric_limits<float>::max())
        return false;
    result = static_cast<float>(*number);
    return std::isfinite(result);
}

bool ValidColor(const Vec3& color)
{
    return std::isfinite(color.x) && std::isfinite(color.y) && std::isfinite(color.z) &&
        color.x >= 0.0F && color.x <= 1.0F && color.y >= 0.0F && color.y <= 1.0F &&
        color.z >= 0.0F && color.z <= 1.0F;
}

bool ValidEmissive(const Vec3& emissive)
{
    return std::isfinite(emissive.x) && std::isfinite(emissive.y) &&
        std::isfinite(emissive.z) && emissive.x >= 0.0F && emissive.y >= 0.0F &&
        emissive.z >= 0.0F;
}

const JsonValue* Find(const JsonValue::Object& object, const std::string_view key)
{
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
}

bool ReadString(const JsonValue::Object& object, const std::string_view key, std::string& result)
{
    const JsonValue* value = Find(object, key);
    if (value == nullptr) return false;
    const auto* text = std::get_if<std::string>(&value->value);
    if (text == nullptr) return false;
    result = *text;
    return true;
}

bool ReadOptionalString(const JsonValue::Object& object, const std::string_view key,
                        std::string& result)
{
    if (Find(object, key) == nullptr) {
        result.clear();
        return true;
    }
    return ReadString(object, key, result);
}

bool ReadVec3(const JsonValue::Object& object, const std::string_view key, Vec3& result)
{
    const JsonValue* value = Find(object, key);
    if (value == nullptr) return false;
    const auto* array = std::get_if<JsonValue::Array>(&value->value);
    if (array == nullptr || array->size() != 3) return false;
    std::array<float, 3> components{};
    for (std::size_t i = 0; i < components.size(); ++i) {
        const auto* number = std::get_if<double>(&(*array)[i].value);
        if (number == nullptr || !std::isfinite(*number) ||
            *number < -std::numeric_limits<float>::max() ||
            *number > std::numeric_limits<float>::max()) return false;
        components[i] = static_cast<float>(*number);
        if (!std::isfinite(components[i])) return false;
    }
    result = {components[0], components[1], components[2]};
    return true;
}

bool ReadVec2Value(const JsonValue& value, Vec2& result)
{
    const auto* array = std::get_if<JsonValue::Array>(&value.value);
    if (array == nullptr || array->size() != 2) return false;
    std::array<float, 2> components{};
    for (std::size_t i = 0; i < components.size(); ++i) {
        const auto* number = std::get_if<double>(&(*array)[i].value);
        if (number == nullptr || !std::isfinite(*number) ||
            *number < -std::numeric_limits<float>::max() ||
            *number > std::numeric_limits<float>::max()) return false;
        components[i] = static_cast<float>(*number);
        if (!std::isfinite(components[i])) return false;
    }
    result = {components[0], components[1]};
    return true;
}

bool ReadIndexValue(const JsonValue& value, std::uint32_t& result,
                    const std::uint32_t maximum)
{
    const auto* number = std::get_if<double>(&value.value);
    if (number == nullptr || !std::isfinite(*number) || *number < 0.0 ||
        *number > static_cast<double>(maximum) ||
        std::floor(*number) != *number)
        return false;
    result = static_cast<std::uint32_t>(*number);
    return true;
}

bool ReadMaterialObject(const JsonValue::Object& material, Material& result,
                        const std::uint64_t formatVersion)
{
    if (formatVersion < 4) {
        if (!ReadVec3(material, "color", result.baseColor) ||
            !ReadFloat(material, "roughness", result.roughness, 0.0F, 1.0F))
            return false;
    } else if (!ReadVec3(material, "baseColor", result.baseColor) ||
               !ReadFloat(material, "metallic", result.metallic, 0.0F, 1.0F) ||
               !ReadFloat(material, "roughness", result.roughness, 0.0F, 1.0F) ||
               !ReadVec3(material, "emissive", result.emissive) ||
               !ReadFloat(material, "normalScale", result.normalScale, 0.0F,
                          std::numeric_limits<float>::max()) ||
               !ReadFloat(material, "occlusionStrength", result.occlusionStrength,
                          0.0F, 1.0F) ||
               !ReadString(material, "albedoMap", result.albedoMap) ||
               !ReadString(material, "normalMap", result.normalMap) ||
               !ReadString(material, "ormMap", result.ormMap) ||
               !ReadOptionalString(material, "roughnessMap", result.roughnessMap) ||
               !ReadOptionalString(material, "metallicMap", result.metallicMap) ||
               !ReadOptionalString(material, "aoMap", result.aoMap) ||
               !ReadString(material, "emissiveMap", result.emissiveMap) ||
               !ReadString(material, "sourceFile", result.sourceFile)) {
        return false;
    }
    return ValidColor(result.baseColor) && ValidEmissive(result.emissive);
}

bool ReadObject(const JsonValue& value, SceneObject& result, const std::uint64_t formatVersion)
{
    const auto* object = std::get_if<JsonValue::Object>(&value.value);
    if (object == nullptr) return false;
    std::string idText;
    std::string typeText;
    if (!ReadString(*object, "id", idText) || !ReadString(*object, "type", typeText) ||
        !ReadString(*object, "name", result.name)) return false;
    const auto [ptr, error] = std::from_chars(idText.data(), idText.data() + idText.size(), result.id);
    if (error != std::errc{} || ptr != idText.data() + idText.size() || result.id == 0) return false;
    if (formatVersion >= 5) {
        std::string templateIdText;
        if (!ReadString(*object, "templateId", templateIdText)) return false;
        const auto [templatePtr, templateError] = std::from_chars(
            templateIdText.data(), templateIdText.data() + templateIdText.size(), result.templateId);
        if (templateError != std::errc{} || templatePtr != templateIdText.data() + templateIdText.size())
            return false;
    }
    if (formatVersion >= 2) {
        std::string parentIdText;
        if (!ReadString(*object, "parentId", parentIdText)) return false;
        const auto [parentPtr, parentError] = std::from_chars(
            parentIdText.data(), parentIdText.data() + parentIdText.size(), result.parentId);
        if (parentError != std::errc{} || parentPtr != parentIdText.data() + parentIdText.size())
            return false;
    }
    const auto type = ObjectTypeFromString(typeText);
    if (!type) return false;
    result.type = *type;

    const JsonValue* transformValue = Find(*object, "transform");
    if (transformValue == nullptr) return false;
    const auto* transform = std::get_if<JsonValue::Object>(&transformValue->value);
    if (transform == nullptr || !ReadVec3(*transform, "position", result.transform.position) ||
        !ReadVec3(*transform, "rotation", result.transform.rotation) ||
        !ReadVec3(*transform, "scale", result.transform.scale)) return false;
    if (formatVersion >= 3) {
        const JsonValue* materialValue = Find(*object, "material");
        if (materialValue == nullptr) return false;
        const auto* material = std::get_if<JsonValue::Object>(&materialValue->value);
        if (material == nullptr || !ReadMaterialObject(*material, result.material, formatVersion))
            return false;
    }
    if (formatVersion >= 6) {
        if (!ReadString(*object, "modelPath", result.modelPath)) return false;
        std::string hashText;
        if (!ReadString(*object, "modelHash", hashText)) return false;
        const auto [hashPtr, hashError] = std::from_chars(
            hashText.data(), hashText.data() + hashText.size(), result.modelHash);
        if (hashError != std::errc{} || hashPtr != hashText.data() + hashText.size())
            return false;
        const JsonValue* slotsValue = Find(*object, "materialSlots");
        const auto* slots = slotsValue == nullptr ? nullptr
            : std::get_if<JsonValue::Array>(&slotsValue->value);
        if (slots == nullptr) return false;
        result.materialSlots.clear();
        result.materialSlots.reserve(slots->size());
        for (const JsonValue& slotValue : *slots) {
            const auto* slotObject = std::get_if<JsonValue::Object>(&slotValue.value);
            Material slot;
            if (slotObject == nullptr ||
                !ReadMaterialObject(*slotObject, slot, formatVersion))
                return false;
            result.materialSlots.push_back(std::move(slot));
        }
    }
    if (formatVersion >= 7) {
        const JsonValue* physicsValue = Find(*object, "physics");
        const auto* physics = physicsValue == nullptr ? nullptr
            : std::get_if<JsonValue::Object>(&physicsValue->value);
        std::string body;
        if (physics == nullptr || !ReadString(*physics, "body", body) ||
            !ReadFloat(*physics, "mass", result.physics.mass, 0.001F, 100000.0F) ||
            !ReadFloat(*physics, "friction", result.physics.friction, 0.0F, 10.0F) ||
            !ReadFloat(*physics, "restitution", result.physics.restitution, 0.0F, 1.0F))
            return false;
        if (body == "none") result.physics.body = BodyType::None;
        else if (body == "static") result.physics.body = BodyType::Static;
        else if (body == "dynamic") result.physics.body = BodyType::Dynamic;
        else if (body == "kinematic" && formatVersion >= 8) result.physics.body = BodyType::Kinematic;
        else return false;
        if (formatVersion >= 8) {
            const auto within = [](const Vec3& value, const float limit) {
                return std::abs(value.x) <= limit && std::abs(value.y) <= limit &&
                    std::abs(value.z) <= limit;
            };
            if (!ReadFloat(*physics, "gravityScale", result.physics.gravityScale, -10.0F, 10.0F) ||
                !ReadFloat(*physics, "linearDamping", result.physics.linearDamping, 0.0F, 1.0F) ||
                !ReadFloat(*physics, "angularDamping", result.physics.angularDamping, 0.0F, 1.0F) ||
                !ReadVec3(*physics, "linearVelocity", result.physics.linearVelocity) ||
                !ReadVec3(*physics, "angularVelocity", result.physics.angularVelocity) ||
                !within(result.physics.linearVelocity, 500.0F) ||
                !within(result.physics.angularVelocity, 2700.0F))
                return false;
        }
    }

    if (formatVersion >= 9) {
        // The path is executed in Play mode, so an escaping or absolute path
        // makes the whole document invalid instead of being silently kept.
        if (!ReadString(*object, "script", result.script) || !IsValidScriptPath(result.script))
            return false;
    }

    // Shape and editable-mesh data are optional so older documents still load.
    const JsonValue* shapeValue = Find(*object, "shape");
    if (shapeValue != nullptr) {
        const auto* shape = std::get_if<JsonValue::Object>(&shapeValue->value);
        if (shape == nullptr) return false;
        if (!ReadVec3(*shape, "dimensions", result.shape.dimensions)) return false;
        std::uint32_t sides = 32;
        std::uint32_t rings = 12;
        const JsonValue* sidesValue = Find(*shape, "sides");
        const JsonValue* ringsValue = Find(*shape, "rings");
        if (sidesValue == nullptr || ringsValue == nullptr ||
            !ReadIndexValue(*sidesValue, sides, 256) ||
            !ReadIndexValue(*ringsValue, rings, 256) ||
            sides < 3 || rings < 3 ||
            result.shape.dimensions.x < 0.001F || result.shape.dimensions.y < 0.001F ||
            result.shape.dimensions.z < 0.001F ||
            result.shape.dimensions.x > 10000.0F || result.shape.dimensions.y > 10000.0F ||
            result.shape.dimensions.z > 10000.0F)
            return false;
        result.shape.sides = static_cast<int>(sides);
        result.shape.rings = static_cast<int>(rings);
    }

    const JsonValue* meshValue = Find(*object, "mesh");
    if (meshValue != nullptr) {
        const auto* meshObject = std::get_if<JsonValue::Object>(&meshValue->value);
        if (meshObject == nullptr) return false;
        std::string revisionText;
        if (Find(*meshObject, "revision") != nullptr) {
            if (!ReadString(*meshObject, "revision", revisionText)) return false;
            const auto [revisionPtr, revisionError] = std::from_chars(
                revisionText.data(), revisionText.data() + revisionText.size(),
                result.mesh.revision);
            if (revisionError != std::errc{} ||
                revisionPtr != revisionText.data() + revisionText.size())
                return false;
        }
        const JsonValue* verticesValue = Find(*meshObject, "vertices");
        const auto* vertices = verticesValue == nullptr ? nullptr
            : std::get_if<JsonValue::Array>(&verticesValue->value);
        const JsonValue* facesValue = Find(*meshObject, "faces");
        const auto* faces = facesValue == nullptr ? nullptr
            : std::get_if<JsonValue::Array>(&facesValue->value);
        if (vertices == nullptr || faces == nullptr ||
            vertices->size() > 200000 || faces->size() > 200000)
            return false;
        result.mesh.vertices.reserve(vertices->size());
        for (const JsonValue& vertexValue : *vertices) {
            const auto* vertex = std::get_if<JsonValue::Array>(&vertexValue.value);
            if (vertex == nullptr || vertex->size() != 3) return false;
            std::array<float, 3> components{};
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const auto* number = std::get_if<double>(&(*vertex)[axis].value);
                if (number == nullptr || !std::isfinite(*number) ||
                    *number < -std::numeric_limits<float>::max() ||
                    *number > std::numeric_limits<float>::max())
                    return false;
                components[axis] = static_cast<float>(*number);
            }
            result.mesh.vertices.push_back(
                {components[0], components[1], components[2]});
        }
        result.mesh.faces.reserve(faces->size());
        if (result.mesh.vertices.empty() && !faces->empty()) return false;
        for (const JsonValue& faceValue : *faces) {
            const auto* faceObject = std::get_if<JsonValue::Object>(&faceValue.value);
            if (faceObject == nullptr) return false;
            const JsonValue* indicesValue = Find(*faceObject, "indices");
            const auto* indices = indicesValue == nullptr ? nullptr
                : std::get_if<JsonValue::Array>(&indicesValue->value);
            if (indices == nullptr || indices->size() < 3 || indices->size() > 512)
                return false;
            MeshFace face;
            face.indices.reserve(indices->size());
            const std::uint32_t maximumIndex =
                static_cast<std::uint32_t>(result.mesh.vertices.size() - 1);
            for (const JsonValue& indexValue : *indices) {
                std::uint32_t index = 0;
                if (!ReadIndexValue(indexValue, index, maximumIndex))
                    return false;
                face.indices.push_back(index);
            }
            const JsonValue* uvsValue = Find(*faceObject, "uvs");
            if (uvsValue != nullptr) {
                const auto* uvs = std::get_if<JsonValue::Array>(&uvsValue->value);
                if (uvs == nullptr || uvs->size() != face.indices.size()) return false;
                face.uvs.reserve(uvs->size());
                for (const JsonValue& uvValue : *uvs) {
                    Vec2 uv;
                    if (!ReadVec2Value(uvValue, uv)) return false;
                    face.uvs.push_back(uv);
                }
            } else {
                face.uvs.assign(face.indices.size(), Vec2{});
            }
            result.mesh.faces.push_back(std::move(face));
        }
    }
    return true;
}

} // namespace

namespace {

bool ValidPbrMaterial(const Material& material)
{
    return ValidColor(material.baseColor) && ValidEmissive(material.emissive) &&
        std::isfinite(material.metallic) && material.metallic >= 0.0F &&
        material.metallic <= 1.0F && std::isfinite(material.roughness) &&
        material.roughness >= 0.0F && material.roughness <= 1.0F &&
        std::isfinite(material.normalScale) && material.normalScale >= 0.0F &&
        std::isfinite(material.occlusionStrength) && material.occlusionStrength >= 0.0F &&
        material.occlusionStrength <= 1.0F;
}

bool WriteMaterialObject(std::ostringstream& stream, const Material& material,
                         const char* materialError, std::string* error)
{
    if (!ValidPbrMaterial(material)) {
        SetError(error, materialError);
        return false;
    }
    stream << "{\"baseColor\": ";
    if (!WriteVec3(stream, material.baseColor)) {
        SetError(error, "Scene contains an invalid material color.");
        return false;
    }
    stream << ", \"metallic\": ";
    if (!WriteFloat(stream, material.metallic)) return false;
    stream << ", \"roughness\": ";
    if (!WriteFloat(stream, material.roughness)) return false;
    stream << ", \"emissive\": ";
    if (!WriteVec3(stream, material.emissive)) return false;
    stream << ", \"normalScale\": ";
    if (!WriteFloat(stream, material.normalScale)) return false;
    stream << ", \"occlusionStrength\": ";
    if (!WriteFloat(stream, material.occlusionStrength)) return false;
    stream << ", \"albedoMap\": ";
    WriteEscaped(stream, material.albedoMap);
    stream << ", \"normalMap\": ";
    WriteEscaped(stream, material.normalMap);
    stream << ", \"ormMap\": ";
    WriteEscaped(stream, material.ormMap);
    stream << ", \"roughnessMap\": ";
    WriteEscaped(stream, material.roughnessMap);
    stream << ", \"metallicMap\": ";
    WriteEscaped(stream, material.metallicMap);
    stream << ", \"aoMap\": ";
    WriteEscaped(stream, material.aoMap);
    stream << ", \"emissiveMap\": ";
    WriteEscaped(stream, material.emissiveMap);
    stream << ", \"sourceFile\": ";
    WriteEscaped(stream, material.sourceFile);
    stream.put('}');
    return static_cast<bool>(stream);
}

// Writes one object (or a library prototype with placeholder id/link values)
// in the current scene format. Shared so objects and prototypes cannot drift.
bool WriteSerializedObject(std::ostringstream& stream, const SceneObject& object,
                           const std::uint64_t id, const std::uint64_t templateId,
                           const char* materialError, std::string* error)
{
    const std::string_view typeName = ObjectTypeName(object.type);
    if (typeName.empty()) {
        SetError(error, "Scene contains an unsupported object type.");
        return false;
    }
    if (!IsValidScriptPath(object.script)) {
        SetError(error, "Scene contains an invalid script path.");
        return false;
    }
    stream << "\n    {\"id\": \"" << id << "\", \"templateId\": \"" << templateId
           << "\", \"type\": \"" << typeName << "\", \"name\": ";
    WriteEscaped(stream, object.name);
    stream << ", \"parentId\": \"" << object.parentId
           << "\", \"transform\": {\"position\": ";
    if (!WriteVec3(stream, object.transform.position)) {
        SetError(error, "Scene contains a non-finite position value.");
        return false;
    }
    stream << ", \"rotation\": ";
    if (!WriteVec3(stream, object.transform.rotation)) {
        SetError(error, "Scene contains a non-finite rotation value.");
        return false;
    }
    stream << ", \"scale\": ";
    if (!WriteVec3(stream, object.transform.scale)) {
        SetError(error, "Scene contains a non-finite scale value.");
        return false;
    }
    stream << "}, \"material\": ";
    if (!WriteMaterialObject(stream, object.material, materialError, error)) return false;
    stream << ", \"script\": ";
    WriteEscaped(stream, object.script);
    stream << ", \"modelPath\": ";
    WriteEscaped(stream, object.modelPath);
    stream << ", \"modelHash\": \"" << object.modelHash << "\", \"materialSlots\": [";
    bool firstSlot = true;
    for (const Material& slot : object.materialSlots) {
        if (!firstSlot) stream.put(',');
        firstSlot = false;
        if (!WriteMaterialObject(stream, slot, materialError, error)) return false;
    }
    const char* body = object.physics.body == BodyType::Dynamic ? "dynamic"
        : object.physics.body == BodyType::Kinematic ? "kinematic"
        : object.physics.body == BodyType::Static ? "static" : "none";
    stream << "], \"physics\": {\"body\": \"" << body << "\", \"mass\": ";
    if (!WriteFloat(stream, object.physics.mass)) return false;
    stream << ", \"friction\": ";
    if (!WriteFloat(stream, object.physics.friction)) return false;
    stream << ", \"restitution\": ";
    if (!WriteFloat(stream, object.physics.restitution)) return false;
    stream << ", \"gravityScale\": ";
    if (!WriteFloat(stream, object.physics.gravityScale)) return false;
    stream << ", \"linearDamping\": ";
    if (!WriteFloat(stream, object.physics.linearDamping)) return false;
    stream << ", \"angularDamping\": ";
    if (!WriteFloat(stream, object.physics.angularDamping)) return false;
    stream << ", \"linearVelocity\": ";
    if (!WriteVec3(stream, object.physics.linearVelocity)) return false;
    stream << ", \"angularVelocity\": ";
    if (!WriteVec3(stream, object.physics.angularVelocity)) return false;
    stream << "}, \"shape\": {\"dimensions\": ";
    if (!WriteVec3(stream, object.shape.dimensions)) {
        SetError(error, "Scene contains invalid shape dimensions.");
        return false;
    }
    stream << ", \"sides\": " << object.shape.sides << ", \"rings\": "
           << object.shape.rings << "}, \"mesh\": {\"revision\": \""
           << object.mesh.revision << "\", \"vertices\": [";
    for (std::size_t index = 0; index < object.mesh.vertices.size(); ++index) {
        if (index != 0) stream.put(',');
        if (!WriteVec3(stream, object.mesh.vertices[index])) {
            SetError(error, "Scene contains a non-finite mesh vertex.");
            return false;
        }
    }
    stream << "], \"faces\": [";
    for (std::size_t faceIndex = 0; faceIndex < object.mesh.faces.size(); ++faceIndex) {
        if (faceIndex != 0) stream.put(',');
        const MeshFace& face = object.mesh.faces[faceIndex];
        stream << "{\"indices\": [";
        for (std::size_t corner = 0; corner < face.indices.size(); ++corner) {
            if (corner != 0) stream.put(',');
            stream << face.indices[corner];
        }
        stream << "], \"uvs\": [";
        for (std::size_t corner = 0; corner < face.uvs.size(); ++corner) {
            if (corner != 0) stream.put(',');
            stream.put('[');
            if (!WriteFloat(stream, face.uvs[corner].x)) return false;
            stream.put(',');
            if (!WriteFloat(stream, face.uvs[corner].y)) return false;
            stream.put(']');
        }
        stream << "]}";
    }
    stream << "]}}";
    return static_cast<bool>(stream);
}

} // namespace

bool SerializeScene(const Scene& scene, std::string& output, std::string* error)
{
    Scene validatedScene;
    if (!validatedScene.ReplaceObjects(scene.Objects()) ||
        !validatedScene.ReplaceTemplates(scene.Templates())) {
        SetError(error, "Scene contains an invalid hierarchy or library template.");
        return false;
    }
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    for (const SceneObject& object : scene.Objects()) {
        if (object.templateId != 0 && scene.FindTemplate(object.templateId) == nullptr) {
            SetError(error, "Scene object references a missing library template.");
            return false;
        }
    }
    stream << "{\n  \"format\": \"eg-engine-scene\",\n  \"version\": "
           << kSceneFormatVersion << ",\n  \"objects\": [";
    bool first = true;
    for (const SceneObject& object : scene.Objects()) {
        if (object.id == 0 || object.id == std::numeric_limits<std::uint64_t>::max()) {
            SetError(error, "Scene contains an invalid object ID.");
            return false;
        }
        if (!first) stream.put(',');
        first = false;
        if (!WriteSerializedObject(stream, object, object.id, object.templateId,
                                   "Scene contains invalid material values.", error))
            return false;
    }
    stream << "\n  ],\n  \"templates\": [";
    first = true;
    for (const ObjectTemplate& objectTemplate : scene.Templates()) {
        const SceneObject& prototype = objectTemplate.prototype;
        if (objectTemplate.id == 0 || objectTemplate.id == std::numeric_limits<std::uint64_t>::max() ||
            objectTemplate.name.empty() || ObjectTypeName(prototype.type).empty()) {
            SetError(error, "Scene contains an invalid library template.");
            return false;
        }
        if (!first) stream.put(',');
        first = false;
        stream << "\n    {\"id\": \"" << objectTemplate.id << "\", \"name\": ";
        WriteEscaped(stream, objectTemplate.name);
        // Prototypes are stored with placeholder id/link/parent values (see reader).
        SceneObject storedPrototype = prototype;
        storedPrototype.parentId = 0;
        stream << ", \"prototype\": ";
        if (!WriteSerializedObject(stream, storedPrototype, 1, 0,
                                   "Scene contains invalid library template material values.",
                                   error))
            return false;
        stream.put('}');
    }
    stream << "\n  ]\n}\n";
    if (!stream) {
        SetError(error, "Failed while creating the scene document.");
        return false;
    }
    output = std::move(stream).str();
    if (output.size() > kMaximumDocumentBytes) {
        SetError(error, "Scene document exceeds the 64 MiB size limit.");
        output.clear();
        return false;
    }
    if (error != nullptr) error->clear();
    return true;
}

bool DeserializeScene(const std::string_view input, Scene& scene, std::string* error)
{
    if (input.size() > kMaximumDocumentBytes) {
        SetError(error, "Scene document exceeds the 64 MiB size limit.");
        return false;
    }
    JsonValue root;
    std::string parseError;
    if (!JsonParser(input).Parse(root, parseError)) {
        SetError(error, std::move(parseError));
        return false;
    }
    const auto* object = std::get_if<JsonValue::Object>(&root.value);
    if (object == nullptr) {
        SetError(error, "Scene document root must be a JSON object.");
        return false;
    }
    std::string format;
    if (!ReadString(*object, "format", format) || format != "eg-engine-scene") {
        SetError(error, "File is not an EG Engine scene document.");
        return false;
    }
    const JsonValue* versionValue = Find(*object, "version");
    const auto* version = versionValue == nullptr ? nullptr : std::get_if<double>(&versionValue->value);
    if (version == nullptr || (*version != 1.0 && *version != 2.0 && *version != 3.0 &&
        *version != 4.0 && *version != 5.0 && *version != 6.0 && *version != 7.0 &&
        *version != 8.0 && *version != static_cast<double>(kSceneFormatVersion))) {
        SetError(error, "Unsupported or missing EG Engine scene format version.");
        return false;
    }
    const JsonValue* objectsValue = Find(*object, "objects");
    const auto* objects = objectsValue == nullptr ? nullptr : std::get_if<JsonValue::Array>(&objectsValue->value);
    if (objects == nullptr) {
        SetError(error, "Scene document is missing its objects array.");
        return false;
    }
    std::vector<SceneObject> loaded;
    loaded.reserve(objects->size());
    for (const JsonValue& value : *objects) {
        SceneObject item;
        if (!ReadObject(value, item, static_cast<std::uint64_t>(*version))) {
            SetError(error, "Scene object has an invalid ID, type, name, or transform.");
            return false;
        }
        loaded.push_back(std::move(item));
    }
    std::vector<ObjectTemplate> templates;
    if (*version >= 5.0) {
        const JsonValue* templatesValue = Find(*object, "templates");
        const auto* templateArray = templatesValue == nullptr ? nullptr :
            std::get_if<JsonValue::Array>(&templatesValue->value);
        if (templateArray == nullptr) {
            SetError(error, "Scene document is missing its templates array.");
            return false;
        }
        templates.reserve(templateArray->size());
        for (const JsonValue& value : *templateArray) {
            const auto* entry = std::get_if<JsonValue::Object>(&value.value);
            if (entry == nullptr) {
                SetError(error, "Scene library template is invalid.");
                return false;
            }
            ObjectTemplate item;
            std::string idText;
            const JsonValue* prototypeValue = Find(*entry, "prototype");
            if (!ReadString(*entry, "id", idText) || !ReadString(*entry, "name", item.name) ||
                prototypeValue == nullptr) {
                SetError(error, "Scene library template is invalid.");
                return false;
            }
            const auto [idPtr, idError] = std::from_chars(
                idText.data(), idText.data() + idText.size(), item.id);
            if (idError != std::errc{} || idPtr != idText.data() + idText.size() ||
                !ReadObject(*prototypeValue, item.prototype,
                            static_cast<std::uint64_t>(*version))) {
                SetError(error, "Scene library template is invalid.");
                return false;
            }
            item.prototype.templateId = 0;
            item.prototype.id = 0;
            item.prototype.parentId = 0;
            templates.push_back(std::move(item));
        }
        for (const SceneObject& item : loaded) {
            if (item.templateId != 0 && std::none_of(templates.begin(), templates.end(),
                    [&item](const ObjectTemplate& objectTemplate) {
                        return objectTemplate.id == item.templateId;
                    })) {
                SetError(error, "Scene object references a missing library template.");
                return false;
            }
        }
    }
    // Validate on a scratch scene first so a rejected document leaves the
    // target untouched, then apply through the target's Replace* methods so
    // its monotonic ID/template-ID allocators are preserved across loads.
    Scene validated;
    if (!validated.ReplaceObjects(loaded) || !validated.ReplaceTemplates(templates)) {
        SetError(error, "Scene document contains duplicate IDs or an invalid hierarchy.");
        return false;
    }
    if (!scene.ReplaceObjects(std::move(loaded)) ||
        !scene.ReplaceTemplates(std::move(templates))) {
        SetError(error, "Scene document contains duplicate IDs or an invalid hierarchy.");
        return false;
    }
    if (error != nullptr) error->clear();
    return true;
}

bool SerializeMaterial(const MaterialDocument& document, std::string& output,
                       std::string* error)
{
    const Material& material = document.material;
    if (document.name.empty() || !ValidColor(material.baseColor) ||
        !ValidEmissive(material.emissive) || !std::isfinite(material.metallic) ||
        material.metallic < 0.0F || material.metallic > 1.0F ||
        !std::isfinite(material.roughness) || material.roughness < 0.0F ||
        material.roughness > 1.0F || !std::isfinite(material.normalScale) ||
        material.normalScale < 0.0F || !std::isfinite(material.occlusionStrength) ||
        material.occlusionStrength < 0.0F || material.occlusionStrength > 1.0F) {
        SetError(error, "Material document contains an invalid name or PBR value.");
        return false;
    }
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << "{\n  \"format\": \"eg-engine-material\",\n  \"version\": 1,\n  \"name\": ";
    WriteEscaped(stream, document.name);
    stream << ",\n  \"baseColor\": ";
    if (!WriteVec3(stream, material.baseColor)) return false;
    stream << ",\n  \"metallic\": ";
    if (!WriteFloat(stream, material.metallic)) return false;
    stream << ",\n  \"roughness\": ";
    if (!WriteFloat(stream, material.roughness)) return false;
    stream << ",\n  \"emissive\": ";
    if (!WriteVec3(stream, material.emissive)) return false;
    stream << ",\n  \"normalScale\": ";
    if (!WriteFloat(stream, material.normalScale)) return false;
    stream << ",\n  \"occlusionStrength\": ";
    if (!WriteFloat(stream, material.occlusionStrength)) return false;
    stream << ",\n  \"textures\": {\n    \"albedo\": ";
    WriteEscaped(stream, material.albedoMap);
    stream << ",\n    \"normal\": ";
    WriteEscaped(stream, material.normalMap);
    stream << ",\n    \"orm\": ";
    WriteEscaped(stream, material.ormMap);
    stream << ",\n    \"roughness\": ";
    WriteEscaped(stream, document.roughnessMap.empty()
        ? material.roughnessMap : document.roughnessMap);
    stream << ",\n    \"metallic\": ";
    WriteEscaped(stream, document.metallicMap.empty()
        ? material.metallicMap : document.metallicMap);
    stream << ",\n    \"ao\": ";
    WriteEscaped(stream, document.aoMap.empty() ? material.aoMap : document.aoMap);
    stream << ",\n    \"emissive\": ";
    WriteEscaped(stream, material.emissiveMap);
    stream << "\n  }\n}\n";
    if (!stream || stream.str().size() > kMaximumDocumentBytes) {
        SetError(error, "Material document exceeds the 64 MiB size limit.");
        return false;
    }
    output = std::move(stream).str();
    if (error != nullptr) error->clear();
    return true;
}

bool DeserializeMaterial(const std::string_view input, MaterialDocument& document,
                         std::string* error)
{
    if (input.size() > kMaximumDocumentBytes) {
        SetError(error, "Material document exceeds the 64 MiB size limit.");
        return false;
    }
    JsonValue root;
    std::string parseError;
    if (!JsonParser(input).Parse(root, parseError)) {
        SetError(error, "Invalid material JSON: " + parseError);
        return false;
    }
    const auto* object = std::get_if<JsonValue::Object>(&root.value);
    if (object == nullptr) {
        SetError(error, "Material document root must be an object.");
        return false;
    }
    std::string format;
    std::string name;
    if (!ReadString(*object, "format", format) || format != "eg-engine-material" ||
        !ReadString(*object, "name", name) || name.empty()) {
        SetError(error, "Material document has an unsupported format or missing name.");
        return false;
    }
    const JsonValue* versionValue = Find(*object, "version");
    const auto* version = versionValue == nullptr ? nullptr : std::get_if<double>(&versionValue->value);
    if (version == nullptr || *version != 1.0) {
        SetError(error, "Unsupported material document version.");
        return false;
    }
    MaterialDocument result;
    result.name = std::move(name);
    if (!ReadVec3(*object, "baseColor", result.material.baseColor) ||
        !ReadFloat(*object, "metallic", result.material.metallic, 0.0F, 1.0F) ||
        !ReadFloat(*object, "roughness", result.material.roughness, 0.0F, 1.0F) ||
        !ReadVec3(*object, "emissive", result.material.emissive) ||
        !ReadFloat(*object, "normalScale", result.material.normalScale, 0.0F,
                   std::numeric_limits<float>::max()) ||
        !ReadFloat(*object, "occlusionStrength", result.material.occlusionStrength, 0.0F, 1.0F) ||
        !ValidColor(result.material.baseColor) || !ValidEmissive(result.material.emissive)) {
        SetError(error, "Material document contains invalid PBR values.");
        return false;
    }
    const JsonValue* texturesValue = Find(*object, "textures");
    const auto* textures = texturesValue == nullptr
        ? nullptr : std::get_if<JsonValue::Object>(&texturesValue->value);
    if (textures == nullptr ||
        !ReadString(*textures, "albedo", result.material.albedoMap) ||
        !ReadString(*textures, "normal", result.material.normalMap) ||
        !ReadString(*textures, "orm", result.material.ormMap) ||
        !ReadString(*textures, "roughness", result.roughnessMap) ||
        !ReadString(*textures, "metallic", result.metallicMap) ||
        !ReadString(*textures, "ao", result.aoMap) ||
        !ReadString(*textures, "emissive", result.material.emissiveMap)) {
        SetError(error, "Material document is missing one or more texture paths.");
        return false;
    }
    result.material.roughnessMap = result.roughnessMap;
    result.material.metallicMap = result.metallicMap;
    result.material.aoMap = result.aoMap;
    document = std::move(result);
    if (error != nullptr) error->clear();
    return true;
}

bool SaveMaterial(const MaterialDocument& material, const std::filesystem::path& path,
                  std::string* error)
{
    std::string contents;
    if (!SerializeMaterial(material, contents, error)) return false;
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        SetError(error, "Could not open material file for writing: " + path.string());
        return false;
    }
    stream.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    stream.flush();
    if (!stream) {
        SetError(error, "Failed while writing material file: " + path.string());
        return false;
    }
    if (error != nullptr) error->clear();
    return true;
}

bool LoadMaterial(const std::filesystem::path& path, MaterialDocument& material,
                  std::string* error)
{
    std::error_code sizeError;
    const std::uintmax_t fileSize = std::filesystem::file_size(path, sizeError);
    if (sizeError || fileSize == 0 || fileSize > kMaximumDocumentBytes) {
        SetError(error, sizeError ? "Could not read material file size: " + sizeError.message()
                                  : "Material file is empty or exceeds the 64 MiB limit.");
        return false;
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        SetError(error, "Could not open material file: " + path.string());
        return false;
    }
    std::string contents((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    if (stream.bad()) {
        SetError(error, "Failed while reading material file: " + path.string());
        return false;
    }
    return DeserializeMaterial(contents, material, error);
}

bool PackOrmImage(const ImageData* ao, const ImageData* roughness, const ImageData* metallic,
                  const float defaultAo, const float defaultRoughness,
                  const float defaultMetallic, ImageData& output)
{
    const auto validDefault = [](const float value) {
        return std::isfinite(value) && value >= 0.0F && value <= 1.0F;
    };
    if (!validDefault(defaultAo) || !validDefault(defaultRoughness) ||
        !validDefault(defaultMetallic)) return false;
    const ImageData* sources[] = {ao, roughness, metallic};
    const ImageData* dimensions = nullptr;
    for (const ImageData* source : sources) {
        if (source == nullptr) continue;
        if (source->width == 0 || source->height == 0 ||
            static_cast<std::uint64_t>(source->width) * source->height > 64U * 1024U * 1024U ||
            source->rgba.size() != static_cast<std::size_t>(source->width) * source->height * 4U)
            return false;
        if (dimensions != nullptr && (source->width != dimensions->width ||
                                      source->height != dimensions->height)) return false;
        dimensions = source;
    }
    if (dimensions == nullptr) return false;
    ImageData packed;
    packed.width = dimensions->width;
    packed.height = dimensions->height;
    const std::size_t pixelCount = static_cast<std::size_t>(packed.width) * packed.height;
    packed.rgba.resize(pixelCount * 4U);
    const std::uint8_t defaults[] = {
        static_cast<std::uint8_t>(std::lround(defaultAo * 255.0F)),
        static_cast<std::uint8_t>(std::lround(defaultRoughness * 255.0F)),
        static_cast<std::uint8_t>(std::lround(defaultMetallic * 255.0F))};
    for (std::size_t pixel = 0; pixel < pixelCount; ++pixel) {
        for (std::size_t channel = 0; channel < 3; ++channel)
            packed.rgba[pixel * 4U + channel] = sources[channel] == nullptr
                ? defaults[channel] : sources[channel]->rgba[pixel * 4U];
        packed.rgba[pixel * 4U + 3U] = 255;
    }
    output = std::move(packed);
    return true;
}

bool SaveScene(const Scene& scene, const std::filesystem::path& path, std::string* error)
{
    std::string document;
    if (!SerializeScene(scene, document, error)) return false;
    std::filesystem::path temporary = path;
    temporary += ".tmp";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream) {
            SetError(error, "Could not open temporary scene file for writing: " + temporary.string());
            return false;
        }
        stream.write(document.data(), static_cast<std::streamsize>(document.size()));
        stream.flush();
        if (!stream) {
            stream.close();
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            SetError(error, "Failed to write the scene file: " + temporary.string());
            return false;
        }
    }
#ifdef _WIN32
    if (MoveFileExW(temporary.c_str(), path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
        const DWORD code = GetLastError();
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        SetError(error, "Could not replace the scene file (Windows error " +
                            std::to_string(code) + ").");
        return false;
    }
#else
    std::error_code renameError;
    std::filesystem::rename(temporary, path, renameError);
    if (renameError) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        SetError(error, "Could not replace the scene file: " + renameError.message());
        return false;
    }
#endif
    if (error != nullptr) error->clear();
    return true;
}

bool LoadScene(const std::filesystem::path& path, Scene& scene, std::string* error)
{
    std::error_code sizeError;
    const std::uintmax_t fileSize = std::filesystem::file_size(path, sizeError);
    if (sizeError) {
        SetError(error, "Could not read scene file size: " + sizeError.message());
        return false;
    }
    if (fileSize > kMaximumDocumentBytes) {
        SetError(error, "Scene file exceeds the 64 MiB size limit.");
        return false;
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        SetError(error, "Could not open scene file: " + path.string());
        return false;
    }
    std::string document((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    if (stream.bad()) {
        SetError(error, "Failed while reading the scene file: " + path.string());
        return false;
    }
    return DeserializeScene(document, scene, error);
}

} // namespace eg
