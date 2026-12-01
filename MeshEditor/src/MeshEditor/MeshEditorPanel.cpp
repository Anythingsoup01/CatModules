#include "cepch.h" // IWYU pragma: keep

#include "MeshEditor/MeshEditorPanel.h"
#include "MeshEditor/MeshExport.h"
#include "MeshEditor/MeshUV.h"

#include "CatEngine/FileDialog/FileDialog.h"

#include "CatEngine/AssetManager/AssetManager.h"
#include "CatEngine/Core/Formatter.h"
#include "CatEngine/Editor/ImGui/CEImGui.h"
#include "CatEngine/Editor/PanelManager.h"
#include "CatEngine/Project/Project.h"
#include "CatEngine/Renderer/Camera.h"
#include "CatEngine/Renderer/RenderCommand.h"
#include "CatEngine/Renderer/Renderer2D.h"
#include "CatEngine/Renderer/Renderer3D.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <yaml-cpp/yaml.h>

namespace CatEngine {

static int s_ShownFrame = -10; // the last frame its window was showing


namespace {
constexpr const char *kPanelID = "MeshEditorPanel";
constexpr const char *kWindowName = "###MeshEditor";
constexpr size_t kMaxWireframeEdges = 400000; // more than this is a blur anyway
constexpr size_t kMaxUndo = 64;
constexpr size_t kOcclusionFaceLimit = 20000; // bigger meshes pick without the visibility test
const glm::vec4 kSelected(1.0f, 0.55f, 0.12f, 1.0f);
const glm::vec4 kUnselected(0.04f, 0.04f, 0.05f, 1.0f);

float DistanceToSegment(const glm::vec2 &p, const glm::vec2 &a, const glm::vec2 &b) {
  const glm::vec2 ab = b - a;
  const float len2 = glm::dot(ab, ab);
  const float t = len2 > 0.0f ? std::clamp(glm::dot(p - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
  return glm::length(p - (a + ab * t));
}

// Möller-Trumbore: the distance along the ray, if it crosses the triangle's front or back.
bool RayTriangle(const glm::vec3 &o, const glm::vec3 &d, const glm::vec3 &a, const glm::vec3 &b, const glm::vec3 &c, float &t) {
  const glm::vec3 e1 = b - a, e2 = c - a;
  const glm::vec3 p = glm::cross(d, e2);
  const float det = glm::dot(e1, p);
  if (std::abs(det) < 1e-12f)
    return false;
  const float inv = 1.0f / det;
  const glm::vec3 s = o - a;
  const float u = glm::dot(s, p) * inv;
  if (u < 0.0f || u > 1.0f)
    return false;
  const glm::vec3 q = glm::cross(s, e1);
  const float v = glm::dot(d, q) * inv;
  if (v < 0.0f || u + v > 1.0f)
    return false;
  t = glm::dot(e2, q) * inv;
  return t > 0.0f;
}
} // namespace

// ---- Opening / state ---------------------------------------------------------------------------

void MeshEditorPanel::Open(AssetHandle mesh) {
  CE_PROFILE_FUNCTION();
  auto panel = PanelManager::Get().GetPanel<MeshEditorPanel>(kPanelID);
  if (!panel)
    return;
  panel->SwitchTo(mesh);
  PanelData &data = PanelManager::Get().GetPanelData(kPanelID);
  if (!data.IsOpen)
    panel->m_DockToViewport = true;
  panel->m_FocusPending = true;
  data.IsOpen = true;
}

bool MeshEditorPanel::IsShowing() { return s_ShownFrame >= ImGui::GetFrameCount() - 1; }

bool MeshEditorPanel::IsFocused() {
  ImGuiContext *ctx = ImGui::GetCurrentContext();
  if (!ctx || !ctx->NavWindow)
    return false;
  ImGuiWindow *window = ImGui::FindWindowByName(kWindowName);
  return window && window->WasActive && ctx->NavWindow->RootWindow == window->RootWindow;
}

void MeshEditorPanel::SaveState(YAML::Emitter &out) const {
  CE_PROFILE_FUNCTION();
  out << YAML::Key << "Mesh" << YAML::Value << m_Mesh;
  out << YAML::Key << "Target" << YAML::Value << m_Target;
  out << YAML::Key << "Distance" << YAML::Value << m_Distance;
  out << YAML::Key << "Yaw" << YAML::Value << m_Yaw;
  out << YAML::Key << "Pitch" << YAML::Value << m_Pitch;
  out << YAML::Key << "Shading" << YAML::Value << (int)m_Shading;
  out << YAML::Key << "Wireframe" << YAML::Value << m_Wireframe;
  out << YAML::Key << "Grid" << YAML::Value << m_Grid;
  out << YAML::Key << "Bounds" << YAML::Value << m_Bounds;
  out << YAML::Key << "Element" << YAML::Value << (int)m_Element;
}

void MeshEditorPanel::LoadState(const YAML::Node &state) {
  CE_PROFILE_FUNCTION();
  m_Mesh = state["Mesh"].as<AssetHandle>(AssetHandle(0)); // (checked as it's drawn)
  m_Target = state["Target"].as<glm::vec3>(glm::vec3(0.0f));
  m_Distance = std::max(state["Distance"].as<float>(3.0f), 0.001f);
  m_Yaw = state["Yaw"].as<float>(0.7f);
  m_Pitch = state["Pitch"].as<float>(0.45f);
  m_Shading = (Shading)std::clamp(state["Shading"].as<int>(0), 0, 1);
  m_Wireframe = state["Wireframe"].as<bool>(false);
  m_Grid = state["Grid"].as<bool>(true);
  m_Bounds = state["Bounds"].as<bool>(false);
  m_Element = (MeshOps::ElementMode)std::clamp(state["Element"].as<int>(0), 0, 2);
  m_FramePending = !state["Target"]; // (a saved view is kept)
}

glm::vec3 MeshEditorPanel::EyePosition() const {
  return m_Target + m_Distance * glm::vec3(std::cos(m_Pitch) * std::sin(m_Yaw), std::sin(m_Pitch),
                                           std::cos(m_Pitch) * std::cos(m_Yaw));
}

void MeshEditorPanel::Frame(const Ref<Mesh> &mesh) {
  const glm::vec3 lo = mesh->GetBoundsMin(), hi = mesh->GetBoundsMax();
  m_Target = (lo + hi) * 0.5f;
  const float radius = std::max(glm::length(hi - lo) * 0.5f, 0.01f);
  m_Distance = radius / std::sin(glm::radians(kFov * 0.5f));
}

// ---- Editing -----------------------------------------------------------------------------------

void MeshEditorPanel::SwitchTo(AssetHandle mesh) {
  if (mesh == m_Mesh)
    return;
  if (m_Unsaved || (m_Painter.IsModified() && m_PainterFor == m_Mesh)) {
    m_PendingSwitch = mesh; // DrawUnsavedPopup asks
    return;
  }
  DiscardEdits();
  m_Mesh = mesh;
  m_FramePending = true;
}

bool MeshEditorPanel::IsCatMesh() const {
  if (!m_Mesh || MeshLibrary::IsPrimitive(m_Mesh) || !AssetManager::IsAssetHandleValid(m_Mesh))
    return false;
  const auto &meta = Project::GetActive()->GetEditorAssetManager()->GetMetaData(m_Mesh);
  return meta.SourceFilePath.extension() == ".catmesh";
}

bool MeshEditorPanel::BeginEdit() {
  CE_PROFILE_FUNCTION();
  if (m_Painting) {
    m_Painter.EndStroke();
    m_Painting = false;
  }
  if (!LoadEditable())
    return false;
  m_Mode = Mode::Edit;
  return true;
}

bool MeshEditorPanel::LoadEditable() {
  CE_PROFILE_FUNCTION();
  if (m_EditingFor != m_Mesh) {
    Ref<Mesh> mesh = MeshLibrary::Get(m_Mesh);
    if (!mesh)
      return false;
    // A .catmesh keeps its polygons exactly; anything else is rebuilt from its triangles.
    PolyMesh poly;
    bool loaded = false;
    if (IsCatMesh()) {
      const auto &meta = Project::GetActive()->GetEditorAssetManager()->GetMetaData(m_Mesh);
      loaded = PolyMesh::Load(Project::GetAssetDirectory() / meta.SourceFilePath, poly);
    }
    if (!loaded)
      poly = PolyMesh::FromMesh(*mesh);
    m_Poly = std::move(poly);
    m_Selection.assign(m_Poly.Positions.size(), false);
    m_UndoStack.clear();
    m_RedoStack.clear();
    m_EditingFor = m_Mesh;
    if (!m_EditPreview)
      m_EditPreview = CreateRef<Mesh>();
    OnMeshChanged();
    m_Unsaved = false;
  }
  return true;
}

void MeshEditorPanel::EndEdit() {
  if (m_Tool != Tool::None)
    EndTool(true);
  m_Mode = Mode::Object;
}

void MeshEditorPanel::DiscardEdits() {
  CE_PROFILE_FUNCTION();
  if (m_Tool != Tool::None)
    EndTool(false);
  // A .catmesh shown live in the scene goes back to what's on disk.
  if (m_Unsaved && IsCatMesh())
    Project::GetActive()->GetEditorAssetManager()->Reimport(m_Mesh);
  m_EditingFor = 0;
  m_Poly = {};
  m_Selection.clear();
  m_UndoStack.clear();
  m_RedoStack.clear();
  m_Unsaved = false;
  m_Mode = Mode::Object;
}

bool MeshEditorPanel::Save() {
  CE_PROFILE_FUNCTION();
  if (m_EditingFor != m_Mesh)
    return false;
  auto am = Project::GetActive()->GetEditorAssetManager();
  if (IsCatMesh()) {
    const std::filesystem::path path = Project::GetAssetDirectory() / am->GetMetaData(m_Mesh).SourceFilePath;
    if (!m_Poly.Save(path)) {
      CE_API_ERROR("Couldn't save '{}'", path.generic_string());
      return false;
    }
    m_Unsaved = false;
    return true;
  }
  // A model file or a primitive: a new .catmesh, beside the model (or in Assets/Meshes).
  std::filesystem::path dir;
  std::string name;
  if (MeshLibrary::IsPrimitive(m_Mesh)) {
    dir = std::filesystem::absolute(Project::GetAssetDirectory() / "Meshes");
    name = MeshLibrary::GetPrimitiveName(MeshLibrary::GetPrimitive(m_Mesh));
  } else {
    const auto &meta = am->GetMetaData(m_Mesh);
    dir = std::filesystem::absolute(Project::GetAssetDirectory() / meta.SourceFilePath).parent_path();
    name = meta.AssetName + "_Edited";
  }
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  std::filesystem::path path = dir / (name + ".catmesh");
  for (int i = 1; std::filesystem::exists(path, ec); ++i)
    path = dir / (name + "_" + std::to_string(i) + ".catmesh");
  if (!m_Poly.Save(path)) {
    CE_API_ERROR("Couldn't save '{}'", path.generic_string());
    return false;
  }
  const AssetHandle handle = am->ImportNewAsset(path);
  if (!handle)
    return false;
  CE_API_INFO("Saved the edited mesh as '{}'", path.filename().string());
  // Carry on editing the new asset (same polygons, so nothing is reloaded).
  m_Mesh = handle;
  m_EditingFor = handle;
  m_Unsaved = false;
  return true;
}

void MeshEditorPanel::PushUndo() {
  m_UndoStack.push_back({m_Poly, m_Selection});
  if (m_UndoStack.size() > kMaxUndo)
    m_UndoStack.erase(m_UndoStack.begin());
  m_RedoStack.clear();
}

void MeshEditorPanel::Undo(bool redo) {
  auto &from = redo ? m_RedoStack : m_UndoStack;
  auto &to = redo ? m_UndoStack : m_RedoStack;
  if (from.empty())
    return;
  to.push_back({m_Poly, m_Selection});
  m_Poly = std::move(from.back().Mesh);
  m_Selection = std::move(from.back().Selection);
  from.pop_back();
  OnMeshChanged();
}

void MeshEditorPanel::OnMeshChanged() {
  CE_PROFILE_FUNCTION();
  ++m_Version;
  m_Unsaved = true;
  m_Selection.resize(m_Poly.Positions.size(), false);
  std::vector<MeshVertex> vertices;
  std::vector<uint32_t> indices;
  std::vector<SubMesh> submeshes;
  m_Poly.Build(vertices, indices, submeshes);
  // A .catmesh is the asset itself: everything using it sees the edit.
  if (IsCatMesh())
    if (Ref<Mesh> asset = MeshLibrary::Get(m_Mesh))
      asset->Assign(vertices, indices, submeshes, m_Poly.Materials);
  m_EditPreview->Assign(std::move(vertices), std::move(indices), std::move(submeshes), m_Poly.Materials);
  m_Highlight.reset(); // rebuilt when drawn
}

// ---- Picking -----------------------------------------------------------------------------------

bool MeshEditorPanel::Project(const glm::vec3 &p, glm::vec2 &screen) const {
  const glm::vec4 clip = m_Projection * m_View * glm::vec4(p, 1.0f);
  if (clip.w <= 1e-6f)
    return false;
  const glm::vec3 ndc = glm::vec3(clip) / clip.w;
  screen = m_ViewMin + glm::vec2((ndc.x * 0.5f + 0.5f) * m_ViewSize.x, (0.5f - ndc.y * 0.5f) * m_ViewSize.y);
  return true;
}

void MeshEditorPanel::MouseRay(const glm::vec2 &mouse, glm::vec3 &origin, glm::vec3 &direction) const {
  const glm::vec2 ndc((mouse.x - m_ViewMin.x) / m_ViewSize.x * 2.0f - 1.0f, 1.0f - (mouse.y - m_ViewMin.y) / m_ViewSize.y * 2.0f);
  const glm::mat4 inverse = glm::inverse(m_Projection * m_View);
  glm::vec4 a = inverse * glm::vec4(ndc, -1.0f, 1.0f), b = inverse * glm::vec4(ndc, 1.0f, 1.0f);
  a /= a.w;
  b /= b.w;
  origin = glm::vec3(a);
  direction = glm::normalize(glm::vec3(b - a));
}

bool MeshEditorPanel::RayHitFace(const glm::vec3 &origin, const glm::vec3 &direction, uint32_t &face, float &nearest) const {
  bool hit = false;
  nearest = std::numeric_limits<float>::max();
  for (uint32_t f = 0; f < m_Poly.Faces.size(); ++f) {
    const auto &c = m_Poly.Faces[f].Corners;
    for (size_t i = 1; i + 1 < c.size(); ++i) {
      float t;
      if (RayTriangle(origin, direction, m_Poly.Positions[c[0].Vertex], m_Poly.Positions[c[i].Vertex],
                      m_Poly.Positions[c[i + 1].Vertex], t) &&
          t < nearest) {
        nearest = t;
        face = f;
        hit = true;
      }
    }
  }
  return hit;
}

bool MeshEditorPanel::IsVisible(const glm::vec3 &p) const {
  if (m_Poly.Faces.size() > kOcclusionFaceLimit)
    return true;
  const glm::vec3 eye = EyePosition();
  const glm::vec3 toPoint = p - eye;
  const float distance = glm::length(toPoint);
  if (distance < 1e-6f)
    return true;
  uint32_t face;
  float t;
  // Hidden if a face is crossed before reaching it (its own faces meet the ray right at it).
  return !RayHitFace(eye, toPoint / distance, face, t) || t > distance * (1.0f - 1e-3f);
}

std::vector<uint32_t> MeshEditorPanel::PickAt(const glm::vec2 &mouse) const {
  CE_PROFILE_FUNCTION();
  using E = MeshOps::ElementMode;
  if (m_Element == E::Face) {
    glm::vec3 origin, direction;
    MouseRay(mouse, origin, direction);
    uint32_t face;
    float t;
    if (!RayHitFace(origin, direction, face, t))
      return {};
    std::vector<uint32_t> out;
    for (const PolyCorner &c : m_Poly.Faces[face].Corners)
      out.push_back(c.Vertex);
    return out;
  }
  if (m_Element == E::Vertex) {
    // The nearest visible vertex within reach of the cursor.
    std::vector<std::pair<float, uint32_t>> near;
    for (uint32_t v = 0; v < m_Poly.Positions.size(); ++v) {
      glm::vec2 s;
      if (Project(m_Poly.Positions[v], s))
        if (const float d = glm::length(s - mouse); d < 12.0f)
          near.push_back({d, v});
    }
    std::sort(near.begin(), near.end());
    for (const auto &[d, v] : near)
      if (IsVisible(m_Poly.Positions[v]))
        return {v};
    return {};
  }
  // Edges: the nearest visible one (by its middle) within reach.
  std::vector<std::pair<float, std::pair<uint32_t, uint32_t>>> near;
  for (const auto &[a, b] : MeshOps::Edges(m_Poly)) {
    glm::vec2 sa, sb;
    if (Project(m_Poly.Positions[a], sa) && Project(m_Poly.Positions[b], sb))
      if (const float d = DistanceToSegment(mouse, sa, sb); d < 8.0f)
        near.push_back({d, {a, b}});
  }
  std::sort(near.begin(), near.end());
  for (const auto &[d, edge] : near)
    if (IsVisible((m_Poly.Positions[edge.first] + m_Poly.Positions[edge.second]) * 0.5f))
      return {edge.first, edge.second};
  return {};
}

void MeshEditorPanel::ClickSelect(const glm::vec2 &mouse, bool extend) {
  const std::vector<uint32_t> picked = PickAt(mouse);
  const MeshOps::Selection before = m_Selection;
  if (!extend)
    m_Selection.assign(m_Poly.Positions.size(), false);
  // Shift on something already selected takes it out again.
  const bool allSelected = extend && !picked.empty() &&
                           std::all_of(picked.begin(), picked.end(), [&](uint32_t v) { return before[v]; });
  for (uint32_t v : picked)
    m_Selection[v] = !allSelected;
  m_Highlight.reset();
}

void MeshEditorPanel::BoxSelect(const glm::vec2 &a, const glm::vec2 &b, bool extend) {
  CE_PROFILE_FUNCTION();
  const glm::vec2 lo = glm::min(a, b), hi = glm::max(a, b);
  auto inside = [&](const glm::vec3 &p) {
    glm::vec2 s;
    return Project(p, s) && s.x >= lo.x && s.x <= hi.x && s.y >= lo.y && s.y <= hi.y && IsVisible(p);
  };
  if (!extend)
    m_Selection.assign(m_Poly.Positions.size(), false);
  if (m_Element == MeshOps::ElementMode::Face) {
    for (const PolyFace &face : m_Poly.Faces)
      if (inside(m_Poly.FaceCenter(face)))
        for (const PolyCorner &c : face.Corners)
          m_Selection[c.Vertex] = true;
  } else {
    for (uint32_t v = 0; v < m_Poly.Positions.size(); ++v)
      if (inside(m_Poly.Positions[v]))
        m_Selection[v] = true;
  }
  m_Highlight.reset();
}

// ---- Transform tools ---------------------------------------------------------------------------

glm::vec3 MeshEditorPanel::AxisVector(int axis) const {
  switch (axis) {
  case 1: return {1.0f, 0.0f, 0.0f};
  case 2: return {0.0f, 1.0f, 0.0f};
  case 3: return {0.0f, 0.0f, 1.0f};
  case 4: return m_ToolNormal;
  default: return glm::vec3(0.0f);
  }
}

void MeshEditorPanel::BeginTool(Tool tool, const glm::vec2 &mouse, int axis) {
  if (MeshOps::CountSelected(m_Selection) == 0) {
    m_ToolBefore.reset();
    return;
  }
  if (!m_ToolBefore) // (an extrude or inset set it already: the state before the operation)
    m_ToolBefore = Snapshot{m_Poly, m_Selection};
  m_Tool = tool;
  m_Axis = axis;
  m_ToolBase = m_Poly;
  m_Pivot = MeshOps::SelectionCenter(m_Poly, m_Selection);
  m_ToolStartMouse = mouse;
}

void MeshEditorPanel::UpdateTool(const glm::vec2 &mouse) {
  CE_PROFILE_FUNCTION();
  glm::vec2 pivotScreen;
  if (!Project(m_Pivot, pivotScreen))
    pivotScreen = m_ViewMin + m_ViewSize * 0.5f;
  const glm::vec3 eye = EyePosition();

  if (m_Tool == Tool::Inset) {
    // Toward the faces' centre insets further.
    const float start = std::max(glm::length(m_ToolStartMouse - pivotScreen), 1.0f);
    const float amount = std::clamp(1.0f - glm::length(mouse - pivotScreen) / start, 0.0f, 0.99f);
    m_Poly = m_ToolBefore->Mesh;
    m_Selection = m_ToolBefore->Selection;
    MeshOps::InsetFaces(m_Poly, m_Selection, amount);
    OnMeshChanged();
    return;
  }

  const glm::vec3 axis = AxisVector(m_Axis);
  for (uint32_t v = 0; v < m_Poly.Positions.size() && v < m_Selection.size(); ++v) {
    if (!m_Selection[v])
      continue;
    const glm::vec3 base = m_ToolBase.Positions[v];
    glm::vec3 result = base;
    if (m_Tool == Tool::Grab) {
      const glm::vec2 delta = mouse - m_ToolStartMouse;
      glm::vec3 move(0.0f);
      if (m_Axis) {
        // Along the axis by as much as the mouse moved along its on-screen direction.
        glm::vec2 a, b;
        if (Project(m_Pivot, a) && Project(m_Pivot + axis, b)) {
          const glm::vec2 dir = b - a;
          const float len2 = glm::dot(dir, dir);
          if (len2 > 1e-6f)
            move = axis * (glm::dot(delta, dir) / len2);
        }
      } else {
        // In the view's plane, keeping the selection under the cursor.
        const glm::vec3 forward = glm::normalize(m_Target - eye);
        const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f)));
        const glm::vec3 up = glm::cross(right, forward);
        const float depth = std::max(glm::dot(m_Pivot - eye, forward), 1e-4f);
        const float unitsPerPixel = 2.0f * depth * std::tan(glm::radians(kFov * 0.5f)) / m_ViewSize.y;
        move = (right * delta.x - up * delta.y) * unitsPerPixel;
      }
      result = base + move;
    } else if (m_Tool == Tool::Rotate) {
      const float a0 = std::atan2(-(m_ToolStartMouse.y - pivotScreen.y), m_ToolStartMouse.x - pivotScreen.x);
      const float a1 = std::atan2(-(mouse.y - pivotScreen.y), mouse.x - pivotScreen.x);
      float angle = a1 - a0;
      const glm::vec3 toViewer = glm::normalize(eye - m_Pivot);
      glm::vec3 around = toViewer;
      if (m_Axis) {
        around = axis;
        if (glm::dot(axis, toViewer) < 0.0f)
          angle = -angle; // (so it turns the way the mouse does on screen)
      }
      result = m_Pivot + glm::angleAxis(angle, glm::normalize(around)) * (base - m_Pivot);
    } else if (m_Tool == Tool::Scale) {
      const float factor = glm::length(mouse - pivotScreen) / std::max(glm::length(m_ToolStartMouse - pivotScreen), 1.0f);
      if (m_Axis)
        result = base + axis * (glm::dot(base - m_Pivot, axis) * (factor - 1.0f));
      else
        result = m_Pivot + (base - m_Pivot) * factor;
    }
    m_Poly.Positions[v] = result;
  }
  OnMeshChanged();
}

