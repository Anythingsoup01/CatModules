#include "cepch.h" // IWYU pragma: keep

#include "MeshEditor/MeshEditorPanel.h"
#include "MeshEditor/MeshUV.h"

#include "CatEngine/AssetManager/AssetManager.h"
#include "CatEngine/Core/Hash.h"
#include "CatEngine/Editor/ImGui/CEImGui.h"
#include "CatEngine/Project/Project.h"
#include "CatEngine/Renderer/Material.h"
#include "CatEngine/Renderer/Renderer2D.h"

#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <imgui_internal.h>

// The Mesh Editor's UV editor and Paint mode (the rest is in MeshEditorPanel.cpp).
namespace CatEngine {

namespace {
const ImU32 kOrange = IM_COL32(255, 145, 40, 255);
const ImU32 kOrangeFill = IM_COL32(255, 145, 40, 55);

bool PointInPolygon(const glm::vec2 &p, const std::vector<glm::vec2> &poly) {
  bool inside = false;
  for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++)
    if ((poly[i].y > p.y) != (poly[j].y > p.y) &&
        p.x < (poly[j].x - poly[i].x) * (p.y - poly[i].y) / (poly[j].y - poly[i].y) + poly[i].x)
      inside = !inside;
  return inside;
}
} // namespace

// ---- UV operations -----------------------------------------------------------------------------

void MeshEditorPanel::ApplyUVOperation(const char *name, const std::function<void(const std::vector<uint32_t> &)> &op) {
  CE_PROFILE_FUNCTION();
  (void)name;
  PushUndo();
  op(MeshUV::TargetFaces(m_Poly, m_Selection));
  OnMeshChanged();
}

void MeshEditorPanel::DrawUVSidebar() {
  CE_PROFILE_FUNCTION();
  ImGui::SeparatorText("UVs");
  const float w = ImGui::GetContentRegionAvail().x;
  const float half = w * 0.5f - 2.0f;
  const bool edges = MeshOps::CountSelected(m_Selection) >= 2;
  ImGui::BeginDisabled(!edges);
  if (ImGui::Button("Mark Seam", ImVec2(half, 0.0f))) {
    PushUndo();
    MeshUV::MarkSeams(m_Poly, m_Selection, true);
    OnMeshChanged();
  }
  ImGui::SameLine(0.0f, 4.0f);
  if (ImGui::Button("Clear Seam", ImVec2(-FLT_MIN, 0.0f))) {
    PushUndo();
    MeshUV::MarkSeams(m_Poly, m_Selection, false);
    OnMeshChanged();
  }
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("The selected edges (both ends selected) become seams: where Unwrap cuts the mesh open (red)");
  const bool any = MeshOps::SelectedFaces(m_Poly, m_Selection).empty();
  const char *scope = any ? " (all)" : "";
  if (ImGui::Button((std::string("Unwrap") + scope).c_str(), ImVec2(w, 0.0f)))
    ApplyUVOperation("Unwrap", [&](const auto &faces) { MeshUV::Unwrap(m_Poly, faces); });
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Flatten each piece the seams cut, keeping angles (LSCM), and pack them");
  if (ImGui::Button("Smart Project", ImVec2(half, 0.0f)))
    ApplyUVOperation("Smart Project", [&](const auto &faces) { MeshUV::SmartProject(m_Poly, faces); });
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Faces grouped by the way they face, each group projected flat; no seams needed");
  ImGui::SameLine(0.0f, 4.0f);
  if (ImGui::Button("Cube Project", ImVec2(-FLT_MIN, 0.0f)))
    ApplyUVOperation("Cube Project", [&](const auto &faces) { MeshUV::CubeProject(m_Poly, faces); });
  if (ImGui::Button("From View", ImVec2(half, 0.0f))) {
    const glm::mat4 viewProjection = m_Projection * m_View;
    ApplyUVOperation("Project From View", [&](const auto &faces) { MeshUV::ProjectFromView(m_Poly, faces, viewProjection); });
  }
  ImGui::SameLine(0.0f, 4.0f);
  if (ImGui::Button("Pack Islands", ImVec2(-FLT_MIN, 0.0f)))
    ApplyUVOperation("Pack", [&](const auto &faces) { MeshUV::Pack(m_Poly, faces); });
  ImGui::Checkbox("UV Editor", &m_ShowUVEditor);
}

// ---- UV editor ---------------------------------------------------------------------------------

glm::vec2 MeshEditorPanel::UVToScreen(const glm::vec2 &uv) const {
  const float scale = std::min(m_UVViewSize.x, m_UVViewSize.y) * 0.9f * m_UVZoom;
  return m_UVViewMin + m_UVViewSize * 0.5f + glm::vec2(uv.x - m_UVPan.x, m_UVPan.y - uv.y) * scale;
}

glm::vec2 MeshEditorPanel::ScreenToUV(const glm::vec2 &screen) const {
  const float scale = std::min(m_UVViewSize.x, m_UVViewSize.y) * 0.9f * m_UVZoom;
  const glm::vec2 d = (screen - m_UVViewMin - m_UVViewSize * 0.5f) / scale;
  return {m_UVPan.x + d.x, m_UVPan.y - d.y};
}

int MeshEditorPanel::FaceAtUV(const glm::vec2 &uv) const {
  // The last drawn (topmost) face containing it.
  for (int f = (int)m_Poly.Faces.size() - 1; f >= 0; --f) {
    std::vector<glm::vec2> poly;
    for (const PolyCorner &c : m_Poly.Faces[f].Corners)
      poly.push_back(c.UV);
    if (PointInPolygon(uv, poly))
      return f;
  }
  return -1;
}

