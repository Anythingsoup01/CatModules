#pragma once

#include "MeshEditor/MeshOps.h"
#include "MeshEditor/TexturePainter.h"

#include "CatEngine/AssetManager/Asset.h"
#include "CatEngine/Editor/EditorPanel.h"
#include "CatEngine/Renderer/Framebuffer.h"
#include "CatEngine/Renderer/ImageOps.h"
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
//   Ctrl+R          loop cut: hover an edge, click, slide the new loop, click
//   Ctrl+B          bevel the selected edges (the mouse sets the width)
//   K               knife: click points across the faces, Enter cuts (Shift+Enter: hidden too)
//   X, Delete       delete (what by the selection mode); M merges vertices at their centre
//   Ctrl+Z / Ctrl+Shift+Z undo / redo, Ctrl+S saves, F frames the selection
//   middle-drag or Alt+drag orbits, right-drag pans
//   UVs: seams (Mark / Clear Seam), Unwrap, Smart / Cube / View projection, Pack; the UV editor
//   beside the view (click / box select faces, G / R / S, the wheel zooms, middle-drag pans)
//
// Paint mode, after Substance Painter: a material brush painting colour, roughness, metallic and
// height (bumps) into layers on the mesh (its UVs mustn't overlap), through a stencil image if
// one's on (S + drag moves it). Drag paints; [ / ] size, E eraser, Ctrl+Z undo. Saved as
// <Mesh>_BaseColor.png, _MetallicRoughness.png and _Normal.png (a texture set: the Assets panel
// shows the maps under the colour) with a <Mesh>_Painted material, and <Mesh>.catpaint (layers).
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
  static bool IsShowing(); // its tab is the one showing (the scene panels step aside)