void MeshEditorPanel::EndTool(bool confirm) {
  if (m_Tool == Tool::None)
    return;
  if (m_ToolBefore) {
    if (confirm) {
      m_UndoStack.push_back(std::move(*m_ToolBefore));
      if (m_UndoStack.size() > kMaxUndo)
        m_UndoStack.erase(m_UndoStack.begin());
      m_RedoStack.clear();
    } else {
      m_Poly = std::move(m_ToolBefore->Mesh);
      m_Selection = std::move(m_ToolBefore->Selection);
      OnMeshChanged();
    }
  }
  m_ToolBefore.reset();
  m_Tool = Tool::None;
}

// ---- Input -------------------------------------------------------------------------------------

void MeshEditorPanel::StartExtrude(const glm::vec2 &mouse) {
  Snapshot before{m_Poly, m_Selection};
  glm::vec3 normal;
  if (MeshOps::ExtrudeFaces(m_Poly, m_Selection, normal)) {
    m_ToolBefore = std::move(before);
    m_ToolNormal = normal;
    OnMeshChanged();
    BeginTool(Tool::Grab, mouse, /*along the normal*/ 4);
  }
}

void MeshEditorPanel::StartInset(const glm::vec2 &mouse) {
  if (MeshOps::SelectedFaces(m_Poly, m_Selection).empty())
    return;
  m_ToolBefore = Snapshot{m_Poly, m_Selection};
  BeginTool(Tool::Inset, mouse);
}

