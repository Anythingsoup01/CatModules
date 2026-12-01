#pragma once

#include "CatEngine/AssetManager/Asset.h"
#include "CatEngine/Editor/EditorPanel.h"
#include "CatEngine/Renderer/Framebuffer.h"
#include "CatEngine/Renderer/Mesh.h"

#include <glm/glm.hpp>

namespace CatEngine {

// ---------------------------------------------------------------------------------------------
// Mesh Editor: a mesh in a view of its own.
//
// - Open a mesh by double-clicking it in the Assets panel, or pick one (a primitive or any
//   project mesh) from the toolbar.
// - Left- or middle-drag orbits, right-drag (or Shift+drag) pans, the wheel zooms, F frames it.
// - Shading: the mesh's materials, or Clay (plain, to judge the shape). Wireframe, grid and
//   bounds overlays. Hovering a submesh in the list highlights it.
// ---------------------------------------------------------------------------------------------
class MeshEditorPanel : public EditorPanel {
public:
  void OnImGuiRender(bool &isOpen) override;
  void SaveState(YAML::Emitter &out) const override;
  void LoadState(const YAML::Node &state) override;

  static void Open(AssetHandle mesh);

private:
  void DrawToolbar();
  void DrawViewport(const Ref<Mesh> &mesh);
  void DrawSidebar(const Ref<Mesh> &mesh);
  void Render(const Ref<Mesh> &mesh, uint32_t width, uint32_t height);
  void Frame(const Ref<Mesh> &mesh);
  const std::vector<std::pair<uint32_t, uint32_t>> &Edges(const Ref<Mesh> &mesh);
  glm::vec3 EyePosition() const;

private:
  AssetHandle m_Mesh = 0;
  Ref<Framebuffer> m_Framebuffer;
  bool m_DockToViewport = false;
  bool m_FocusPending = false;
  bool m_FramePending = true;

  // Orbit camera
  glm::vec3 m_Target{0.0f};
  float m_Distance = 3.0f;
  float m_Yaw = 0.7f, m_Pitch = 0.45f; // radians
  bool m_ViewHovered = false;

  // Display
  enum class Shading : int { Materials = 0, Clay };
  Shading m_Shading = Shading::Materials;
  bool m_Wireframe = false;
  bool m_Grid = true;
  bool m_Bounds = false;
  int m_HoveredSubMesh = -1;

  // Wireframe edges, worked out once per mesh (and again when it changes size).
  const Mesh *m_EdgesFor = nullptr;
  size_t m_EdgesIndexCount = 0;
  std::vector<std::pair<uint32_t, uint32_t>> m_Edges;
};

} // namespace CatEngine