void MeshEditorPanel::BeginUVTool(Tool tool, const glm::vec2 &mouse) {
  m_UVCorners.clear();
  m_UVBase.clear();
  glm::vec2 sum(0.0f);
  for (uint32_t f : MeshOps::SelectedFaces(m_Poly, m_Selection))
    for (uint32_t c = 0; c < m_Poly.Faces[f].Corners.size(); ++c) {
      m_UVCorners.push_back({f, c});
      m_UVBase.push_back(m_Poly.Faces[f].Corners[c].UV);
      sum += m_UVBase.back();
    }
  if (m_UVCorners.empty())
    return;
  m_ToolBefore = Snapshot{m_Poly, m_Selection};
  m_UVTool = tool;
  m_UVAxis = 0;
  m_UVPivot = sum / (float)m_UVBase.size();
  m_UVStartMouse = mouse;
}

void MeshEditorPanel::UpdateUVTool(const glm::vec2 &mouse) {
  const glm::vec2 uv = ScreenToUV(mouse), start = ScreenToUV(m_UVStartMouse);
  for (size_t i = 0; i < m_UVCorners.size(); ++i) {
    const glm::vec2 base = m_UVBase[i];
    glm::vec2 result = base;
    if (m_UVTool == Tool::Grab) {
      glm::vec2 move = uv - start;
      if (m_UVAxis == 1)
        move.y = 0.0f;
      else if (m_UVAxis == 2)
        move.x = 0.0f;
      result = base + move;
    } else if (m_UVTool == Tool::Rotate) {
      const glm::vec2 a = start - m_UVPivot, b = uv - m_UVPivot;
      const float angle = std::atan2(b.y, b.x) - std::atan2(a.y, a.x);
      const glm::vec2 d = base - m_UVPivot;
      result = m_UVPivot + glm::vec2(d.x * std::cos(angle) - d.y * std::sin(angle), d.x * std::sin(angle) + d.y * std::cos(angle));
    } else if (m_UVTool == Tool::Scale) {
      const float factor = glm::length(uv - m_UVPivot) / std::max(glm::length(start - m_UVPivot), 1e-6f);
      glm::vec2 f(factor);
      if (m_UVAxis == 1)
        f.y = 1.0f;
      else if (m_UVAxis == 2)
        f.x = 1.0f;
      result = m_UVPivot + (base - m_UVPivot) * f;
    }
    m_Poly.Faces[m_UVCorners[i].first].Corners[m_UVCorners[i].second].UV = result;
  }
  OnMeshChanged();
}

void MeshEditorPanel::EndUVTool(bool confirm) {
  if (m_UVTool == Tool::None)
    return;
  if (m_ToolBefore) {
    if (confirm) {
      m_UndoStack.push_back(std::move(*m_ToolBefore));
      m_RedoStack.clear();
    } else {
      m_Poly = std::move(m_ToolBefore->Mesh);
      m_Selection = std::move(m_ToolBefore->Selection);
      OnMeshChanged();
    }
  }
  m_ToolBefore.reset();
  m_UVTool = Tool::None;
}

