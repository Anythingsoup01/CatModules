#include "cepch.h" // IWYU pragma: keep

#include "MeshEditor/MeshEditorPanel.h"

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
#include <imgui.h>
#include <imgui_internal.h>
#include <yaml-cpp/yaml.h>

namespace CatEngine {

namespace {
constexpr const char *kPanelID = "MeshEditorPanel";
constexpr size_t kMaxWireframeEdges = 400000; // more than this is a blur anyway
} // namespace

void MeshEditorPanel::Open(AssetHandle mesh) {
  CE_PROFILE_FUNCTION();
  auto panel = PanelManager::Get().GetPanel<MeshEditorPanel>(kPanelID);
  if (!panel)
    return;
  if (panel->m_Mesh != mesh)
    panel->m_FramePending = true;
  panel->m_Mesh = mesh;
  PanelData &data = PanelManager::Get().GetPanelData(kPanelID);
  if (!data.IsOpen)
    panel->m_DockToViewport = true;
  panel->m_FocusPending = true;
  data.IsOpen = true;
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
  m_Distance = radius / std::sin(glm::radians(20.0f)); // fits the 40-degree view
}

const std::vector<std::pair<uint32_t, uint32_t>> &MeshEditorPanel::Edges(const Ref<Mesh> &mesh) {
  CE_PROFILE_FUNCTION();
  const auto &indices = mesh->GetIndices();
  if (m_EdgesFor == mesh.get() && m_EdgesIndexCount == indices.size())
    return m_Edges;
  m_EdgesFor = mesh.get();
  m_EdgesIndexCount = indices.size();
  m_Edges.clear();
  // Each edge once (the two triangles sharing it would draw it twice).
  std::unordered_set<uint64_t> seen;
  for (size_t i = 0; i + 2 < indices.size() && m_Edges.size() < kMaxWireframeEdges; i += 3)
    for (int k = 0; k < 3; ++k) {
      uint32_t a = indices[i + k], b = indices[i + (k + 1) % 3];
      if (a > b)
        std::swap(a, b);
      if (seen.insert(((uint64_t)a << 32) | b).second)
        m_Edges.emplace_back(a, b);
    }
  return m_Edges;
}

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
  Ref<Mesh> mesh = MeshLibrary::Get(m_Mesh);
  if (mesh) {
    title += " - ";
    title += MeshLibrary::IsPrimitive(m_Mesh) ? MeshLibrary::GetPrimitiveName(MeshLibrary::GetPrimitive(m_Mesh))
                                              : Project::GetActive()->GetEditorAssetManager()->GetMetaData(m_Mesh).AssetName;
  }
  title += "###MeshEditor";
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 4.0f));
  const bool visible = ImGui::Begin(title.c_str(), &isOpen, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar();
  if (focus) {
    ImGuiWindow *window = ImGui::GetCurrentWindow();
    if (window->DockNode && window->DockNode->TabBar)
      window->DockNode->TabBar->NextSelectedTabId = window->TabId;
    m_FocusPending = false;
  }
  if (!visible) {
    ImGui::End();
    return;
  }

  DrawToolbar();
  mesh = MeshLibrary::Get(m_Mesh);
  if (!mesh) {
    ImGui::Spacing();
    ImGui::TextDisabled("No mesh open.");
    ImGui::TextDisabled("Double-click a mesh in the Assets panel, or pick one above.");
    ImGui::End();
    return;
  }
  if (m_FramePending) {
    Frame(mesh);
    m_FramePending = false;
  }

  const float sidebarW = 240.0f;
  if (ImGui::BeginChild("##View", ImVec2(-sidebarW - 6.0f, 0.0f), ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    DrawViewport(mesh);
  ImGui::EndChild();
  ImGui::SameLine();
  if (ImGui::BeginChild("##Sidebar", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders))
    DrawSidebar(mesh);
  ImGui::EndChild();
  ImGui::End();
}

void MeshEditorPanel::DrawToolbar() {
  CE_PROFILE_FUNCTION();
  auto am = Project::GetActive()->GetEditorAssetManager();
  std::string name = "None";
  if (MeshLibrary::IsPrimitive(m_Mesh))
    name = MeshLibrary::GetPrimitiveName(MeshLibrary::GetPrimitive(m_Mesh));
  else if (m_Mesh && am->IsAssetHandleValid(m_Mesh))
    name = am->GetMetaData(m_Mesh).AssetName;
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Mesh");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(220.0f);
  if (ImGui::BeginCombo("##Mesh", name.c_str(), ImGuiComboFlags_HeightLarge)) {
    auto pick = [&](const char *label, AssetHandle h) {
      ImGui::PushID((int)(uint64_t)h);
      if (ImGui::Selectable(label, m_Mesh == h) && m_Mesh != h) {
        m_Mesh = h;
        m_FramePending = true;
      }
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

  ImGui::SameLine(0.0f, 16.0f);
  int shading = (int)m_Shading;
  ImGui::SetNextItemWidth(110.0f);
  if (ImGui::Combo("##Shading", &shading, "Materials\0Clay\0"))
    m_Shading = (Shading)shading;
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Materials: as it looks in the scene. Clay: one plain colour, to judge the shape.");
  ImGui::SameLine();
  ImGui::Checkbox("Wireframe", &m_Wireframe);
  ImGui::SameLine();
  ImGui::Checkbox("Grid", &m_Grid);
  ImGui::SameLine();
  ImGui::Checkbox("Bounds", &m_Bounds);
  ImGui::SameLine(0.0f, 16.0f);
  if (ImGui::Button("Frame"))
    m_FramePending = true;
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Fit the mesh in the view (F)");
}

void MeshEditorPanel::DrawViewport(const Ref<Mesh> &mesh) {
  CE_PROFILE_FUNCTION();
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const uint32_t width = (uint32_t)std::max(avail.x, 16.0f), height = (uint32_t)std::max(avail.y, 16.0f);
  Render(mesh, width, height);
  ImGui::Image((ImTextureID)(uint64_t)m_Framebuffer->GetColorAttachmentImGuiID(0), ImVec2((float)width, (float)height),
               ImVec2(0, 1), ImVec2(1, 0));

  // The camera: orbit, pan, zoom, frame.
  m_ViewHovered = ImGui::IsItemHovered();
  ImGuiIO &io = ImGui::GetIO();
  if (m_ViewHovered) {
    if (io.MouseWheel != 0.0f)
      m_Distance = std::clamp(m_Distance * std::pow(0.88f, io.MouseWheel), 0.001f, 1e6f);
    if (ImGui::IsKeyPressed(ImGuiKey_F, false) && !io.WantTextInput)
      m_FramePending = true;
  }
  const bool dragging = ImGui::IsItemActive() || (m_ViewHovered && (ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
                                                                   ImGui::IsMouseDown(ImGuiMouseButton_Middle)));
  if (dragging && (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f)) {
    const bool pan = ImGui::IsMouseDown(ImGuiMouseButton_Right) || (io.KeyShift && ImGui::IsMouseDown(ImGuiMouseButton_Left)) ||
                     (io.KeyShift && ImGui::IsMouseDown(ImGuiMouseButton_Middle));
    if (pan) {
      // Moves what's under the cursor with it, at the target's distance.
      const glm::vec3 forward = glm::normalize(m_Target - EyePosition());
      const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f)));
      const glm::vec3 up = glm::cross(right, forward);
      const float unitsPerPixel = 2.0f * m_Distance * std::tan(glm::radians(20.0f)) / (float)height;
      m_Target += (-right * io.MouseDelta.x + up * io.MouseDelta.y) * unitsPerPixel;
    } else {
      m_Yaw -= io.MouseDelta.x * 0.008f;
      m_Pitch = std::clamp(m_Pitch + io.MouseDelta.y * 0.008f, -1.55f, 1.55f);
    }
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
  const glm::mat4 view = glm::lookAt(eye, m_Target, glm::vec3(0.0f, 1.0f, 0.0f));
  const float aspect = (float)width / (float)height;
  const glm::mat4 projection = glm::perspective(glm::radians(40.0f), aspect, m_Distance * 0.01f, m_Distance * 100.0f);
  const glm::mat4 viewProjection = projection * view;

  m_Framebuffer->Bind();
  RenderCommand::SetViewport(0, 0, width, height);
  RenderCommand::Clear({0.13f, 0.135f, 0.15f, 1.0f});

  // The mesh, lit from over the viewer's shoulder (whichever way the view turns).
  LightEnvironment lights = LightEnvironment::Default();
  const glm::vec3 right(view[0][0], view[1][0], view[2][0]);
  lights.Directional->Direction = glm::normalize(m_Target - eye - right * (0.5f * m_Distance) - glm::vec3(0.0f, 0.7f * m_Distance, 0.0f));
  Renderer3D::BeginScene(viewProjection, eye, lights);
  // Its own materials, or clay; the hovered submesh picked out in orange.
  const auto &submeshes = mesh->GetSubMeshes();
  std::vector<SurfaceMaterial> surfaces;
  for (int i = 0; i < (int)submeshes.size(); ++i) {
    SurfaceMaterial surface = SurfaceMaterial::From(mesh->GetMaterials()[submeshes[i].MaterialIndex]);
    if (m_Shading == Shading::Clay) {
      surface = SurfaceMaterial{};
      surface.Color = glm::vec4(0.72f, 0.70f, 0.68f, 1.0f);
      surface.Roughness = 0.7f;
    }
    if (i == m_HoveredSubMesh) {
      surface.Color = glm::vec4(1.0f, 0.62f, 0.18f, 1.0f);
      surface.Texture = nullptr;
    }
    surfaces.push_back(surface);
  }
  Renderer3D::DrawMesh(glm::mat4(1.0f), mesh, surfaces);
  Renderer3D::EndScene();

  // Overlays: depth-tested against the mesh, not writing depth.
  RenderCommand::SetDepthTest(true);
  RenderCommand::SetDepthWrite(false);
  Renderer2D::BeginScene(Camera(projection), glm::inverse(view));
  if (m_Grid) {
    // A floor grid under the mesh, spaced to its size.
    const float extent = std::max(m_Distance * 2.0f, 1.0f);
    const float step = std::pow(10.0f, std::floor(std::log10(extent / 10.0f)));
    const float y = mesh->GetBoundsMin().y - 0.0005f * m_Distance;
    const int lines = (int)std::ceil(extent / step);
    const float cx = std::round(m_Target.x / step) * step, cz = std::round(m_Target.z / step) * step;
    for (int i = -lines; i <= lines; ++i) {
      const float major = (i + (int)std::round(cx / step)) % 10 == 0 ? 0.35f : 0.22f;
      Renderer2D::DrawLine({cx + i * step, y, cz - lines * step}, {cx + i * step, y, cz + lines * step}, glm::vec4(glm::vec3(major), 1.0f), -1);
    }
    for (int i = -lines; i <= lines; ++i) {
      const float major = (i + (int)std::round(cz / step)) % 10 == 0 ? 0.35f : 0.22f;
      Renderer2D::DrawLine({cx - lines * step, y, cz + i * step}, {cx + lines * step, y, cz + i * step}, glm::vec4(glm::vec3(major), 1.0f), -1);
    }
  }
  if (m_Wireframe) {
    // Pulled a hair toward the eye, so the lines win against the faces they lie on.
    const auto &vertices = mesh->GetVertices();
    auto lift = [&](const glm::vec3 &p) { return p + (eye - p) * 0.0025f; };
    const glm::vec4 color(0.05f, 0.05f, 0.06f, 0.9f);
    for (const auto &[a, b] : Edges(mesh))
      Renderer2D::DrawLine(lift(vertices[a].Position), lift(vertices[b].Position), color, -1);
  }
  if (m_Bounds) {
    const glm::vec3 lo = mesh->GetBoundsMin(), hi = mesh->GetBoundsMax();
    auto corner = [&](int c) { return glm::vec3(c & 1 ? hi.x : lo.x, c & 2 ? hi.y : lo.y, c & 4 ? hi.z : lo.z); };
    const glm::vec4 color(0.35f, 0.8f, 1.0f, 1.0f);
    for (int c = 0; c < 8; ++c)
      for (int bit : {1, 2, 4})
        if (!(c & bit))
          Renderer2D::DrawLine(corner(c), corner(c | bit), color, -1);
  }
  Renderer2D::EndScene();
  RenderCommand::SetDepthWrite(true);
  RenderCommand::SetDepthTest(false);
  m_Framebuffer->Unbind();
}

void MeshEditorPanel::DrawSidebar(const Ref<Mesh> &mesh) {
  CE_PROFILE_FUNCTION();
  ImGui::SeparatorText("Mesh");
  ImGui::Text("%u triangles", mesh->GetTriangleCount());
  ImGui::Text("%zu vertices", mesh->GetVertices().size());
  const glm::vec3 size = mesh->GetBoundsMax() - mesh->GetBoundsMin();
  ImGui::Text("Size %.3g x %.3g x %.3g", size.x, size.y, size.z);
  if (m_Wireframe && Edges(mesh).size() >= kMaxWireframeEdges)
    ImGui::TextColored(EditorTheme::Warning, "Wireframe: the first %zu edges", kMaxWireframeEdges);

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

  ImGui::SeparatorText("View");
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextDisabled("Drag to orbit, right-drag (or Shift+drag) to pan, the wheel zooms, F frames.");
  ImGui::PopTextWrapPos();
}

} // namespace CatEngine
