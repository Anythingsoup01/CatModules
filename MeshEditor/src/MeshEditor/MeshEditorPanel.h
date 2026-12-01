#pragma once

#include "MeshEditor/MeshOps.h"

#include "CatEngine/AssetManager/Asset.h"
#include "CatEngine/Editor/EditorPanel.h"
#include "CatEngine/Renderer/Framebuffer.h"
#include "CatEngine/Renderer/Mesh.h"
#include "CatEngine/Renderer/PolyMesh.h"

#include <glm/glm.hpp>
#include <optional>

namespace CatEngine {

// ---------------------------------------------------------------------------------------------
// Mesh Editor: a mesh in a view of its own, and modelling it.
//
// Object mode (viewing): drag to orbit, right-drag (or Shift+drag) pans, the wheel zooms, F
// frames. Materials or Clay shading; wireframe, grid and bounds; the submesh list.
//
// Edit mode (Tab), as in Blender:
//   1 / 2 / 3       vertices / edges / faces
//   click, drag     select (only what's visible); Shift adds or toggles; A all, Alt+A none
//   G / R / S       move / rotate / scale the selection with the mouse; X / Y / Z lock to an
//                   axis; click or Enter confirms, Esc or right-click cancels
//   E               extrude the selected faces (then move them along their normal)
//   I               inset the selected faces (the mouse sets how far)
//   X, Delete       delete (what by the selection mode); M merges vertices at their centre
//   Ctrl+Z / Ctrl+Shift+Z undo / redo, Ctrl+S saves
//   middle-drag or Alt+drag orbits, right-drag pans
//
// Edits show at once. A .catmesh (made here) updates everywhere it's used as it's edited, and
// Save writes it. A model file (.glb, .obj...) or a primitive is saved as a new .catmesh.
// ---------------------------------------------------------------------------------------------
class MeshEditorPanel : public EditorPanel {
public:
  void OnImGuiRender(bool &isOpen) override;
  void SaveState(YAML::Emitter &out) const override;
  void LoadState(const YAML::Node &state) override;

  static void Open(AssetHandle mesh);
  static bool IsFocused(); // its keys are its own (EditorExtensions keyboard capture)

private:
  enum class Mode { Object = 0, Edit };
  enum class Tool { None = 0, Grab, Rotate, Scale, Inset };
  enum class Shading : int { Materials = 0, Clay };
  struct Snapshot {
    PolyMesh Mesh;
    MeshOps::Selection Selection;
  };

  // ---- UI ----
  void DrawToolbar();
  void DrawViewport(const Ref<Mesh> &mesh);
  void DrawSidebar(const Ref<Mesh> &mesh);
  void DrawUnsavedPopup();
  void Render(const Ref<Mesh> &mesh, uint32_t width, uint32_t height);
  void Frame(const Ref<Mesh> &mesh);
  glm::vec3 EyePosition() const;

  // ---- Editing ----
  void SwitchTo(AssetHandle mesh); // asks first if there are unsaved edits
  bool BeginEdit();                // loads the editable form of m_Mesh
  void EndEdit();                  // back to object mode (the edits are kept until saved or reverted)
  void DiscardEdits();
  bool Save();
  bool IsCatMesh() const;          // m_Mesh is a .catmesh asset (saved in place, live in the scene)
  void PushUndo();
  void Undo(bool redo);
  void OnMeshChanged();            // the preview (and a live .catmesh) rebuilt
  void HandleEditInput(bool hovered, const glm::vec2 &mouse);
  void HandleEditKeys(const glm::vec2 &mouse);

  // ---- Picking (screen pixels) ----
  bool Project(const glm::vec3 &p, glm::vec2 &screen) const;
  void MouseRay(const glm::vec2 &mouse, glm::vec3 &origin, glm::vec3 &direction) const;
  bool RayHitFace(const glm::vec3 &origin, const glm::vec3 &direction, uint32_t &face, float &t) const;
  bool IsVisible(const glm::vec3 &p) const;
  std::vector<uint32_t> PickAt(const glm::vec2 &mouse) const; // the vertices of what's under it
  void ClickSelect(const glm::vec2 &mouse, bool extend);
  void BoxSelect(const glm::vec2 &a, const glm::vec2 &b, bool extend);

  // ---- Transform tools ----
  void BeginTool(Tool tool, const glm::vec2 &mouse, int axis = 0);
  void UpdateTool(const glm::vec2 &mouse);
  void EndTool(bool confirm);
  glm::vec3 AxisVector(int axis) const;

private:
  AssetHandle m_Mesh = 0;
  Ref<Framebuffer> m_Framebuffer;
  bool m_DockToViewport = false;
  bool m_FocusPending = false;
  bool m_FramePending = true;

  // Orbit camera, and what Render last used (for picking).
  glm::vec3 m_Target{0.0f};
  float m_Distance = 3.0f;
  float m_Yaw = 0.7f, m_Pitch = 0.45f; // radians
  glm::mat4 m_View{1.0f}, m_Projection{1.0f};
  glm::vec2 m_ViewMin{0.0f}, m_ViewSize{1.0f};
  static constexpr float kFov = 40.0f; // degrees, vertical

  // Display
  Shading m_Shading = Shading::Materials;
  bool m_Wireframe = false;
  bool m_Grid = true;
  bool m_Bounds = false;
  int m_HoveredSubMesh = -1;
  const Mesh *m_EdgesFor = nullptr;
  size_t m_EdgesIndexCount = 0;
  std::vector<std::pair<uint32_t, uint32_t>> m_WireEdges;

  // Editing
  Mode m_Mode = Mode::Object;
  MeshOps::ElementMode m_Element = MeshOps::ElementMode::Vertex;
  AssetHandle m_EditingFor = 0;   // the mesh m_Poly is the editable form of (0: none loaded)
  PolyMesh m_Poly;
  MeshOps::Selection m_Selection;
  Ref<Mesh> m_EditPreview;        // m_Poly, drawable
  Ref<Mesh> m_Highlight;          // the selected faces (face mode), drawn over the mesh
  bool m_Unsaved = false;
  uint64_t m_Version = 0;         // bumped by every change (caches key on it)
  uint64_t m_EdgeCacheVersion = ~0ull;
  std::vector<std::pair<uint32_t, uint32_t>> m_EdgeCache;
  std::vector<Snapshot> m_UndoStack, m_RedoStack;
  std::optional<AssetHandle> m_PendingSwitch; // waiting on "unsaved edits?"

  // Mouse
  bool m_Pressed = false;   // left button went down over the view (selecting)
  bool m_BoxSelecting = false;
  glm::vec2 m_PressPosition{0.0f};

  // Transform tool
  Tool m_Tool = Tool::None;
  int m_Axis = 0;           // 0 free, 1 X, 2 Y, 3 Z, 4 the extrude normal
  glm::vec3 m_ToolNormal{0.0f, 1.0f, 0.0f};
  std::optional<Snapshot> m_ToolBefore; // the state before the operation (restored on cancel)
  PolyMesh m_ToolBase;      // what the tool transforms from (after an extrude's copy)
  glm::vec3 m_Pivot{0.0f};
  glm::vec2 m_ToolStartMouse{0.0f};
};

} // namespace CatEngine