void MeshEditorPanel::DrawUVEditor(const glm::vec2 &size) {
  CE_PROFILE_FUNCTION();
  const ImVec2 min = ImGui::GetCursorScreenPos();
  m_UVViewMin = {min.x, min.y};
  m_UVViewSize = size;
  ImGui::InvisibleButton("##UVView", ImVec2(size.x, size.y),
                         ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
  const bool hovered = ImGui::IsItemHovered();
  m_UVHovered = hovered || m_UVTool != Tool::None || m_UVPressed;
  ImGuiIO &io = ImGui::GetIO();
  const glm::vec2 mouse(io.MousePos.x, io.MousePos.y);
  ImDrawList *draw = ImGui::GetWindowDrawList();
  draw->PushClipRect(min, ImVec2(min.x + size.x, min.y + size.y), true);
  draw->AddRectFilled(min, ImVec2(min.x + size.x, min.y + size.y), IM_COL32(28, 29, 33, 255));

  // The 0..1 square: the painted (or material's) texture, else a checker.
  const glm::vec2 s0 = UVToScreen({0.0f, 1.0f}), s1 = UVToScreen({1.0f, 0.0f});
  Ref<Texture2D> texture;
  if (m_Painter.IsReady() && m_PainterFor == m_Mesh)
    texture = m_Painter.GetBaseColorTexture();
  else if (Ref<Mesh> mesh = MeshLibrary::Get(m_Mesh); mesh && !mesh->GetMaterials().empty())
    texture = mesh->GetMaterials()[0].BaseColorTexture;
  if (texture) {
    draw->AddImage((ImTextureID)(uint64_t)texture->GetImGuiTextureID(), ImVec2(s0.x, s0.y), ImVec2(s1.x, s1.y), ImVec2(0, 1),
                   ImVec2(1, 0), IM_COL32(255, 255, 255, 170));
  } else {
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x) {
        const glm::vec2 a = UVToScreen({x / 8.0f, (y + 1) / 8.0f}), b = UVToScreen({(x + 1) / 8.0f, y / 8.0f});
        draw->AddRectFilled(ImVec2(a.x, a.y), ImVec2(b.x, b.y), ((x + y) & 1) ? IM_COL32(52, 53, 58, 255) : IM_COL32(44, 45, 50, 255));
      }
  }
  for (int i = 0; i <= 10; ++i) {
    const ImU32 color = (i == 0 || i == 10) ? IM_COL32(150, 150, 160, 200) : IM_COL32(80, 80, 90, 120);
    const glm::vec2 a = UVToScreen({i / 10.0f, 0.0f}), b = UVToScreen({i / 10.0f, 1.0f});
    const glm::vec2 c = UVToScreen({0.0f, i / 10.0f}), d = UVToScreen({1.0f, i / 10.0f});
    draw->AddLine(ImVec2(a.x, a.y), ImVec2(b.x, b.y), color);
    draw->AddLine(ImVec2(c.x, c.y), ImVec2(d.x, d.y), color);
  }

  // The faces: selected ones filled orange.
  std::vector<bool> selectedFace(m_Poly.Faces.size(), false);
  for (uint32_t f : MeshOps::SelectedFaces(m_Poly, m_Selection))
    selectedFace[f] = true;
  std::vector<ImVec2> points;
  for (uint32_t f = 0; f < m_Poly.Faces.size(); ++f) {
    points.clear();
    for (const PolyCorner &c : m_Poly.Faces[f].Corners) {
      const glm::vec2 p = UVToScreen(c.UV);
      points.emplace_back(p.x, p.y);
    }
    if (selectedFace[f])
      draw->AddConvexPolyFilled(points.data(), (int)points.size(), kOrangeFill);
    draw->AddPolyline(points.data(), (int)points.size(), selectedFace[f] ? kOrange : IM_COL32(200, 200, 210, 170),
                      ImDrawFlags_Closed, 1.0f);
  }

  // Input: tools, selecting, panning, zooming.
  if (m_UVTool != Tool::None) {
    UpdateUVTool(mouse);
    if (ImGui::IsKeyPressed(ImGuiKey_X, false))
      m_UVAxis = m_UVAxis == 1 ? 0 : 1;
    if (ImGui::IsKeyPressed(ImGuiKey_Y, false))
      m_UVAxis = m_UVAxis == 2 ? 0 : 2;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsKeyPressed(ImGuiKey_Enter, false))
      EndUVTool(true);
    else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
      EndUVTool(false);
  } else if (hovered || m_UVPressed) {
    if (io.MouseWheel != 0.0f) {
      // Around the cursor.
      const glm::vec2 before = ScreenToUV(mouse);
      m_UVZoom = std::clamp(m_UVZoom * std::pow(1.15f, io.MouseWheel), 0.1f, 40.0f);
      m_UVPan += before - ScreenToUV(mouse);
    }
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f) || ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.0f)) {
      const float scale = std::min(m_UVViewSize.x, m_UVViewSize.y) * 0.9f * m_UVZoom;
      m_UVPan += glm::vec2(-io.MouseDelta.x, io.MouseDelta.y) / scale;
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      m_UVPressed = true;
      m_UVBoxSelecting = false;
      m_UVPressPosition = mouse;
    }
    if (m_UVPressed) {
      if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (glm::length(mouse - m_UVPressPosition) > 4.0f)
          m_UVBoxSelecting = true;
      } else {
        if (!io.KeyShift)
          m_Selection.assign(m_Poly.Positions.size(), false);
        if (m_UVBoxSelecting) {
          const glm::vec2 a = ScreenToUV(m_UVPressPosition), b = ScreenToUV(mouse);
          const glm::vec2 lo = glm::min(a, b), hi = glm::max(a, b);
          for (const PolyFace &face : m_Poly.Faces) {
            glm::vec2 c(0.0f);
            for (const PolyCorner &k : face.Corners)
              c += k.UV;
            c /= (float)face.Corners.size();
            if (c.x >= lo.x && c.x <= hi.x && c.y >= lo.y && c.y <= hi.y)
              for (const PolyCorner &k : face.Corners)
                m_Selection[k.Vertex] = true;
          }
        } else if (const int f = FaceAtUV(ScreenToUV(mouse)); f >= 0) {
          const bool wasSelected = selectedFace[f];
          for (const PolyCorner &k : m_Poly.Faces[f].Corners)
            m_Selection[k.Vertex] = !(io.KeyShift && wasSelected);
        }
        m_Highlight.reset();
        m_UVPressed = m_UVBoxSelecting = false;
      }
    }
    if (!io.WantTextInput && !io.KeyCtrl) {
      if (ImGui::IsKeyPressed(ImGuiKey_G, false))
        BeginUVTool(Tool::Grab, mouse);
      else if (ImGui::IsKeyPressed(ImGuiKey_R, false))
        BeginUVTool(Tool::Rotate, mouse);
      else if (ImGui::IsKeyPressed(ImGuiKey_S, false))
        BeginUVTool(Tool::Scale, mouse);
      else if (ImGui::IsKeyPressed(ImGuiKey_A, false)) {
        m_Selection.assign(m_Poly.Positions.size(), !io.KeyAlt);
        m_Highlight.reset();
      } else if (ImGui::IsKeyPressed(ImGuiKey_F, false)) {
        m_UVPan = glm::vec2(0.5f);
        m_UVZoom = 1.0f;
      }
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false))
      Undo(io.KeyShift);
  }
  if (m_UVBoxSelecting) {
    const ImVec2 a(m_UVPressPosition.x, m_UVPressPosition.y), b(mouse.x, mouse.y);
    draw->AddRectFilled(ImMin(a, b), ImMax(a, b), IM_COL32(255, 150, 40, 30));
    draw->AddRect(ImMin(a, b), ImMax(a, b), IM_COL32(255, 150, 40, 200));
  }
  draw->AddText(ImVec2(min.x + 6.0f, min.y + 4.0f), IM_COL32(170, 170, 180, 255),
                m_UVTool != Tool::None ? "UV: click / Enter confirms, Esc cancels, X / Y lock U / V"
                                       : "UV editor: click / drag selects faces, G R S, wheel zooms, middle-drag pans");
  draw->PopClipRect();
}

