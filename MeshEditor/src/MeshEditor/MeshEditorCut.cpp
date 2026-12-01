#include "cepch.h" // IWYU pragma: keep

#include "MeshEditor/MeshEditorPanel.h"
#include "MeshEditor/MeshOpsCut.h"

#include <imgui.h>

// The Mesh Editor's cut tools (as in Blender): loop cut (Ctrl+R), bevel (Ctrl+B), knife (K).
namespace CatEngine {

namespace {

const ImU32 kPreview = IM_COL32(255, 220, 60, 255);
const ImU32 kKnife = IM_COL32(120, 255, 140, 255);

// How far along a -> b (0..1) the point nearest p is, and how far p is from it.
float AlongSegment(const glm::vec2 &p, const glm::vec2 &a, const glm::vec2 &b, float &distance) {
  const glm::vec2 ab = b - a;
  const float length2 = glm::dot(ab, ab);
  const float t = length2 > 1e-6f ? std::clamp(glm::dot(p - a, ab) / length2, 0.0f, 1.0f) : 0.0f;
  distance = glm::length(p - (a + ab * t));
  return t;
}

} // namespace

bool MeshEditorPanel::EdgeUnderMouse(const glm::vec2 &mouse, uint32_t &a, uint32_t &b, float &t) const {
  std::vector<std::tuple<float, uint32_t, uint32_t, float>> near;
  for (const auto &[x, y] : MeshOps::Edges(m_Poly)) {
    glm::vec2 sx, sy;
    if (!Project(m_Poly.Positions[x], sx) || !Project(m_Poly.Positions[y], sy))
      continue;
    float distance;
    const float along = AlongSegment(mouse, sx, sy, distance);
    if (distance < 24.0f)
      near.push_back({distance, x, y, along});
  }
  std::sort(near.begin(), near.end());
  for (const auto &[distance, x, y, along] : near)
    if (IsVisible(glm::mix(m_Poly.Positions[x], m_Poly.Positions[y], along))) {
      a = x;
      b = y;
      t = along;
      return true;
    }
  return false;
}

void MeshEditorPanel::StartCutTool(CutTool tool, const glm::vec2 &mouse) {
  if (m_Tool != Tool::None)
    return;
  m_ToolBefore.reset();
  m_LoopHover = m_LoopSliding = false;
  m_KnifePoints.clear();
  switch (tool) {
  case CutTool::LoopCut:
    m_Tool = Tool::LoopCut;
    break;
  case CutTool::Knife:
    m_Tool = Tool::Knife;
    break;
  case CutTool::Bevel:
    m_BevelMax = MeshOps::MaxBevelWidth(m_Poly, m_Selection);
    if (m_BevelMax <= 0.0f) {
      CE_API_WARN("Bevel: select the edges to bevel first (edges with a face on each side).");
      return;
    }
    m_ToolBefore = Snapshot{m_Poly, m_Selection};
    m_ToolBase = m_Poly;
    m_Pivot = MeshOps::SelectionCenter(m_Poly, m_Selection);
    m_ToolStartMouse = mouse;
    m_BevelWidth = 0.0f;
    m_Tool = Tool::Bevel;
    break;
  }
}

void MeshEditorPanel::UpdateBevel(const glm::vec2 &mouse) {
  glm::vec2 pivot;
  if (!Project(m_Pivot, pivot))
    pivot = m_ViewMin + m_ViewSize * 0.5f;
  // Moving away from the selection widens it (in world units at the selection's depth).
  const glm::vec3 eye = EyePosition();
  const float depth = std::max(glm::dot(m_Pivot - eye, glm::normalize(m_Target - eye)), 1e-4f);
  const float unitsPerPixel = 2.0f * depth * std::tan(glm::radians(kFov * 0.5f)) / m_ViewSize.y;
  const float moved = glm::length(mouse - pivot) - glm::length(m_ToolStartMouse - pivot);
  m_BevelWidth = std::clamp(moved * unitsPerPixel, 0.0f, m_BevelMax);
  m_Poly = m_ToolBase;
  m_Selection = m_ToolBefore->Selection;
  if (m_BevelWidth > 1e-6f)
    MeshOps::BevelEdges(m_Poly, m_Selection, m_BevelWidth);
  OnMeshChanged();
}

void MeshEditorPanel::ApplyKnife(bool throughEverything) {
  CE_PROFILE_FUNCTION();
  const std::vector<glm::vec2> points = std::move(m_KnifePoints);
  m_KnifePoints.clear();
  m_Tool = Tool::None;
  if (points.size() < 2)
    return;
  Snapshot before{m_Poly, m_Selection};
  const glm::vec3 eye = EyePosition();
  int cut = 0;
  MeshOps::Selection made(m_Poly.Positions.size(), false);
  for (size_t k = 0; k + 1 < points.size(); ++k) {
    const glm::vec2 p0 = points[k], p1 = points[k + 1];
    if (glm::length(p1 - p0) < 2.0f)
      continue;
    // The plane through the eye and both points on screen.
    glm::vec3 o0, d0, o1, d1;
    MouseRay(p0, o0, d0);
    MouseRay(p1, o1, d1);
    const glm::vec3 normal = glm::cross(d0, d1);
    const glm::vec2 segment = p1 - p0;
    auto allowed = [&](const glm::vec3 &p) {
      glm::vec2 s;
      if (!Project(p, s))
        return false;
      const float u = glm::dot(s - p0, segment) / glm::dot(segment, segment);
      return u >= -0.002f && u <= 1.002f && (throughEverything || IsVisible(p));
    };
    MeshOps::Selection selection = m_Selection;
    const int faces = MeshOps::KnifeCut(m_Poly, selection, eye, normal, allowed);
    if (faces > 0) {
      cut += faces;
      made.resize(m_Poly.Positions.size(), false);
      for (size_t v = 0; v < selection.size(); ++v)
        if (selection[v])
          made[v] = true;
    }
  }
  if (cut == 0) {
    CE_API_WARN("Knife: the line didn't cross a face from edge to edge (each face needs to be cut right across).");
    return;
  }
  m_Selection = std::move(made);
  m_Selection.resize(m_Poly.Positions.size(), false);
  m_UndoStack.push_back(std::move(before));
  m_RedoStack.clear();
  OnMeshChanged();
}

bool MeshEditorPanel::HandleCutKeys(const glm::vec2 &mouse) {
  if (m_Tool != Tool::LoopCut && m_Tool != Tool::Bevel && m_Tool != Tool::Knife)
    return false;
  auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };
  const bool enter = pressed(ImGuiKey_Enter) || pressed(ImGuiKey_KeypadEnter) || (m_Tool == Tool::Knife && pressed(ImGuiKey_Space));
  if (pressed(ImGuiKey_Escape)) {
    EndTool(false);
    m_LoopSliding = m_LoopHover = false;
    m_KnifePoints.clear();
  } else if (m_Tool == Tool::Knife) {
    if (enter)
      ApplyKnife(ImGui::GetIO().KeyShift);
    else if (pressed(ImGuiKey_Backspace) && !m_KnifePoints.empty())
      m_KnifePoints.pop_back();
  } else if (enter && (m_Tool == Tool::Bevel || m_LoopSliding)) {
    EndTool(true);
    m_LoopSliding = false;
  }
  (void)mouse;
  return true;
}

