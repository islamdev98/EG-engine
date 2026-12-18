#pragma once

#include <eg/engine/Scene.hpp>
#include <eg/engine/RuntimeSession.hpp>
#include <eg/engine/PhysicsWorld.hpp>
#include <eg/engine/ScriptRuntime.hpp>
#include <eg/editor/EditorCamera.hpp>
#include <eg/editor/EditorHistory.hpp>
#include <eg/editor/FrameTimeProfiler.hpp>
#include <eg/editor/ModelCache.hpp>
#include <eg/editor/ModelImportDialog.hpp>
#include <eg/editor/RecentScenes.hpp>
#include <eg/editor/SceneViewportRenderer.hpp>
#include <eg/render/IRenderer.hpp>

#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <vector>

namespace eg::editor {

struct GizmoSettings {
    float screenSize = 0.12F;
    float moveSnap = 0.5F;
    float rotateSnapDegrees = 15.0F;
    float scaleSnap = 0.1F;
};

enum class FileDialogPurpose {
    ImportFbx,
    ReplaceMaterial,
    ReplaceAlbedoMap,
    ReplaceNormalMap,
    ReplaceOrmMap,
    ReplaceRoughnessMap,
    ReplaceMetallicMap,
    ReplaceAoMap,
    ReplaceEmissiveMap,
    ReplaceImportMaterial,
};

struct FileDialogResult {
    FileDialogPurpose purpose = FileDialogPurpose::ImportFbx;
    std::optional<std::filesystem::path> path;
};

class EditorPanels {
public:
    void Draw(Scene& scene, SceneViewportRenderer& viewport, eg::render::IRenderer& renderer);
    void QueueFileDialog(FileDialogPurpose purpose);
    void ProcessPendingActions(std::uintptr_t ownerWindow, Scene& scene);
    std::optional<FileDialogResult> TakeFileDialogResult();
    std::uint64_t SelectedObjectId() const { return m_selectedObjectId; }
    void AddRawMouseDelta(float deltaX, float deltaY);
    bool IsCameraCapturingMouse() const { return m_camera.IsFlying(); }
    // Where the embedded script host lives. Call once at startup; scripts only start when a
    // scene object has one, so a missing or unsupported Python never affects editing.
    void SetScriptingConfig(ScriptRuntimeConfig config);

private:
    void DrawSceneToolbar(Scene& scene);
    void DrawObjectList(Scene& scene);
    void DrawViewport(Scene& scene, SceneViewportRenderer& viewport,
                      eg::render::IRenderer& renderer);
    void DrawProperties(Scene& scene);
    void DrawModelingPanel(Scene& scene, SceneObject& object, bool& editActivated,
                           bool& editCommitted);
    void DrawMeshOverlay(const SceneObject& object, SceneViewportRenderer& viewport,
                         float viewportX, float viewportY, float width, float height);
    std::vector<std::uint32_t> SelectedMeshVertexList(const SceneObject& object) const;
    std::vector<std::uint32_t> SelectedMeshFaceList() const;
    void ClearMeshSelection();
    void SetStatus(std::string message);
    void AppendConsole(std::string line);
    void StartScripts(Scene& runtimeScene);
    void StopScripts();
    void DrainScriptMessages();
    void DrawScriptField(SceneObject& object, bool& editActivated, bool& editCommitted);
    std::filesystem::path ScriptBaseDirectory() const;
    void DrawConsole(float height);
    void ProcessOnePendingAction(std::uintptr_t ownerWindow);
    void ApplyMaterialDialogResults(Scene& scene);
    void ApplyImportMaterialResults();
    void ApplyModelImport(Scene& scene);
    void EnsureModelsUploaded(const Scene& scene, eg::render::IRenderer& renderer);
    std::filesystem::path ResolveModelPath(const SceneObject& object) const;
    ModelBoundsProvider MakeBoundsProvider() const
    {
        return [this](const SceneObject& object, Vec3& boundsMin, Vec3& boundsMax) {
            return m_modelCache.BoundsFor(object, boundsMin, boundsMax);
        };
    }