// ---- Paint -------------------------------------------------------------------------------------

void MeshEditorPanel::PaintPaths(std::filesystem::path &dir, std::string &base) const {
  auto am = Project::GetActive()->GetEditorAssetManager();
  if (MeshLibrary::IsPrimitive(m_Mesh) || !am->IsAssetHandleValid(m_Mesh)) {
    dir = std::filesystem::absolute(Project::GetAssetDirectory() / "Meshes");
    base = MeshLibrary::GetPrimitiveName(MeshLibrary::GetPrimitive(m_Mesh));
  } else {
    const auto &meta = am->GetMetaData(m_Mesh);
    dir = std::filesystem::absolute(Project::GetAssetDirectory() / meta.SourceFilePath).parent_path();
    base = meta.AssetName;
  }
}

bool MeshEditorPanel::BeginPaint() {
  CE_PROFILE_FUNCTION();
  if (m_Tool != Tool::None)
    EndTool(true);
  if (!LoadEditable())
    return false;
  if (m_PainterFor != m_Mesh || !m_Painter.IsReady()) {
    // Carries on from what was saved, else a fresh set at the mesh's colour.
    std::filesystem::path dir;
    std::string base;
    PaintPaths(dir, base);
    TexturePainter::Fill fill;
    if (!m_Poly.Materials.empty())
      fill.Color = glm::vec3(m_Poly.Materials[0].BaseColor);
    m_Painter.GetFill() = fill;
    // The layers if they were saved, else the flattened textures (as one layer), else fresh.
    if (!m_Painter.Load(dir / (base + ".catpaint")) &&
        !m_Painter.Import(dir / (base + "_BaseColor.png"), dir / (base + "_MetallicRoughness.png")))
      m_Painter.Create((uint32_t)m_PaintResolution, fill);
    m_PainterFor = m_Mesh;
    m_PainterMeshVersion = ~0ull;
  }
  m_Mode = Mode::Paint;
  return true;
}

float MeshEditorPanel::BrushRadiusAt(const glm::vec3 &point) const {
  const glm::vec3 eye = EyePosition();
  const glm::vec3 forward = glm::normalize(m_Target - eye);
  const float depth = std::max(glm::dot(point - eye, forward), 1e-4f);
  const float unitsPerPixel = 2.0f * depth * std::tan(glm::radians(kFov * 0.5f)) / std::max(m_ViewSize.y, 1.0f);
  return m_Brush.Size * 0.5f * unitsPerPixel;
}

void MeshEditorPanel::HandlePaintInput(bool hovered, const glm::vec2 &mouse) {
  CE_PROFILE_FUNCTION();
  ImGuiIO &io = ImGui::GetIO();
  if (m_PainterMeshVersion != m_Version) { // (UVs may have changed)
    m_Painter.SetMesh(m_Poly);
    m_PainterMeshVersion = m_Version;
  }
  // What's under the cursor.
  glm::vec3 origin, direction;
  MouseRay(mouse, origin, direction);
  uint32_t face = 0;
  float t = 0.0f;
  m_CursorValid = hovered && RayHitFace(origin, direction, face, t);
  if (m_CursorValid) {
    m_CursorPoint = origin + direction * t;
    m_CursorNormal = m_Poly.FaceNormal(m_Poly.Faces[face]);
  }

  // Keys: [ ] size, E eraser, Ctrl+Z undo.
  if ((hovered || ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) && !io.WantTextInput) {
    if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket))
      m_Brush.Size = std::max(m_Brush.Size / 1.15f, 2.0f);
    if (ImGui::IsKeyPressed(ImGuiKey_RightBracket))
      m_Brush.Size = std::min(m_Brush.Size * 1.15f, 2000.0f);
    if (ImGui::IsKeyPressed(ImGuiKey_E, false) && !io.KeyCtrl)
      m_Brush.Erase = !m_Brush.Erase;
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false))
      m_Painter.Undo(io.KeyShift);
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false))
      m_Painter.Undo(true);
  }

  // A stroke: left-drag on the mesh (Alt+drag orbits instead).
  TexturePainter::Mask mask;
  if (StencilReady())
    mask = [this](const glm::vec3 &p) { return StencilAt(p); };
  // Each dab joins the one before it (a capsule), so strokes stay smooth.
  auto dab = [&](const glm::vec3 &point, const glm::vec3 *previous) {
    const glm::vec3 view = glm::normalize(point - EyePosition());
    const float radius = BrushRadiusAt(point);
    m_Painter.Dab(m_Poly, m_Brush, point, radius, view, mask, previous);
    if (m_Brush.MirrorX) {
      const glm::vec3 mirrored(-point.x, point.y, point.z);
      const glm::vec3 mirroredPrevious = previous ? glm::vec3(-previous->x, previous->y, previous->z) : mirrored;
      m_Painter.Dab(m_Poly, m_Brush, mirrored, radius, glm::vec3(-view.x, view.y, view.z), mask, previous ? &mirroredPrevious : nullptr);
    }
  };
  if (!m_Painting && hovered && m_CursorValid && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt && !m_StencilGrab) {
    m_Painting = true;
    m_Painter.BeginStroke();
    dab(m_CursorPoint, nullptr);
    m_LastDab = m_CursorPoint;
  } else if (m_Painting) {
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      m_Painter.EndStroke();
      m_Painting = false;
    } else if (m_CursorValid) {
      // Dabs along the way, spaced by the brush size.
      const float step = std::max(BrushRadiusAt(m_CursorPoint) * 2.0f * std::max(m_Brush.Spacing, 0.02f), 1e-5f);
      const glm::vec3 delta = m_CursorPoint - m_LastDab;
      const float distance = glm::length(delta);
      if (distance >= step) {
        // (a segment that bends round the surface is split, so each piece stays near it)
        const int count = std::min((int)(distance / step), 256);
        glm::vec3 previous = m_LastDab;
        for (int i = 1; i <= count; ++i) {
          const glm::vec3 point = m_LastDab + delta * ((float)i / count);
          dab(point, &previous);
          previous = point;
        }
        m_LastDab = m_CursorPoint;
      }
    }
  }
}