void MeshEditorPanel::FrameSelection() {
  // The selected vertices (in edit or paint mode), else the whole mesh.
  const bool editable = m_Mode != Mode::Object && m_EditingFor == m_Mesh;
  if (editable && MeshOps::CountSelected(m_Selection) > 0) {
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
    for (size_t v = 0; v < m_Poly.Positions.size(); ++v)
      if (m_Selection[v]) {
        lo = glm::min(lo, m_Poly.Positions[v]);
        hi = glm::max(hi, m_Poly.Positions[v]);
      }
    m_Target = (lo + hi) * 0.5f;
    // (a single vertex still gets some room: a twentieth of the mesh)
    const Ref<Mesh> mesh = m_EditPreview ? m_EditPreview : MeshLibrary::Get(m_Mesh);
    const float meshSize = mesh ? glm::length(mesh->GetBoundsMax() - mesh->GetBoundsMin()) : 1.0f;
    const float radius = std::max(glm::length(hi - lo) * 0.5f, meshSize * 0.05f + 1e-4f);
    m_Distance = radius / std::sin(glm::radians(kFov * 0.5f));
    return;
  }
  m_FramePending = true;
}

void MeshEditorPanel::HandleEditKeys(const glm::vec2 &mouse) {
  ImGuiIO &io = ImGui::GetIO();
  if (io.WantTextInput)
    return;
  const bool ctrl = io.KeyCtrl, shift = io.KeyShift, alt = io.KeyAlt;
  auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };

  if (HandleCutKeys(mouse))
    return;
  if (m_Tool != Tool::None) {
    // Axis locks (the same key again frees it).
    const int axisKey = pressed(ImGuiKey_X) ? 1 : pressed(ImGuiKey_Y) ? 2 : pressed(ImGuiKey_Z) ? 3 : 0;
    if (axisKey && m_Tool != Tool::Inset) {
      m_Axis = m_Axis == axisKey ? 0 : axisKey;
      UpdateTool(mouse);
    }
    if (pressed(ImGuiKey_Enter) || pressed(ImGuiKey_KeypadEnter))
      EndTool(true);
    else if (pressed(ImGuiKey_Escape))
      EndTool(false);
    return;
  }

  if (ctrl && pressed(ImGuiKey_Z))
    Undo(shift);
  else if (ctrl && pressed(ImGuiKey_Y))
    Undo(true);
  else if (ctrl && pressed(ImGuiKey_S))
    Save();
  else if (ctrl && pressed(ImGuiKey_R))
    StartCutTool(CutTool::LoopCut, mouse);
  else if (ctrl && pressed(ImGuiKey_B))
    StartCutTool(CutTool::Bevel, mouse);
  else if (ctrl)
    return;
  else if (pressed(ImGuiKey_1))
    m_Element = MeshOps::ElementMode::Vertex;
  else if (pressed(ImGuiKey_2))
    m_Element = MeshOps::ElementMode::Edge;
  else if (pressed(ImGuiKey_3))
    m_Element = MeshOps::ElementMode::Face;
  else if (pressed(ImGuiKey_A)) {
    m_Selection.assign(m_Poly.Positions.size(), !alt);
    m_Highlight.reset();
  } else if (pressed(ImGuiKey_G))
    BeginTool(Tool::Grab, mouse);
  else if (pressed(ImGuiKey_R))
    BeginTool(Tool::Rotate, mouse);
  else if (pressed(ImGuiKey_S))
    BeginTool(Tool::Scale, mouse);
  else if (pressed(ImGuiKey_E))
    StartExtrude(mouse);
  else if (pressed(ImGuiKey_I))
    StartInset(mouse);
  else if (pressed(ImGuiKey_K))
    StartCutTool(CutTool::Knife, mouse);
  else if (pressed(ImGuiKey_W)) {
    m_ActiveTool = ActiveTool::Select; // (Blender's W: back to the select tool)
  } else if (pressed(ImGuiKey_X) || pressed(ImGuiKey_Delete)) {
    if (MeshOps::CountSelected(m_Selection)) {
      PushUndo();
      MeshOps::DeleteSelected(m_Poly, m_Selection, m_Element);
      OnMeshChanged();
    }
  } else if (pressed(ImGuiKey_M)) {
    Snapshot before{m_Poly, m_Selection};
    if (MeshOps::MergeAtCenter(m_Poly, m_Selection)) {
      m_UndoStack.push_back(std::move(before));
      m_RedoStack.clear();
      OnMeshChanged();
    }
  }
}