private:
  enum class Mode { Object = 0, Edit, Paint };
  enum class Tool { None = 0, Grab, Rotate, Scale, Inset, LoopCut, Bevel, Knife };
  enum class Shading : int { Materials = 0, Clay };
  // The tool strip on the left of the view (as in Blender): what a drag in the view does.
  enum class ActiveTool : int { Select = 0, Move, Rotate, Scale, Extrude, Inset, Count };
  enum class CutTool { LoopCut, Bevel, Knife };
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
  bool LoadEditable();             // m_Poly: the editable form of m_Mesh (if not loaded already)
  bool BeginEdit();                // edit mode (loading the editable form)
  void EndEdit();                  // back to object mode (the edits are kept until saved or reverted)
  void DiscardEdits();
  bool Save();
  bool IsCatMesh() const;          // m_Mesh is a .catmesh asset (saved in place, live in the scene)
  void PushUndo();
  void Undo(bool redo);
  void OnMeshChanged();            // the preview (and a live .catmesh) rebuilt
  void HandleEditInput(bool hovered, const glm::vec2 &mouse);
  void HandleEditKeys(const glm::vec2 &mouse);
  void FrameSelection();           // F: the selection (or the whole mesh) fills the view
  void StartExtrude(const glm::vec2 &mouse);
  void StartInset(const glm::vec2 &mouse);
  void DrawToolStrip(const glm::vec2 &viewMin);
  void DrawItemPanel();            // the selection's median, typed in (Blender's N panel)
  // Loop cut (Ctrl+R), bevel (Ctrl+B), knife (K): MeshEditorCut.cpp.
  void StartCutTool(CutTool tool, const glm::vec2 &mouse);
  bool HandleCutInput(bool hovered, const glm::vec2 &mouse); // true while a cut tool has the mouse
  bool HandleCutKeys(const glm::vec2 &mouse);                // true if it used the keys
  void UpdateBevel(const glm::vec2 &mouse);
  void ApplyKnife(bool throughEverything);
  void DrawCutOverlay(const glm::vec2 &mouse);
  bool EdgeUnderMouse(const glm::vec2 &mouse, uint32_t &a, uint32_t &b, float &t) const;
  bool Export(bool gltf); // a .glb (glTF) or .obj, wherever the user picks

  // ---- UVs (MeshEditorUVPaint.cpp) ----
  void DrawUVSidebar();
  void DrawUVEditor(const glm::vec2 &size);
  glm::vec2 UVToScreen(const glm::vec2 &uv) const;
  glm::vec2 ScreenToUV(const glm::vec2 &screen) const;
  int FaceAtUV(const glm::vec2 &uv) const;
  void BeginUVTool(Tool tool, const glm::vec2 &mouse);
  void UpdateUVTool(const glm::vec2 &mouse);
  void EndUVTool(bool confirm);
  void ApplyUVOperation(const char *name, const std::function<void(const std::vector<uint32_t> &)> &op);

  // ---- Paint (MeshEditorUVPaint.cpp) ----
  bool BeginPaint();
  void DrawPaintSidebar();
  void HandlePaintInput(bool hovered, const glm::vec2 &mouse);
  void DrawBrushCursor(const glm::vec3 &eye);
  bool SavePaint();
  void PaintPaths(std::filesystem::path &dir, std::string &base) const;
  float BrushRadiusAt(const glm::vec3 &point) const; // the brush's size in world units there
  void DrawLayers();
  // The stencil: an image over the view masking the brush (S + drag moves it, S + right-drag
  // turns it, S + wheel sizes it).
  bool StencilReady();
  float StencilAt(const glm::vec3 &point) const; // 0..1 where that spot is on screen
  void HandleStencilInput(bool hovered);
  void DrawStencil();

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

  ActiveTool m_ActiveTool = ActiveTool::Select;

  // Cut tools
  bool m_LoopHover = false, m_LoopSliding = false;
  uint32_t m_LoopA = 0, m_LoopB = 0;
  float m_LoopT = 0.5f;
  float m_BevelWidth = 0.0f, m_BevelMax = 0.0f;
  std::vector<glm::vec2> m_KnifePoints; // on screen
  bool m_ToolFromDrag = false; // the tool came from a drag (the tool strip): it ends on release

  // UV editor
  bool m_ShowUVEditor = true;
  bool m_UVHovered = false;          // (last frame: which view the keys belong to)
  glm::vec2 m_UVViewMin{0.0f}, m_UVViewSize{1.0f};
  glm::vec2 m_UVPan{0.5f};           // the UV at the view's centre
  float m_UVZoom = 1.0f;
  Tool m_UVTool = Tool::None;
  int m_UVAxis = 0;                  // 0 free, 1 U, 2 V
  std::vector<std::pair<uint32_t, uint32_t>> m_UVCorners; // (face, corner) the tool moves
  std::vector<glm::vec2> m_UVBase;
  glm::vec2 m_UVPivot{0.0f};
  glm::vec2 m_UVStartMouse{0.0f};
  bool m_UVPressed = false, m_UVBoxSelecting = false;
  glm::vec2 m_UVPressPosition{0.0f};

  // Paint
  TexturePainter m_Painter;
  TexturePainter::Brush m_Brush;
  AssetHandle m_PainterFor = 0;
  uint64_t m_PainterMeshVersion = ~0ull;
  int m_PaintResolution = 1024;
  bool m_Painting = false;
  glm::vec3 m_LastDab{0.0f};
  bool m_CursorValid = false;
  glm::vec3 m_CursorPoint{0.0f}, m_CursorNormal{0.0f, 1.0f, 0.0f};
  std::string m_LayerName; // (the active layer's name, being typed)

  // Stencil
  bool m_StencilOn = false;
  AssetHandle m_StencilTexture = 0, m_StencilLoadedFor = 0;
  ImageOps::Image m_StencilImage; // row 0 at the top
  glm::vec2 m_StencilCenter{0.5f}; // in the view, 0..1
  float m_StencilScale = 0.6f;     // its height, as a share of the view's
  float m_StencilAngle = 0.0f;     // radians
  float m_StencilShow = 0.35f;     // how strongly it's drawn over the view
  bool m_StencilTile = false, m_StencilInvert = false;
  bool m_StencilGrab = false;      // S held: the mouse moves, turns and sizes it
};

} // namespace CatEngine