void MeshEditorPanel::DrawBrushCursor(const glm::vec3 &eye) {
  if (!m_CursorValid)
    return;
  // A ring lying on the surface, the brush's size there.
  const float radius = BrushRadiusAt(m_CursorPoint);
  const glm::vec3 n = m_CursorNormal;
  const glm::vec3 helper = std::abs(n.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
  const glm::vec3 u = glm::normalize(glm::cross(helper, n)), v = glm::cross(n, u);
  const glm::vec3 center = m_CursorPoint + n * (0.002f * glm::length(eye - m_CursorPoint));
  const glm::vec4 color = m_Brush.Erase ? glm::vec4(0.5f, 0.85f, 1.0f, 1.0f) : glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
  const glm::vec4 inner(color.r, color.g, color.b, 0.45f);
  constexpr int kSegments = 48;
  for (int i = 0; i < kSegments; ++i) {
    const float a0 = glm::two_pi<float>() * i / kSegments, a1 = glm::two_pi<float>() * (i + 1) / kSegments;
    Renderer2D::DrawLine(center + (u * std::cos(a0) + v * std::sin(a0)) * radius, center + (u * std::cos(a1) + v * std::sin(a1)) * radius,
                         color, -1);
    const float h = std::max(m_Brush.Hardness, 0.05f);
    Renderer2D::DrawLine(center + (u * std::cos(a0) + v * std::sin(a0)) * radius * h,
                         center + (u * std::cos(a1) + v * std::sin(a1)) * radius * h, inner, -1);
  }
}

bool MeshEditorPanel::SavePaint() {
  CE_PROFILE_FUNCTION();
  if (!m_Painter.IsReady() || m_PainterFor != m_Mesh)
    return false;
  // The textures paint through the mesh's UVs: unsaved UV edits are saved first (a model or a
  // primitive becomes a .catmesh of its own).
  if (m_Unsaved && !Save())
    return false;
  std::filesystem::path dir;
  std::string base;
  PaintPaths(dir, base);
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const std::filesystem::path colorPath = dir / (base + "_BaseColor.png"), mrPath = dir / (base + "_MetallicRoughness.png"),
                              normalPath = dir / (base + "_Normal.png");
  if (!m_Painter.SaveTextures(colorPath, mrPath, normalPath) || !m_Painter.SaveProject(dir / (base + ".catpaint"))) {
    CE_API_ERROR("Couldn't write the painted textures into '{}'", dir.generic_string());
    return false;
  }
  m_PainterFor = m_Mesh; // (Save may have made a new asset)
  m_Painter.MarkSaved();

  // The textures as assets (reloaded if they were already), and a material using them.
  auto am = Project::GetActive()->GetEditorAssetManager();
  auto assetFor = [&](const std::filesystem::path &source, const char *assetExtension) -> AssetHandle {
    std::filesystem::path asset = source;
    asset.replace_extension(assetExtension);
    AssetHandle handle = am->GetAssetHandle(Hash::GenerateFNVHash(std::filesystem::absolute(asset).generic_string()));
    if (handle)
      am->Reimport(handle);
    else
      handle = am->ImportNewAsset(source);
    return handle;
  };
  const AssetHandle colorTexture = assetFor(colorPath, ".cattextureasset");
  const AssetHandle mrTexture = assetFor(mrPath, ".cattextureasset");
  const AssetHandle normalTexture = m_Painter.HasHeight() ? assetFor(normalPath, ".cattextureasset") : AssetHandle(0);
  const std::filesystem::path materialPath = dir / (base + "_Painted.catmaterial");
  AssetHandle material = 0;
  if (std::filesystem::exists(materialPath, ec)) {
    std::filesystem::path asset = materialPath;
    asset.replace_extension(".catmaterialasset");
    material = am->GetAssetHandle(Hash::GenerateFNVHash(std::filesystem::absolute(asset).generic_string()));
  }
  if (!material)
    material = CreateNewMaterial(dir, base + "_Painted");
  if (Ref<Material> m = material ? AssetManager::GetAsset<Material>(material) : nullptr) {
    m->BaseColor = glm::vec4(1.0f);
    m->BaseColorTexture = colorTexture;
    m->MetallicRoughnessMap = mrTexture;
    m->NormalMap = normalTexture;
    m->Roughness = 1.0f;
    m->Metallic = 1.0f;
    am->MarkDirty(material); // (SaveAsset writes only assets marked dirty)
    am->SaveAsset(material);
    CE_API_INFO("Painted textures saved, with the material '{}' (put it on a Mesh Renderer using this mesh)",
                am->GetMetaData(material).AssetName);
  }
  return true;
}

void MeshEditorPanel::DrawPaintSidebar() {
  CE_PROFILE_FUNCTION();
  const float w = ImGui::GetContentRegionAvail().x;
  if (m_Painter.GetOverlap() > 0.02f) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(EditorTheme::Warning, "%.0f%% of the UVs overlap: painting one spot shows on another. Unwrap the mesh "
                                             "(Edit mode, UVs) first.",
                       m_Painter.GetOverlap() * 100.0f);
    ImGui::PopTextWrapPos();
    if (ImGui::Button("Smart UV Project Now", ImVec2(w, 0.0f)))
      ApplyUVOperation("Smart Project", [&](const auto &faces) { MeshUV::SmartProject(m_Poly, faces); });
  }

  ImGui::SeparatorText("Brush");
  ImGui::PushStyleColor(ImGuiCol_Button, m_Brush.Erase ? EditorTheme::Button : EditorTheme::Selection);
  if (ImGui::Button("Paint", ImVec2(w * 0.5f - 2.0f, 0.0f)))
    m_Brush.Erase = false;
  ImGui::PopStyleColor();
  ImGui::SameLine(0.0f, 4.0f);
  ImGui::PushStyleColor(ImGuiCol_Button, m_Brush.Erase ? EditorTheme::Selection : EditorTheme::Button);
  if (ImGui::Button("Erase (E)", ImVec2(-FLT_MIN, 0.0f)))
    m_Brush.Erase = true;
  ImGui::PopStyleColor();
  ImGuiDraw::Vec1("Size", m_Brush.Size, 1.0f, 2.0f, 2000.0f);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("In screen pixels ([ and ] change it)");
  ImGuiDraw::Vec1("Hardness", m_Brush.Hardness, 0.01f, 0.0f, 1.0f);
  ImGuiDraw::Vec1("Opacity", m_Brush.Opacity, 0.01f, 0.0f, 1.0f);
  ImGuiDraw::Vec1("Spacing", m_Brush.Spacing, 0.005f, 0.02f, 2.0f);
  ImGuiDraw::CheckBox("Mirror X", m_Brush.MirrorX);

  ImGui::SeparatorText("Material");
  ImGui::Checkbox("##PaintColor", &m_Brush.PaintColor);
  ImGui::SameLine();
  ImGui::BeginDisabled(!m_Brush.PaintColor);
  ImGui::ColorEdit3("Color", &m_Brush.Color.x, ImGuiColorEditFlags_NoInputs);
  ImGui::EndDisabled();
  ImGui::Checkbox("##PaintRoughness", &m_Brush.PaintRoughness);
  ImGui::SameLine();
  ImGui::BeginDisabled(!m_Brush.PaintRoughness);
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::SliderFloat("##Roughness", &m_Brush.Roughness, 0.0f, 1.0f, "Roughness %.2f");
  ImGui::EndDisabled();
  ImGui::Checkbox("##PaintMetallic", &m_Brush.PaintMetallic);
  ImGui::SameLine();
  ImGui::BeginDisabled(!m_Brush.PaintMetallic);
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::SliderFloat("##Metallic", &m_Brush.Metallic, 0.0f, 1.0f, "Metallic %.2f");
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Tick the channels the brush paints");
  ImGui::Checkbox("##PaintHeight", &m_Brush.PaintHeight);
  ImGui::SameLine();
  ImGui::BeginDisabled(!m_Brush.PaintHeight);
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::SliderFloat("##Height", &m_Brush.Height, -1.0f, 1.0f, m_Brush.Height < 0.0f ? "Height %.2f (dent)" : "Height %.2f (raise)");
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Bumps: raised or dented surface, saved as the normal map");

  DrawLayers();

  ImGui::SeparatorText("Stencil");
  ImGui::Checkbox("Use", &m_StencilOn);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("An image over the view: the brush only paints where it's bright.\n"
                      "Hold S: drag moves it, right-drag turns it, the wheel sizes it");
  if (m_StencilOn) {
    ImGuiDraw::TextureSlot("Image", "Bright paints, dark doesn't (its alpha too)", m_StencilTexture);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::SliderFloat("##StencilShow", &m_StencilShow, 0.0f, 1.0f, "Shown %.2f");
    ImGui::Checkbox("Tile", &m_StencilTile);
    ImGui::SameLine();
    ImGui::Checkbox("Invert", &m_StencilInvert);
    if (ImGui::SmallButton("Reset Placement")) {
      m_StencilCenter = glm::vec2(0.5f);
      m_StencilScale = 0.6f;
      m_StencilAngle = 0.0f;
    }
  }

  ImGui::SeparatorText("Fill");
  TexturePainter::Fill &fill = m_Painter.GetFill();
  ImGui::ColorEdit3("Base", &fill.Color.x, ImGuiColorEditFlags_NoInputs);
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::SliderFloat("##FillRoughness", &fill.Roughness, 0.0f, 1.0f, "Roughness %.2f");
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::SliderFloat("##FillMetallic", &fill.Metallic, 0.0f, 1.0f, "Metallic %.2f");
  if (ImGui::Button("Fill Everything", ImVec2(w, 0.0f)))
    m_Painter.FillAll(fill);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("The colour and material under every layer");

  ImGui::SeparatorText("Texture Set");
  ImGui::Text("%u x %u", m_Painter.GetResolution(), m_Painter.GetResolution());
  float bump = m_Painter.GetBumpStrength();
  ImGui::SetNextItemWidth(-FLT_MIN);
  if (ImGui::SliderFloat("##Bump", &bump, 0.0f, 8.0f, "Bump Strength %.2f"))
    m_Painter.SetBumpStrength(bump);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("How steep painted height makes the normal map");
  ImGui::SetNextItemWidth(w * 0.5f);
  const char *sizes[] = {"512", "1024", "2048", "4096"};
  int sizeIndex = m_PaintResolution <= 512 ? 0 : m_PaintResolution <= 1024 ? 1 : m_PaintResolution <= 2048 ? 2 : 3;
  if (ImGui::Combo("##Resolution", &sizeIndex, sizes, 4))
    m_PaintResolution = 512 << sizeIndex;
  ImGui::SameLine(0.0f, 4.0f);
  if (ImGui::Button("New", ImVec2(-FLT_MIN, 0.0f)))
    m_Painter.Create((uint32_t)m_PaintResolution, fill);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Start over at this resolution, filled");
  ImGui::BeginDisabled(!m_Painter.IsModified() && !m_Unsaved);
  if (ImGui::Button("Save Textures", ImVec2(w, 0.0f)))
    SavePaint();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("<Mesh>_BaseColor.png, <Mesh>_MetallicRoughness.png (and _Normal.png, with height) beside the\n"
                      "mesh, a <Mesh>_Painted material using them, and <Mesh>.catpaint (the layers) (Ctrl+S)");
  ImGui::Spacing();
  ImGui::BeginDisabled(!m_Painter.CanUndo());
  if (ImGui::Button("Undo", ImVec2(w * 0.5f - 2.0f, 0.0f)))
    m_Painter.Undo(false);
  ImGui::EndDisabled();
  ImGui::SameLine(0.0f, 4.0f);
  ImGui::BeginDisabled(!m_Painter.CanRedo());
  if (ImGui::Button("Redo", ImVec2(-FLT_MIN, 0.0f)))
    m_Painter.Undo(true);
  ImGui::EndDisabled();
}