void MeshEditorPanel::HandleEditInput(bool hovered, const glm::vec2 &mouse) {
  ImGuiIO &io = ImGui::GetIO();
  if (HandleCutInput(hovered, mouse))
    return;
  if (m_Tool != Tool::None) {
    UpdateTool(mouse);
    // From the tool strip: ends when the drag does. From a key: a click confirms.
    if (m_ToolFromDrag ? !ImGui::IsMouseDown(ImGuiMouseButton_Left) : ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      EndTool(true);
      m_ToolFromDrag = false;
    } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
      EndTool(false);
      m_ToolFromDrag = false;
    }
    return;
  }
  // A click picks. A drag draws a selection box, or (a tool from the strip, with something
  // selected) moves, rotates, scales, extrudes or insets it. Alt+drag orbits instead.
  if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt) {
    m_Pressed = true;
    m_BoxSelecting = false;
    m_PressPosition = mouse;
  }
  if (m_Pressed) {
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      if (!m_BoxSelecting && glm::length(mouse - m_PressPosition) > 4.0f) {
        if (m_ActiveTool != ActiveTool::Select && MeshOps::CountSelected(m_Selection) > 0) {
          m_Pressed = false;
          m_ToolFromDrag = true;
          switch (m_ActiveTool) {
          case ActiveTool::Move: BeginTool(Tool::Grab, m_PressPosition); break;
          case ActiveTool::Rotate: BeginTool(Tool::Rotate, m_PressPosition); break;
          case ActiveTool::Scale: BeginTool(Tool::Scale, m_PressPosition); break;
          case ActiveTool::Extrude: StartExtrude(m_PressPosition); break;
          case ActiveTool::Inset: StartInset(m_PressPosition); break;
          default: break;
          }
          if (m_Tool == Tool::None)
            m_ToolFromDrag = false;
          else
            UpdateTool(mouse);
          return;
        }
        m_BoxSelecting = true;
      }
    } else {
      if (m_BoxSelecting)
        BoxSelect(m_PressPosition, mouse, io.KeyShift);
      else
        ClickSelect(mouse, io.KeyShift);
      m_Pressed = m_BoxSelecting = false;
    }
  }
}

void MeshEditorPanel::DrawToolStrip(const glm::vec2 &viewMin) {
  // Blender's toolbar: down the left of the view.
  struct Entry {
    ActiveTool Tool;
    const char *Label;
    const char *Tip;
  };
  static const Entry entries[] = {
      {ActiveTool::Select, "Select", "Click or drag a box to select (W)"},
      {ActiveTool::Move, "Move", "Drag to move the selection (or press G)"},
      {ActiveTool::Rotate, "Rotate", "Drag to rotate the selection (or press R)"},
      {ActiveTool::Scale, "Scale", "Drag to scale the selection (or press S)"},
      {ActiveTool::Extrude, "Extrude", "Drag to extrude the selected faces along their normal (or press E)"},
      {ActiveTool::Inset, "Inset", "Drag toward the faces to inset them (or press I)"},
  };
  // The cut tools run as soon as they're picked (as their keys do).
  struct CutEntry {
    CutTool Tool;
    const char *Label;
    const char *Tip;
  };
  static const CutEntry cuts[] = {
      {CutTool::LoopCut, "Loop Cut", "Hover an edge, click, then slide the new loop (Ctrl+R)"},
      {CutTool::Bevel, "Bevel", "Bevel the selected edges; the mouse sets the width (Ctrl+B)"},
      {CutTool::Knife, "Knife", "Click points across the faces, Enter cuts (K)"},
  };
  ImGui::SetCursorScreenPos(ImVec2(viewMin.x + 6.0f, viewMin.y + 6.0f));
  ImGui::BeginGroup();
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f, 2.0f));
  for (const Entry &e : entries) {
    const bool active = m_ActiveTool == e.Tool;
    ImGui::PushStyleColor(ImGuiCol_Button, active ? EditorTheme::Selection : ImVec4(0.12f, 0.12f, 0.14f, 0.85f));
    if (ImGui::Button(e.Label, ImVec2(64.0f, 0.0f)))
      m_ActiveTool = e.Tool;
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
      ImGui::SetTooltip("%s", e.Tip);
  }
  ImGui::Dummy(ImVec2(0.0f, 4.0f));
  for (const CutEntry &e : cuts) {
    const bool active = (e.Tool == CutTool::LoopCut && m_Tool == Tool::LoopCut) || (e.Tool == CutTool::Bevel && m_Tool == Tool::Bevel) ||
                        (e.Tool == CutTool::Knife && m_Tool == Tool::Knife);
    ImGui::PushStyleColor(ImGuiCol_Button, active ? EditorTheme::Selection : ImVec4(0.12f, 0.12f, 0.14f, 0.85f));
    if (ImGui::Button(e.Label, ImVec2(64.0f, 0.0f)) && m_Tool == Tool::None)
      StartCutTool(e.Tool, ImGui::GetIO().MousePos.x > 0 ? glm::vec2(ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y) : glm::vec2(0.0f));
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
      ImGui::SetTooltip("%s", e.Tip);
  }
  ImGui::PopStyleVar();
  ImGui::EndGroup();
}