    std::uint64_t m_selectedObjectId = 0;
    enum class GizmoMode { Hand, Translate, Rotate, Scale, Universal };
    EditorCamera m_camera;
    bool m_localSpace = false;
    bool m_useCenterPivot = true;
    bool m_snapEnabled = false;
    GizmoSettings m_gizmoSettings{};
    EditorHistory m_history;
    std::vector<std::uint64_t> m_selectedObjectIds;
    std::vector<TransformState> m_gizmoBefore;
    SceneObject m_propertyEditBefore;
    std::uint64_t m_propertyEditObjectId = 0;
    bool m_propertyEditActive = false;

    enum class MeshEditMode { Vertex, Edge, Face };
    bool m_modelingMode = false;
    MeshEditMode m_meshEditMode = MeshEditMode::Vertex;
    std::uint64_t m_meshSelectionObjectId = 0;
    std::unordered_set<std::uint32_t> m_selectedMeshVertices;
    std::unordered_set<std::uint64_t> m_selectedMeshEdges;
    std::unordered_set<std::uint32_t> m_selectedMeshFaces;
    bool m_meshDragging = false;
    bool m_meshDragMoved = false;
    Vec3 m_meshDragStartWorld{};
    SceneSnapshot m_meshDragBefore;
    float m_meshExtrudeDistance = 0.25F;
    float m_meshInsetAmount = 0.10F;
    float m_meshBevelWidth = 0.05F;
    float m_meshMoveDelta[3] = {0.0F, 0.0F, 0.0F};
    int m_uvAxis = 1;
    float m_uvOffset[2] = {0.0F, 0.0F};
    float m_uvScale[2] = {1.0F, 1.0F};
    float m_uvRotation = 0.0F;
    char m_scenePath[260] = "scene.egscene";
    std::string m_status;
    std::deque<std::string> m_consoleMessages;
    std::deque<FileDialogPurpose> m_pendingFileDialogs;
    std::deque<FileDialogResult> m_fileDialogResults;
    std::uint64_t m_pendingMaterialObjectId = 0;
    int m_pendingMaterialSlot = -1; // -1: primitive material; >= 0: model slot
    ModelCache m_modelCache;
    std::unordered_set<std::string> m_reportedMissingModels;
    // Generated geometry uploads (primitives and editable meshes) keyed by
    // object id so stale GPU meshes are released when geometry changes.
    struct SceneMeshUpload {
        std::string key;
        eg::render::MeshHandle handle = eg::render::InvalidMeshHandle;
    };
    std::unordered_map<std::uint64_t, SceneMeshUpload> m_sceneMeshUploads;
    ModelImportDialog m_importDialog;
    int m_pendingImportMaterialSlot = -1;
    bool m_showViewportGrid = true;
    bool m_showViewportStats = true;
    RuntimeSession m_runtimeSession;
    std::unique_ptr<PhysicsWorld> m_physics; // Exists only while playing.
    ScriptRuntimeConfig m_scriptConfig;
    bool m_scriptConfigSet = false;
    std::unique_ptr<ScriptRuntime> m_scripts; // Created on the first Play that has scripts.
    bool m_scriptErrorShown = false;
    // Script path being typed in Properties; only valid paths are copied to the object.
    std::string m_scriptEdit;
    std::uint64_t m_scriptEditObjectId = 0;
    bool m_scriptFieldActive = false;
    std::vector<std::string> m_scriptChoices;
    FrameTimeProfiler m_frameTimeProfiler;
    RecentScenes m_recentScenes;
    bool m_recentScenesLoaded = false;
    bool m_boxSelecting = false;
    bool m_boxSelectionAdditive = false;
    float m_selectionStartX = 0.0F;
    float m_selectionStartY = 0.0F;
    bool m_gizmoWasUsing = false;
    float m_rawMouseDeltaX = 0.0F;
    float m_rawMouseDeltaY = 0.0F;
    float m_objectsPanelWidth = 230.0F;
    float m_propertiesPanelWidth = 300.0F;
    float m_consolePanelHeight = 80.0F;
    GizmoMode m_gizmoMode = GizmoMode::Translate;
};

} // namespace eg::editor