bool MeshEditorPanel::HandleCutInput(bool hovered, const glm::vec2 &mouse) {
  if (m_Tool != Tool::LoopCut && m_Tool != Tool::Bevel && m_Tool != Tool::Knife)
    return false;
  const bool click = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::GetIO().KeyAlt;
  const bool cancel = ImGui::IsMouseClicked(ImGuiMouseButton_Right);

  if (m_Tool == Tool::LoopCut) {
    if (!m_LoopSliding) {
      m_LoopHover = hovered && EdgeUnderMouse(mouse, m_LoopA, m_LoopB, m_LoopT);
      if (click && m_LoopHover) {
        // Cut now; from the next frame the mouse slides it (this click doesn't confirm it).
        m_ToolBefore = Snapshot{m_Poly, m_Selection};
        m_ToolBase = m_Poly;
        m_LoopSliding = true;
        m_Poly = m_ToolBase;
        MeshOps::LoopCut(m_Poly, m_Selection, m_LoopA, m_LoopB, std::clamp(m_LoopT, 0.02f, 0.98f));
        OnMeshChanged();
      } else if (cancel) {
        EndTool(false);
        m_LoopHover = false;
      }
      return true;
    }
    // Sliding: where the mouse is along the edge it started from.
    glm::vec2 sa, sb;
    float distance, t = 0.5f;
    if (Project(m_ToolBase.Positions[m_LoopA], sa) && Project(m_ToolBase.Positions[m_LoopB], sb))
      t = AlongSegment(mouse, sa, sb, distance);
    m_LoopT = std::clamp(t, 0.02f, 0.98f);
    m_Poly = m_ToolBase;
    m_Selection = m_ToolBefore->Selection;
    MeshOps::LoopCut(m_Poly, m_Selection, m_LoopA, m_LoopB, m_LoopT);
    OnMeshChanged();
    if (click) {
      EndTool(true);
      m_LoopSliding = false;
    } else if (cancel) {
      EndTool(false);
      m_LoopSliding = false;
    }
    return true;
  }

  if (m_Tool == Tool::Bevel) {
    UpdateBevel(mouse);
    if (click) {
      EndTool(true);
    } else if (cancel) {
      EndTool(false);
    }
    return true;
  }

  // Knife
  if (click)
    m_KnifePoints.push_back(mouse);
  else if (cancel) {
    m_KnifePoints.clear();
    m_Tool = Tool::None;
  }
  return true;
}