// ---- Layers -----------------------------------------------------------------------------------------

void MeshEditorPanel::DrawLayers() {
  ImGui::SeparatorText("Layers");
  const auto &layers = m_Painter.GetLayers();
  const int active = m_Painter.GetActiveLayer();
  // Top first, as in Substance (and every image editor).
  if (ImGui::BeginChild("##Layers", ImVec2(0.0f, ImGui::GetFrameHeightWithSpacing() * std::clamp((float)layers.size(), 2.0f, 6.0f) + 4.0f),
                        ImGuiChildFlags_Borders)) {
    for (int i = (int)layers.size() - 1; i >= 0; --i) {
      ImGui::PushID(i);
      bool visible = layers[i].Visible;
      if (ImGui::Checkbox("##Visible", &visible))
        m_Painter.SetLayerVisible(i, visible);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("Show or hide the layer");
      ImGui::SameLine();
      char label[160];
      std::snprintf(label, sizeof(label), "%s%s", layers[i].Name.c_str(), layers[i].Opacity < 0.999f ? "  (faded)" : "");
      if (ImGui::Selectable(label, i == active, ImGuiSelectableFlags_AllowOverlap)) {
        m_Painter.SetActiveLayer(i);
        m_LayerName = layers[i].Name;
      }
      ImGui::PopID();
    }
  }
  ImGui::EndChild();
  const float w = ImGui::GetContentRegionAvail().x, quarter = (w - 12.0f) / 4.0f;
  if (ImGui::Button("Add", ImVec2(quarter, 0.0f))) {
    m_Painter.AddLayer();
    m_LayerName = m_Painter.GetLayers()[m_Painter.GetActiveLayer()].Name;
  }
  ImGui::SameLine(0.0f, 4.0f);
  ImGui::BeginDisabled(layers.size() <= 1);
  if (ImGui::Button("Delete", ImVec2(quarter, 0.0f)))
    m_Painter.DeleteLayer(active);
  ImGui::EndDisabled();
  ImGui::SameLine(0.0f, 4.0f);
  ImGui::BeginDisabled(active >= (int)layers.size() - 1);
  if (ImGui::Button("Up", ImVec2(quarter, 0.0f)))
    m_Painter.MoveLayer(active, +1);
  ImGui::EndDisabled();
  ImGui::SameLine(0.0f, 4.0f);
  ImGui::BeginDisabled(active <= 0);
  if (ImGui::Button("Down", ImVec2(-FLT_MIN, 0.0f)))
    m_Painter.MoveLayer(active, -1);
  ImGui::EndDisabled();

  const int current = m_Painter.GetActiveLayer();
  if (current >= 0 && current < (int)m_Painter.GetLayers().size()) {
    const auto &layer = m_Painter.GetLayers()[current];
    if (!ImGui::IsAnyItemActive() && m_LayerName != layer.Name && !ImGui::IsWindowFocused())
      m_LayerName = layer.Name;
    ImGui::SetNextItemWidth(-FLT_MIN);
    char name[128];
    std::snprintf(name, sizeof(name), "%s", m_LayerName.empty() ? layer.Name.c_str() : m_LayerName.c_str());
    if (ImGui::InputText("##LayerName", name, sizeof(name)))
      m_LayerName = name;
    if (ImGui::IsItemDeactivatedAfterEdit())
      m_Painter.RenameLayer(current, m_LayerName);
    float opacity = layer.Opacity;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderFloat("##LayerOpacity", &opacity, 0.0f, 1.0f, "Opacity %.2f"))
      m_Painter.SetLayerOpacity(current, opacity);
    if (ImGui::Button("Fill Layer", ImVec2(w * 0.5f - 2.0f, 0.0f)))
      m_Painter.FillLayer(m_Brush);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
      ImGui::SetTooltip("The whole layer at the brush's ticked channels");
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("Clear Layer", ImVec2(-FLT_MIN, 0.0f)))
      m_Painter.ClearLayer();
  }
}