void MeshEditorPanel::DrawItemPanel() {
  // The selection's centre, editable: typing moves it (Blender's N panel, Item tab).
  const size_t count = MeshOps::CountSelected(m_Selection);
  ImGui::SeparatorText("Item");
  if (!count) {
    ImGui::TextDisabled("Nothing selected");
    return;
  }
  glm::vec3 median = MeshOps::SelectionCenter(m_Poly, m_Selection);
  const glm::vec3 before = median;
  ImGui::TextDisabled(count == 1 ? "Vertex" : "Median");
  ImGui::SetNextItemWidth(-FLT_MIN);
  const bool changed = ImGui::DragFloat3("##Median", &median.x, 0.01f, 0.0f, 0.0f, "%.3f");
  if (ImGui::IsItemActivated())
    PushUndo();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Drag or type a position to move the selection there");
  if (changed) {
    const glm::vec3 delta = median - before;
    for (size_t v = 0; v < m_Poly.Positions.size(); ++v)
      if (m_Selection[v])
        m_Poly.Positions[v] += delta;
    OnMeshChanged();
  }
}

bool MeshEditorPanel::Export(bool gltf) {
  CE_PROFILE_FUNCTION();
  if (!LoadEditable())
    return false;
  const char *extension = gltf ? ".glb" : ".obj";
  std::string chosen = gltf ? FileDialog::SaveFile({{"glTF Binary", "glb"}}) : FileDialog::SaveFile({{"Wavefront OBJ", "obj"}});
  if (chosen.empty())
    return false;
  std::filesystem::path path = chosen;
  if (path.extension() != extension)
    path += extension;
  // The painted textures (if there are any) go along as the first material's.
  std::filesystem::path dir;
  std::string base;
  PaintPaths(dir, base);
  std::error_code ec;
  auto painted = [&](const char *suffix) {
    const std::filesystem::path file = dir / (base + suffix);
    return std::filesystem::exists(file, ec) ? file : std::filesystem::path();
  };
  std::string error;
  bool written;
  if (gltf) {
    std::vector<MeshExport::MaterialImages> images(m_Poly.Materials.size());
    if (!images.empty())
      images[0] = {painted("_BaseColor.png"), painted("_MetallicRoughness.png"), painted("_Normal.png")};
    written = MeshExport::WriteGLB(m_Poly, path, images, error);
  } else {
    std::vector<std::filesystem::path> textures(m_Poly.Materials.size());
    if (!textures.empty())
      textures[0] = painted("_BaseColor.png");
    written = MeshExport::WriteOBJ(m_Poly, path, textures, error);
  }
  if (!written) {
    CE_API_ERROR("Couldn't export '{}': {}", path.string(), error);
    return false;
  }
  CE_API_INFO("Exported '{}'{}: {} faces", path.filename().string(), gltf ? "" : " (and its .mtl)", m_Poly.Faces.size());
  return true;
}

// ---- Drawing -----------------------------------------------------------------------------------