void MeshEditorPanel::DrawCutOverlay(const glm::vec2 &mouse) {
  ImDrawList *draw = ImGui::GetWindowDrawList();
  auto line = [&](const glm::vec3 &a, const glm::vec3 &b, ImU32 color, float thickness) {
    glm::vec2 sa, sb;
    if (Project(a, sa) && Project(b, sb))
      draw->AddLine(ImVec2(sa.x, sa.y), ImVec2(sb.x, sb.y), color, thickness);
  };
  if (m_Tool == Tool::LoopCut && m_LoopHover && !m_LoopSliding) {
    for (const auto &[a, b] : MeshOps::LoopCutPreview(m_Poly, m_LoopA, m_LoopB, 0.5f))
      line(a, b, kPreview, 2.0f);
    line(m_Poly.Positions[m_LoopA], m_Poly.Positions[m_LoopB], IM_COL32(255, 255, 255, 160), 3.0f);
  } else if (m_Tool == Tool::Bevel) {
    glm::vec2 pivot;
    if (Project(m_Pivot, pivot))
      draw->AddLine(ImVec2(pivot.x, pivot.y), ImVec2(mouse.x, mouse.y), IM_COL32(255, 255, 255, 90), 1.0f);
  } else if (m_Tool == Tool::Knife) {
    for (size_t i = 0; i < m_KnifePoints.size(); ++i) {
      const ImVec2 p(m_KnifePoints[i].x, m_KnifePoints[i].y);
      draw->AddCircleFilled(p, 4.0f, kKnife);
      if (i + 1 < m_KnifePoints.size())
        draw->AddLine(p, ImVec2(m_KnifePoints[i + 1].x, m_KnifePoints[i + 1].y), kKnife, 2.0f);
    }
    if (!m_KnifePoints.empty())
      draw->AddLine(ImVec2(m_KnifePoints.back().x, m_KnifePoints.back().y), ImVec2(mouse.x, mouse.y), IM_COL32(120, 255, 140, 130), 1.5f);
    draw->AddCircle(ImVec2(mouse.x, mouse.y), 5.0f, kKnife);
  }
}

} // namespace CatEngine