// ---- Stencil ----------------------------------------------------------------------------------------

bool MeshEditorPanel::StencilReady() {
  if (!m_StencilOn || !m_StencilTexture)
    return false;
  if (m_StencilLoadedFor != m_StencilTexture) {
    m_StencilLoadedFor = m_StencilTexture;
    m_StencilImage = {};
    auto am = Project::GetActive()->GetEditorAssetManager();
    if (am->IsAssetHandleValid(m_StencilTexture) && am->GetAssetType(m_StencilTexture) == AssetType::Texture2D) {
      const auto path = std::filesystem::absolute(Project::GetAssetDirectory() / am->GetMetaData(m_StencilTexture).SourceFilePath);
      if (!ImageOps::Load(path, m_StencilImage, /*bottomFirst*/ false))
        CE_API_WARN("Stencil: couldn't read '{}'", path.generic_string());
    }
  }
  return !m_StencilImage.Empty();
}

float MeshEditorPanel::StencilAt(const glm::vec3 &point) const {
  glm::vec2 s;
  if (m_StencilImage.Empty() || !Project(point, s))
    return 0.0f;
  const float height = m_StencilScale * m_ViewSize.y;
  const float width = height * (float)m_StencilImage.Width / (float)m_StencilImage.Height;
  const glm::vec2 offset = s - (m_ViewMin + m_StencilCenter * m_ViewSize);
  const float c = std::cos(m_StencilAngle), sn = std::sin(m_StencilAngle);
  const glm::vec2 local(offset.x * c + offset.y * sn, -offset.x * sn + offset.y * c); // turned back
  float u = local.x / width + 0.5f, v = local.y / height + 0.5f;
  if (m_StencilTile) {
    u -= std::floor(u);
    v -= std::floor(v);
  } else if (u < 0.0f || v < 0.0f || u >= 1.0f || v >= 1.0f) {
    return m_StencilInvert ? 1.0f : 0.0f;
  }
  // Bilinear: brightness times alpha.
  const float fx = u * m_StencilImage.Width - 0.5f, fy = v * m_StencilImage.Height - 0.5f;
  const int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
  const float tx = fx - x0, ty = fy - y0;
  auto at = [&](int x, int y) {
    x = std::clamp(x, 0, (int)m_StencilImage.Width - 1);
    y = std::clamp(y, 0, (int)m_StencilImage.Height - 1);
    const uint8_t *p = m_StencilImage.At((uint32_t)x, (uint32_t)y);
    return (0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2]) / 255.0f * (p[3] / 255.0f);
  };
  const float value = glm::mix(glm::mix(at(x0, y0), at(x0 + 1, y0), tx), glm::mix(at(x0, y0 + 1), at(x0 + 1, y0 + 1), tx), ty);
  return m_StencilInvert ? 1.0f - value : value;
}