void MeshEditorPanel::OnImGuiRender(bool &isOpen) {
  CE_PROFILE_FUNCTION();
  ImGui::SetNextWindowSize(ImVec2(900.0f, 600.0f), ImGuiCond_FirstUseEver);
  if (m_DockToViewport) {
    if (ImGuiWindow *viewport = ImGui::FindWindowByName("Viewport"); viewport && viewport->DockId)
      ImGui::SetNextWindowDockID(viewport->DockId, ImGuiCond_Always);
    m_DockToViewport = false;
  }
  const bool focus = m_FocusPending;
  if (focus)
    ImGui::SetNextWindowFocus();
  std::string title = "Mesh Editor";
  if (MeshLibrary::Get(m_Mesh)) {
    title += " - ";
    title += MeshLibrary::IsPrimitive(m_Mesh) ? MeshLibrary::GetPrimitiveName(MeshLibrary::GetPrimitive(m_Mesh))
                                              : Project::GetActive()->GetEditorAssetManager()->GetMetaData(m_Mesh).AssetName;
    if (m_Unsaved)
      title += " *";
  }
  title += kWindowName;
  ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
  if (m_Unsaved)
    flags |= ImGuiWindowFlags_UnsavedDocument;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 4.0f));
  const bool visible = ImGui::Begin(title.c_str(), &isOpen, flags);
  ImGui::PopStyleVar();
  if (visible)
    s_ShownFrame = ImGui::GetFrameCount();
  if (focus) {
    ImGuiWindow *window = ImGui::GetCurrentWindow();
    if (window->DockNode && window->DockNode->TabBar)
      window->DockNode->TabBar->NextSelectedTabId = window->TabId;
    m_FocusPending = false;
  }
  DrawUnsavedPopup();
  if (!visible) {
    ImGui::End();
    return;
  }

  DrawToolbar();
  Ref<Mesh> mesh = MeshLibrary::Get(m_Mesh);
  if (!mesh) {
    ImGui::Spacing();
    ImGui::TextDisabled("No mesh open.");
    ImGui::TextDisabled("Select a mesh in the Assets panel and press Edit in the Inspector, or pick one above.");
    ImGui::End();
    return;
  }
  // Edits (unsaved, or of a model / primitive) are what's shown.
  const Ref<Mesh> shown = m_EditingFor == m_Mesh && m_EditPreview ? m_EditPreview : mesh;
  if (m_FramePending) {
    Frame(shown);
    m_FramePending = false;
  }

  const float sidebarW = 250.0f;
  if (ImGui::BeginChild("##View", ImVec2(-sidebarW - 6.0f, 0.0f), ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    DrawViewport(shown);
  ImGui::EndChild();
  ImGui::SameLine();
  if (ImGui::BeginChild("##Sidebar", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders))
    DrawSidebar(shown);
  ImGui::EndChild();
  ImGui::End();
}

void MeshEditorPanel::DrawUnsavedPopup() {
  constexpr const char *kTitle = "Unsaved Mesh Edits##MeshEditor";
  if (m_PendingSwitch && !ImGui::IsPopupOpen(kTitle))
    ImGui::OpenPopup(kTitle);
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  if (!ImGui::BeginPopupModal(kTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove))
    return;
  ImGui::TextUnformatted(m_Painter.IsModified() && m_PainterFor == m_Mesh ? "This mesh has unsaved edits or painting."
                                                                           : "This mesh has unsaved edits.");
  ImGui::TextDisabled("Save them before opening another?");
  ImGui::Spacing();
  const ImVec2 button(100.0f, 0.0f);
  auto finish = [&](bool proceed) {
    if (proceed && m_PendingSwitch) {
      DiscardEdits();
      m_Mesh = *m_PendingSwitch;
      m_FramePending = true;
    }
    m_PendingSwitch.reset();
    ImGui::CloseCurrentPopup();
  };
  if (ImGui::Button("Save", button))
    finish(m_Painter.IsModified() && m_PainterFor == m_Mesh ? SavePaint() : Save());
  ImGui::SameLine();
  if (ImGui::Button("Discard", button))
  {
    m_Painter.MarkSaved(); // (dropped with the edits)
    m_PainterFor = 0;
    finish(true); // (DiscardEdits reloads a live .catmesh)
  }
  ImGui::SameLine();
  if (ImGui::Button("Cancel", button) || ImGui::IsKeyPressed(ImGuiKey_Escape))
    finish(false);
  ImGui::EndPopup();
}

void MeshEditorPanel::DrawToolbar() {
  CE_PROFILE_FUNCTION();
  auto am = Project::GetActive()->GetEditorAssetManager();
  std::string name = "None";
  if (MeshLibrary::IsPrimitive(m_Mesh))
    name = MeshLibrary::GetPrimitiveName(MeshLibrary::GetPrimitive(m_Mesh));
  else if (m_Mesh && am->IsAssetHandleValid(m_Mesh))
    name = am->GetMetaData(m_Mesh).AssetName;
  ImGui::SetNextItemWidth(190.0f);
  if (ImGui::BeginCombo("##Mesh", name.c_str(), ImGuiComboFlags_HeightLarge)) {
    auto pick = [&](const char *label, AssetHandle h) {
      ImGui::PushID((int)(uint64_t)h);
      if (ImGui::Selectable(label, m_Mesh == h))
        SwitchTo(h);
      ImGui::PopID();
    };
    for (int p = 1; p < (int)MeshPrimitive::Count; ++p)
      pick(MeshLibrary::GetPrimitiveName((MeshPrimitive)p), MeshLibrary::GetPrimitiveHandle((MeshPrimitive)p));
    std::vector<std::pair<std::string, AssetHandle>> meshes;
    for (const auto &[h, meta] : am->GetAssetRegistry())
      if (meta.Type == AssetType::Mesh)
        meshes.emplace_back(meta.AssetName, h);
    std::sort(meshes.begin(), meshes.end());
    if (!meshes.empty())
      ImGui::Separator();
    for (const auto &[meshName, h] : meshes)
      pick(meshName.c_str(), h);
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("The mesh: a primitive or one of the project's");

  // Object | Edit
  ImGui::SameLine(0.0f, 12.0f);
  auto segment = [](const char *label, bool active, const char *tooltip) {
    ImGui::PushStyleColor(ImGuiCol_Button, active ? EditorTheme::Selection : EditorTheme::Button);
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
      ImGui::SetTooltip("%s", tooltip);
    return clicked;
  };
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(1.0f, ImGui::GetStyle().ItemSpacing.y));
  if (segment("Object", m_Mode == Mode::Object, "View it (Tab)") && m_Mode != Mode::Object)
    EndEdit();
  ImGui::SameLine();
  if (segment("Edit", m_Mode == Mode::Edit, "Model it, and map its UVs (Tab)") && m_Mode != Mode::Edit)
    BeginEdit();
  ImGui::SameLine();
  if (segment("Paint", m_Mode == Mode::Paint, "Paint its textures") && m_Mode != Mode::Paint)
    BeginPaint();
  ImGui::PopStyleVar();

  if (m_Mode == Mode::Edit) {
    ImGui::SameLine(0.0f, 12.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(1.0f, ImGui::GetStyle().ItemSpacing.y));
    using E = MeshOps::ElementMode;
    if (segment("Vertex", m_Element == E::Vertex, "Select vertices (1)"))
      m_Element = E::Vertex;
    ImGui::SameLine();
    if (segment("Edge", m_Element == E::Edge, "Select edges (2)"))
      m_Element = E::Edge;
    ImGui::SameLine();
    if (segment("Face", m_Element == E::Face, "Select faces (3)"))
      m_Element = E::Face;
    ImGui::PopStyleVar();
  } else {
    ImGui::SameLine(0.0f, 12.0f);
    int shading = (int)m_Shading;
    ImGui::SetNextItemWidth(100.0f);
    if (ImGui::Combo("##Shading", &shading, "Materials\0Clay\0"))
      m_Shading = (Shading)shading;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
      ImGui::SetTooltip("Materials: as it looks in the scene. Clay: one plain colour, to judge the shape.");
    ImGui::SameLine();
    ImGui::Checkbox("Wireframe", &m_Wireframe);
  }
  ImGui::SameLine();
  ImGui::Checkbox("Grid", &m_Grid);
  ImGui::SameLine();
  ImGui::Checkbox("Bounds", &m_Bounds);

  ImGui::SameLine(0.0f, 12.0f);
  const bool paintUnsaved = m_Mode == Mode::Paint && m_Painter.IsModified();
  ImGui::BeginDisabled(!m_Unsaved && !paintUnsaved);
  if (ImGui::Button("Save"))
    m_Mode == Mode::Paint ? (void)SavePaint() : (void)Save();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip(m_Mode == Mode::Paint ? "Write the painted textures and their material (Ctrl+S)"
                      : !m_Unsaved          ? "No unsaved edits"
                      : IsCatMesh()         ? "Write the .catmesh (Ctrl+S)"
                                            : "Save as a new .catmesh, which this then edits (Ctrl+S)");
  ImGui::SameLine();
  ImGui::BeginDisabled(!m_Unsaved);
  if (ImGui::Button("Revert"))
    DiscardEdits();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("Drop the edits since the last save");
  ImGui::SameLine();
  if (ImGui::Button("Export..."))
    ImGui::OpenPopup("##Export");
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Write the mesh for other programs (Blender, Maya, ZBrush, Godot, Unity...)");
  if (ImGui::BeginPopup("##Export")) {
    if (ImGui::MenuItem("glTF Binary (.glb)"))
      Export(true);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
      ImGui::SetTooltip("One file: the shaded mesh, PBR materials and the painted textures inside it.\n"
                        "The best fit for Blender, game engines and the web");
    if (ImGui::MenuItem("Wavefront OBJ (.obj)"))
      Export(false);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
      ImGui::SetTooltip("An .obj and .mtl every modelling program reads: quads and n-gons kept, UVs, normals,\n"
                        "materials (with the painted base colour, if there is one)");
    ImGui::EndPopup();
  }
}

void MeshEditorPanel::DrawViewport(const Ref<Mesh> &mesh) {
  CE_PROFILE_FUNCTION();
  const bool editing = m_Mode == Mode::Edit && m_EditingFor == m_Mesh;
  const bool painting = m_Mode == Mode::Paint && m_EditingFor == m_Mesh;
  const bool showUV = editing && m_ShowUVEditor;
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float statusH = ImGui::GetTextLineHeightWithSpacing();
  const float viewW = showUV ? std::floor(avail.x * 0.56f) : avail.x;
  const uint32_t width = (uint32_t)std::max(viewW, 16.0f), height = (uint32_t)std::max(avail.y - statusH, 16.0f);
  Render(mesh, width, height);
  const ImVec2 min = ImGui::GetCursorScreenPos();
  ImGui::Image((ImTextureID)(uint64_t)m_Framebuffer->GetColorAttachmentImGuiID(0), ImVec2((float)width, (float)height),
               ImVec2(0, 1), ImVec2(1, 0));
  m_ViewMin = {min.x, min.y};
  m_ViewSize = {(float)width, (float)height};
  // An invisible button over it takes the mouse (so drags stay with the view); the tool strip
  // drawn over it after still gets its clicks.
  ImGui::SetCursorScreenPos(min);
  ImGui::SetNextItemAllowOverlap();
  ImGui::InvisibleButton("##ViewInput", ImVec2((float)width, (float)height),
                         ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
  const bool hovered = ImGui::IsItemHovered();
  const bool active = ImGui::IsItemActive();
  ImGuiIO &io = ImGui::GetIO();
  const glm::vec2 mouse(io.MousePos.x, io.MousePos.y);
  if (editing)
    DrawToolStrip(m_ViewMin);

  // The UV editor beside it.
  if (showUV) {
    ImGui::SetCursorScreenPos(ImVec2(min.x + (float)width + 4.0f, min.y));
    DrawUVEditor({std::max(avail.x - (float)width - 4.0f, 16.0f), (float)height});
  } else {
    m_UVHovered = false;
  }

  // Keys: while the panel has focus (its own: EditorExtensions keeps the scene's away), and
  // not the UV editor's (it handles its own while the mouse is over it).
  if (painting)
    HandleStencilInput(hovered);
  else
    m_StencilGrab = false;
  const bool busy = m_Tool != Tool::None || m_UVTool != Tool::None || m_Painting || m_StencilGrab;
  if ((ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || hovered) && !m_UVHovered && !io.WantTextInput) {
    if (ImGui::IsKeyPressed(ImGuiKey_Tab, false) && !busy)
      m_Mode == Mode::Edit ? EndEdit() : (void)BeginEdit();
    if (ImGui::IsKeyPressed(ImGuiKey_F, false) && !busy)
      FrameSelection();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false) && painting)
      SavePaint();
    if (m_Mode == Mode::Edit)
      HandleEditKeys(mouse);
  }

  // The camera. Object mode: left-drag orbits. Edit and paint: left selects or paints, so
  // middle- or Alt+left-drag orbits. Right-drag (or Shift with either) pans. The wheel zooms.
  if (hovered && io.MouseWheel != 0.0f && !busy)
    m_Distance = std::clamp(m_Distance * std::pow(0.88f, io.MouseWheel), 0.001f, 1e6f);
  const bool leftOrbits = m_Mode == Mode::Object || io.KeyAlt;
  const bool dragging = active && !busy && !(editing && m_Pressed);
  if (dragging && (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f)) {
    const bool right = ImGui::IsMouseDown(ImGuiMouseButton_Right);
    const bool middle = ImGui::IsMouseDown(ImGuiMouseButton_Middle);
    const bool left = ImGui::IsMouseDown(ImGuiMouseButton_Left) && leftOrbits;
    const bool pan = right || (io.KeyShift && (middle || left));
    if (pan) {
      const glm::vec3 forward = glm::normalize(m_Target - EyePosition());
      const glm::vec3 r = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f)));
      const glm::vec3 up = glm::cross(r, forward);
      const float unitsPerPixel = 2.0f * m_Distance * std::tan(glm::radians(kFov * 0.5f)) / (float)height;
      m_Target += (-r * io.MouseDelta.x + up * io.MouseDelta.y) * unitsPerPixel;
    } else if (middle || left) {
      m_Yaw -= io.MouseDelta.x * 0.008f;
      m_Pitch = std::clamp(m_Pitch + io.MouseDelta.y * 0.008f, -1.55f, 1.55f);
    }
  }
  if (editing && !m_UVHovered)
    HandleEditInput(hovered, mouse);
  if (painting)
    HandlePaintInput(hovered && !io.KeyAlt && !ImGui::IsMouseDown(ImGuiMouseButton_Middle), mouse);
  else
    m_CursorValid = false;

  // The box being dragged out.
  if (m_BoxSelecting) {
    ImDrawList *draw = ImGui::GetWindowDrawList();
    const ImVec2 a(m_PressPosition.x, m_PressPosition.y), b(mouse.x, mouse.y);
    draw->AddRectFilled(ImMin(a, b), ImMax(a, b), IM_COL32(255, 150, 40, 30));
    draw->AddRect(ImMin(a, b), ImMax(a, b), IM_COL32(255, 150, 40, 200));
  }

  if (editing)
    DrawCutOverlay(mouse);
  if (painting)
    DrawStencil();

  // The status line: what the keys do now.
  ImGui::SetCursorScreenPos(ImVec2(min.x, min.y + (float)height + 2.0f));
  const char *axisNames[] = {"", " along X", " along Y", " along Z", " along the normal"};
  if (m_Tool == Tool::LoopCut) {
    ImGui::TextColored(EditorTheme::Warning, m_LoopSliding ? "Loop Cut: move to slide, click or Enter confirms, Esc or right-click cancels"
                                                           : "Loop Cut: hover an edge and click to cut across it, Esc cancels");
  } else if (m_Tool == Tool::Bevel) {
    ImGui::TextColored(EditorTheme::Warning, "Bevel %.3f: move away to widen, click or Enter confirms, Esc or right-click cancels",
                       m_BevelWidth);
  } else if (m_Tool == Tool::Knife) {
    ImGui::TextColored(EditorTheme::Warning, "Knife: click points, Enter cuts (Shift+Enter through hidden faces too), Backspace "
                                             "removes a point, Esc cancels");
  } else if (m_Tool != Tool::None) {
    const char *tool = m_Tool == Tool::Grab ? "Move" : m_Tool == Tool::Rotate ? "Rotate" : m_Tool == Tool::Scale ? "Scale" : "Inset";
    ImGui::TextColored(EditorTheme::Warning, "%s%s: %s, Esc or right-click cancels%s", tool, axisNames[std::clamp(m_Axis, 0, 4)],
                       m_ToolFromDrag ? "release confirms" : "click or Enter confirms",
                       m_Tool != Tool::Inset ? "; X / Y / Z lock an axis" : "");
  } else if (editing) {
    ImGui::TextDisabled("G move, R rotate, S scale, E extrude, I inset, Ctrl+R loop cut, Ctrl+B bevel, K knife, X delete, M merge, "
                        "A all, 1/2/3 mode, F frame, Tab object mode");
  } else if (painting) {
    ImGui::TextDisabled("Drag paints, [ ] size, E eraser, Ctrl+Z undo, Alt+drag orbits, Ctrl+S saves the textures");
  } else {
    ImGui::TextDisabled("Drag to orbit, right-drag to pan, the wheel zooms, F frames, Tab edits");
  }
}

void MeshEditorPanel::Render(const Ref<Mesh> &mesh, uint32_t width, uint32_t height) {
  CE_PROFILE_FUNCTION();
  if (!m_Framebuffer) {
    FramebufferSpecification spec;
    spec.Width = width;
    spec.Height = height;
    spec.Attachments = {FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth};
    m_Framebuffer = Framebuffer::Create(spec);
  } else if (m_Framebuffer->GetSpecification().Width != width || m_Framebuffer->GetSpecification().Height != height) {
    m_Framebuffer->Resize(width, height);
  }

  const glm::vec3 eye = EyePosition();
  m_View = glm::lookAt(eye, m_Target, glm::vec3(0.0f, 1.0f, 0.0f));
  m_Projection = glm::perspective(glm::radians(kFov), (float)width / (float)height, m_Distance * 0.01f, m_Distance * 100.0f);
  const glm::mat4 viewProjection = m_Projection * m_View;
  const bool editing = m_Mode == Mode::Edit && m_EditingFor == m_Mesh;

  m_Framebuffer->Bind();
  RenderCommand::SetViewport(0, 0, width, height);
  RenderCommand::Clear({0.13f, 0.135f, 0.15f, 1.0f});

  // The mesh, lit from over the viewer's shoulder (whichever way the view turns).
  LightEnvironment lights = LightEnvironment::Default();
  const glm::vec3 right(m_View[0][0], m_View[1][0], m_View[2][0]);
  lights.Directional->Direction = glm::normalize(m_Target - eye - right * (0.5f * m_Distance) - glm::vec3(0.0f, 0.7f * m_Distance, 0.0f));
  Renderer3D::BeginScene(viewProjection, eye, lights);
  const auto &submeshes = mesh->GetSubMeshes();
  std::vector<SurfaceMaterial> surfaces;
  for (int i = 0; i < (int)submeshes.size(); ++i) {
    SurfaceMaterial surface = SurfaceMaterial::From(mesh->GetMaterials()[submeshes[i].MaterialIndex]);
    if (m_Mode == Mode::Paint && m_EditingFor == m_Mesh && m_Painter.IsReady() && m_PainterFor == m_Mesh) {
      // The texture set being painted, everywhere (the painter's maps hold the values).
      surface = SurfaceMaterial{};
      surface.Texture = m_Painter.GetBaseColorTexture();
      surface.MetallicRoughnessMap = m_Painter.GetMetallicRoughnessTexture();
      surface.Roughness = 1.0f;
      surface.Metallic = 1.0f;
      if (m_Painter.HasHeight())
        surface.NormalMap = m_Painter.GetNormalTexture();
    } else if (m_Shading == Shading::Clay || editing) { // (editing: plain, so the selection reads)
      surface = SurfaceMaterial{};
      surface.Color = glm::vec4(0.72f, 0.70f, 0.68f, 1.0f);
      surface.Roughness = 0.7f;
    }
    if (i == m_HoveredSubMesh && !editing) {
      surface.Color = glm::vec4(1.0f, 0.62f, 0.18f, 1.0f);
      surface.Texture = nullptr;
    }
    surfaces.push_back(surface);
  }
  Renderer3D::DrawMesh(glm::mat4(1.0f), mesh, surfaces);

  // Face mode: the selected faces tinted, lifted a hair off the surface.
  if (editing && m_Element == MeshOps::ElementMode::Face) {
    if (!m_Highlight) {
      std::vector<MeshVertex> vertices;
      std::vector<uint32_t> indices;
      const float lift = 0.002f * m_Distance;
      for (uint32_t f : MeshOps::SelectedFaces(m_Poly, m_Selection)) {
        const PolyFace &face = m_Poly.Faces[f];
        const glm::vec3 n = m_Poly.FaceNormal(face);
        const uint32_t base = (uint32_t)vertices.size();
        for (const PolyCorner &c : face.Corners)
          vertices.push_back({m_Poly.Positions[c.Vertex] + n * lift, n, c.UV});
        for (uint32_t i = 1; i + 1 < face.Corners.size(); ++i)
          indices.insert(indices.end(), {base, base + i, base + i + 1});
      }
      m_Highlight = CreateRef<Mesh>(std::move(vertices), std::move(indices));
    }
    if (m_Highlight->GetTriangleCount() > 0) {
      SurfaceMaterial tint;
      tint.Color = glm::vec4(1.0f, 0.5f, 0.1f, 0.45f);
      tint.Emission = glm::vec3(0.35f, 0.15f, 0.0f);
      tint.CastsShadow = false;
      Renderer3D::DrawMesh(glm::mat4(1.0f), m_Highlight, tint);
    }
  }
  Renderer3D::EndScene();

  // Overlays: depth-tested against the mesh, not writing depth.
  RenderCommand::SetDepthTest(true);
  RenderCommand::SetDepthWrite(false);
  Renderer2D::BeginScene(Camera(m_Projection), glm::inverse(m_View));
  auto lift = [&](const glm::vec3 &p) { return p + (eye - p) * 0.0025f; }; // so lines win against their faces
  if (m_Grid) {
    // A floor grid under the mesh, spaced to the view.
    const float extent = std::max(m_Distance * 2.0f, 1.0f);
    const float step = std::pow(10.0f, std::floor(std::log10(extent / 10.0f)));
    const float y = mesh->GetBoundsMin().y - 0.0005f * m_Distance;
    const int lines = (int)std::ceil(extent / step);
    const float cx = std::round(m_Target.x / step) * step, cz = std::round(m_Target.z / step) * step;
    for (int i = -lines; i <= lines; ++i) {
      const float shadeX = (i + (int)std::round(cx / step)) % 10 == 0 ? 0.35f : 0.22f;
      const float shadeZ = (i + (int)std::round(cz / step)) % 10 == 0 ? 0.35f : 0.22f;
      Renderer2D::DrawLine({cx + i * step, y, cz - lines * step}, {cx + i * step, y, cz + lines * step}, glm::vec4(glm::vec3(shadeX), 1.0f), -1);
      Renderer2D::DrawLine({cx - lines * step, y, cz + i * step}, {cx + lines * step, y, cz + i * step}, glm::vec4(glm::vec3(shadeZ), 1.0f), -1);
    }
  }
  if (editing) {
    // Every edge (selected ones orange), and in vertex mode a dot per vertex.
    if (m_EdgeCacheVersion != m_Version) {
      m_EdgeCache = MeshOps::Edges(m_Poly);
      m_EdgeCacheVersion = m_Version;
    }
    for (const auto &[a, b] : m_EdgeCache) {
      const bool selected = m_Selection[a] && m_Selection[b];
      const bool seam = m_Poly.Seams.contains({a, b});
      Renderer2D::DrawLine(lift(m_Poly.Positions[a]), lift(m_Poly.Positions[b]),
                           selected ? kSelected : seam ? glm::vec4(0.95f, 0.15f, 0.15f, 1.0f) : kUnselected, -1);
    }
    if (m_Element == MeshOps::ElementMode::Vertex) {
      const glm::mat4 facing = glm::mat4(glm::mat3(glm::inverse(m_View))); // turned to face the eye
      for (uint32_t v = 0; v < m_Poly.Positions.size(); ++v) {
        const glm::vec3 p = lift(m_Poly.Positions[v]);
        const float depth = std::max(glm::dot(p - eye, -glm::vec3(m_View[0][2], m_View[1][2], m_View[2][2])), 1e-4f);
        const float pixel = 2.0f * depth * std::tan(glm::radians(kFov * 0.5f)) / (float)height;
        const float size = (m_Selection[v] ? 9.0f : 7.0f) * pixel;
        Renderer2D::DrawQuad(glm::translate(glm::mat4(1.0f), p) * facing * glm::scale(glm::mat4(1.0f), glm::vec3(size)),
                             m_Selection[v] ? kSelected : kUnselected);
      }
    }
  } else if (m_Wireframe) {
    // Each edge once (the two triangles sharing it would draw it twice).
    if (m_EdgesFor != mesh.get() || m_EdgesIndexCount != mesh->GetIndices().size()) {
      m_EdgesFor = mesh.get();
      m_EdgesIndexCount = mesh->GetIndices().size();
      m_WireEdges.clear();
      std::unordered_set<uint64_t> seen;
      const auto &indices = mesh->GetIndices();
      for (size_t i = 0; i + 2 < indices.size() && m_WireEdges.size() < kMaxWireframeEdges; i += 3)
        for (int k = 0; k < 3; ++k) {
          uint32_t a = indices[i + k], b = indices[i + (k + 1) % 3];
          if (a > b)
            std::swap(a, b);
          if (seen.insert(((uint64_t)a << 32) | b).second)
            m_WireEdges.emplace_back(a, b);
        }
    }
    const auto &vertices = mesh->GetVertices();
    for (const auto &[a, b] : m_WireEdges)
      Renderer2D::DrawLine(lift(vertices[a].Position), lift(vertices[b].Position), glm::vec4(0.05f, 0.05f, 0.06f, 0.9f), -1);
  }
  if (m_Bounds) {
    const glm::vec3 lo = mesh->GetBoundsMin(), hi = mesh->GetBoundsMax();
    auto corner = [&](int c) { return glm::vec3(c & 1 ? hi.x : lo.x, c & 2 ? hi.y : lo.y, c & 4 ? hi.z : lo.z); };
    for (int c = 0; c < 8; ++c)
      for (int bit : {1, 2, 4})
        if (!(c & bit))
          Renderer2D::DrawLine(corner(c), corner(c | bit), glm::vec4(0.35f, 0.8f, 1.0f, 1.0f), -1);
  }
  if (m_Mode == Mode::Paint)
    DrawBrushCursor(eye);
  Renderer2D::EndScene();
  RenderCommand::SetDepthWrite(true);
  RenderCommand::SetDepthTest(false);
  m_Framebuffer->Unbind();
}