void MeshEditorPanel::HandleStencilInput(bool hovered) {
  ImGuiIO &io = ImGui::GetIO();
  m_StencilGrab = StencilReady() && !m_Painting && !io.WantTextInput && !io.KeyCtrl &&
                  (hovered || m_StencilGrab) && ImGui::IsKeyDown(ImGuiKey_S);
  if (!m_StencilGrab)
    return;
  if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
    m_StencilCenter += glm::vec2(io.MouseDelta.x, io.MouseDelta.y) / glm::max(m_ViewSize, glm::vec2(1.0f));
  if (ImGui::IsMouseDown(ImGuiMouseButton_Right))
    m_StencilAngle += io.MouseDelta.x * 0.01f;
  if (io.MouseWheel != 0.0f)
    m_StencilScale = std::clamp(m_StencilScale * std::pow(1.1f, io.MouseWheel), 0.02f, 20.0f);
}

void MeshEditorPanel::DrawStencil() {
  if (!StencilReady() || m_StencilShow <= 0.0f)
    return;
  auto am = Project::GetActive()->GetEditorAssetManager();
  Ref<Texture2D> texture = AssetManager::GetAsset<Texture2D>(m_StencilTexture);
  if (!texture)
    return;
  const float height = m_StencilScale * m_ViewSize.y;
  const float width = height * (float)m_StencilImage.Width / (float)m_StencilImage.Height;
  const glm::vec2 center = m_ViewMin + m_StencilCenter * m_ViewSize;
  const float c = std::cos(m_StencilAngle), sn = std::sin(m_StencilAngle);
  auto corner = [&](float u, float v) {
    const glm::vec2 local((u - 0.5f) * width, (v - 0.5f) * height);
    const glm::vec2 p = center + glm::vec2(local.x * c - local.y * sn, local.x * sn + local.y * c);
    return ImVec2(p.x, p.y);
  };
  ImDrawList *draw = ImGui::GetWindowDrawList();
  draw->PushClipRect(ImVec2(m_ViewMin.x, m_ViewMin.y), ImVec2(m_ViewMin.x + m_ViewSize.x, m_ViewMin.y + m_ViewSize.y), true);
  // (engine textures have their bottom row first: the image's top is v = 1)
  draw->AddImageQuad((ImTextureID)(uint64_t)texture->GetImGuiTextureID(), corner(0, 0), corner(1, 0), corner(1, 1), corner(0, 1),
                     ImVec2(0, 1), ImVec2(1, 1), ImVec2(1, 0), ImVec2(0, 0), ImGui::GetColorU32(ImVec4(1, 1, 1, m_StencilShow)));
  draw->AddPolyline(std::array<ImVec2, 4>{corner(0, 0), corner(1, 0), corner(1, 1), corner(0, 1)}.data(), 4,
                    m_StencilGrab ? IM_COL32(255, 200, 60, 220) : IM_COL32(255, 255, 255, 70), ImDrawFlags_Closed, 1.0f);
  draw->PopClipRect();
  (void)am;
}

} // namespace CatEngine