void MeshEditorPanel::DrawSidebar(const Ref<Mesh> &mesh) {
  CE_PROFILE_FUNCTION();
  ImGui::SeparatorText("Mesh");
  if (m_EditingFor == m_Mesh) {
    ImGui::Text("%zu faces, %zu vertices", m_Poly.Faces.size(), m_Poly.Positions.size());
    ImGui::Text("%u triangles", mesh->GetTriangleCount());
  } else {
    ImGui::Text("%u triangles", mesh->GetTriangleCount());
    ImGui::Text("%zu vertices", mesh->GetVertices().size());
  }
  const glm::vec3 size = mesh->GetBoundsMax() - mesh->GetBoundsMin();
  ImGui::Text("Size %.3g x %.3g x %.3g", size.x, size.y, size.z);

  if (m_Mode == Mode::Paint && m_EditingFor == m_Mesh) {
    DrawPaintSidebar();
    return;
  }
  if (m_Mode == Mode::Edit && m_EditingFor == m_Mesh) {
    DrawItemPanel();
    ImGui::SeparatorText("Selection");
    const size_t selected = MeshOps::CountSelected(m_Selection);
    const size_t faces = MeshOps::SelectedFaces(m_Poly, m_Selection).size();
    ImGui::Text("%zu vertices, %zu faces", selected, faces);
    ImGui::SeparatorText("Tools");
    const glm::vec2 center = m_ViewMin + m_ViewSize * 0.5f;
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::BeginDisabled(faces == 0);
    if (ImGui::Button("Extrude (E)", ImVec2(w, 0.0f))) {
      Snapshot before{m_Poly, m_Selection};
      glm::vec3 normal;
      if (MeshOps::ExtrudeFaces(m_Poly, m_Selection, normal)) {
        m_ToolBefore = std::move(before);
        m_ToolNormal = normal;
        OnMeshChanged();
        BeginTool(Tool::Grab, center, 4);
      }
    }
    if (ImGui::Button("Inset (I)", ImVec2(w, 0.0f))) {
      m_ToolBefore = Snapshot{m_Poly, m_Selection};
      BeginTool(Tool::Inset, center + glm::vec2(m_ViewSize.y * 0.3f, 0.0f));
    }
    ImGui::EndDisabled();
    ImGui::BeginDisabled(selected == 0);
    if (ImGui::Button("Delete (X)", ImVec2(w, 0.0f))) {
      PushUndo();
      MeshOps::DeleteSelected(m_Poly, m_Selection, m_Element);
      OnMeshChanged();
    }
    ImGui::EndDisabled();
    ImGui::BeginDisabled(selected < 2);
    if (ImGui::Button("Merge at Centre (M)", ImVec2(w, 0.0f))) {
      PushUndo();
      MeshOps::MergeAtCenter(m_Poly, m_Selection);
      OnMeshChanged();
    }
    ImGui::EndDisabled();
    if (ImGui::Button(faces ? "Flip Normals" : "Flip All Normals", ImVec2(w, 0.0f))) {
      PushUndo();
      MeshOps::FlipFaces(m_Poly, m_Selection);
      OnMeshChanged();
    }
    ImGui::SeparatorText("Shading");
    ImGuiDraw::PropertyLabel("Smooth Angle", "Edges flatter than this are shaded smooth");
    float angle = m_Poly.SmoothAngle;
    const bool changed = ImGui::SliderFloat("##SmoothAngle", &angle, 0.0f, 180.0f, "%.0f deg");
    if (ImGui::IsItemActivated())
      PushUndo(); // once per drag
    if (changed) {
      m_Poly.SmoothAngle = angle;
      OnMeshChanged();
    }
    DrawUVSidebar();
    ImGui::Spacing();
    ImGui::BeginDisabled(m_UndoStack.empty());
    if (ImGui::Button("Undo", ImVec2(w * 0.5f - 2.0f, 0.0f)))
      Undo(false);
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::BeginDisabled(m_RedoStack.empty());
    if (ImGui::Button("Redo", ImVec2(-FLT_MIN, 0.0f)))
      Undo(true);
    ImGui::EndDisabled();
    return;
  }

  ImGui::SeparatorText("Submeshes");
  m_HoveredSubMesh = -1;
  const auto &submeshes = mesh->GetSubMeshes();
  for (int i = 0; i < (int)submeshes.size(); ++i) {
    const SubMesh &sub = submeshes[i];
    const MeshMaterial &material = mesh->GetMaterials()[sub.MaterialIndex];
    ImGui::PushID(i);
    ImGui::Selectable(sub.Name.empty() ? "(unnamed)" : sub.Name.c_str());
    if (ImGui::IsItemHovered())
      m_HoveredSubMesh = i;
    ImGui::PopID();
    ImGui::TextDisabled("  %u triangles, %s", sub.IndexCount / 3, material.Name.c_str());
  }
  if (submeshes.size() > 1)
    ImGui::TextDisabled("Hover one to see it in the view.");
  ImGui::Spacing();
  if (ImGui::Button("Edit (Tab)", ImVec2(-FLT_MIN, 0.0f)))
    BeginEdit();
}

} // namespace CatEngine
