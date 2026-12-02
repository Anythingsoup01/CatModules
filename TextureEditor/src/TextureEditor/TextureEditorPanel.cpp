#include "cepch.h" // IWYU pragma: keep

#include "TextureEditor/TextureEditorPanel.h"

#include "CatEngine/AssetManager/AssetManager.h"
#include "CatEngine/Core/Buffer.h"
#include "CatEngine/Core/Formatter.h"
#include "CatEngine/Core/Hash.h"
#include "CatEngine/Editor/ImGui/CEImGui.h"
#include "CatEngine/Editor/PanelManager.h"
#include "CatEngine/FileDialog/FileDialog.h"
#include "CatEngine/Project/Project.h"
#include "CatEngine/Renderer/Material.h"
#include "CatEngine/Renderer/Mesh.h"
#include "CatEngine/Renderer/RenderCommand.h"
#include "CatEngine/Renderer/Renderer3D.h"

#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <yaml-cpp/yaml.h>

namespace CatEngine {

namespace {

constexpr const char *kPanelID = "TextureEditorPanel";
constexpr const char *kWindowName = "###TextureEditor";
constexpr uint32_t kPreviewSide = 512; // the maps' size while a slider moves
constexpr uint32_t kMaxSide = 4096;
int s_ShownFrame = -10;

const char *kViewNames[] = {"Source", "Height", "Normal", "Metallic / Roughness", "Occlusion", "Emission"};
const char *kViewSuffix[] = {"", "_Height", "_Normal", "_MetallicRoughness", "_Occlusion", "_Emission"};

AssetHandle ImportOrReimport(const std::filesystem::path &source) {
  auto am = Project::GetActive()->GetEditorAssetManager();
  std::filesystem::path asset = source;
  asset.replace_extension(".cattextureasset");
  AssetHandle handle = am->GetAssetHandle(Hash::GenerateFNVHash(std::filesystem::absolute(asset).generic_string()));
  if (handle)
    am->Reimport(handle);
  else
    handle = am->ImportNewAsset(source);
  return handle;
}

} // namespace

// ---- Opening ------------------------------------------------------------------------------------------

void TextureEditorPanel::Open(AssetHandle texture) {
  auto panel = PanelManager::Get().GetPanel<TextureEditorPanel>(kPanelID);
  if (!panel)
    return;
  if (panel->m_Texture != texture && panel->m_SourceUnsaved) {
    panel->m_PendingOpen = texture; // (asks first: Save, Discard or Cancel)
  } else if (panel->m_Texture != texture) {
    panel->m_Texture = texture;
    panel->m_Settings = {};
    panel->m_Zoom = 1.0f;
    panel->m_Pan = glm::vec2(0.0f);
  }
  PanelData &data = PanelManager::Get().GetPanelData(kPanelID);
  if (!data.IsOpen)
    panel->m_DockToViewport = true;
  panel->m_FocusPending = true;
  data.IsOpen = true;
}

bool TextureEditorPanel::IsShowing() { return s_ShownFrame >= ImGui::GetFrameCount() - 1; }

bool TextureEditorPanel::IsFocused() {
  ImGuiContext *ctx = ImGui::GetCurrentContext();
  if (!ctx || !ctx->NavWindow)
    return false;
  ImGuiWindow *window = ImGui::FindWindowByName(kWindowName);
  return window && window->WasActive && ctx->NavWindow->RootWindow == window->RootWindow;
}

void TextureEditorPanel::SaveState(YAML::Emitter &out) const {
  out << YAML::Key << "Texture" << YAML::Value << m_Texture;
  out << YAML::Key << "View" << YAML::Value << (int)m_View;
  out << YAML::Key << "PreviewShape" << YAML::Value << m_PreviewShape;
}

void TextureEditorPanel::LoadState(const YAML::Node &state) {
  m_Texture = state["Texture"].as<AssetHandle>(AssetHandle(0));
  m_View = (View)std::clamp(state["View"].as<int>(2), 0, (int)View::Count - 1);
  m_PreviewShape = std::clamp(state["PreviewShape"].as<int>(0), 0, 2);
}

// ---- The maps ---------------------------------------------------------------------------------------

bool TextureEditorPanel::LoadSource() {
  if (m_LoadedFor == m_Texture)
    return !m_Source.Empty();
  m_LoadedFor = m_Texture;
  m_Source = m_SourcePreview = {};
  m_Maps = {};
  m_Unsaved = false;
  for (auto &gpu : m_Gpu)
    gpu.reset();
  auto am = Project::GetActive()->GetEditorAssetManager();
  if (!m_Texture || !am->IsAssetHandleValid(m_Texture) || am->GetAssetType(m_Texture) != AssetType::Texture2D)
    return false;
  const auto path = std::filesystem::absolute(Project::GetAssetDirectory() / am->GetMetaData(m_Texture).SourceFilePath);
  if (!ImageOps::Load(path, m_Source, /*bottomFirst*/ true)) {
    CE_API_ERROR("Texture Editor: couldn't read '{}'", path.generic_string());
    return false;
  }
  m_Source = ImageOps::Shrink(m_Source, kMaxSide);
  m_SourcePreview = ImageOps::Shrink(m_Source, kPreviewSide);
  m_Canvas.Forget();
  m_SourceUnsaved = false;
  // One colour all over (made blank to paint on): straight to painting.
  bool blank = true;
  for (size_t i = 4; i < m_Source.Pixels.size() && blank; i += 4)
    blank = std::memcmp(&m_Source.Pixels[i], &m_Source.Pixels[0], 4) == 0;
  m_Mode = blank ? Mode::Paint : Mode::Maps;

  m_Dirty = true;
  return true;
}

void TextureEditorPanel::Regenerate(bool full) {
  CE_PROFILE_FUNCTION();
  m_Maps = TextureMaps::Generate(full ? m_Source : m_SourcePreview, m_Settings);
  m_MapsFull = full;
  m_Dirty = false;
  Upload();
}

const ImageOps::Image *TextureEditorPanel::MapFor(View view) const {
  switch (view) {
  case View::Source: return &m_Source;
  case View::Height: return &m_Maps.Height;
  case View::Normal: return &m_Maps.Normal;
  case View::MetallicRoughness: return &m_Maps.MetallicRoughness;
  case View::Occlusion: return &m_Maps.Occlusion;
  case View::Emission: return &m_Maps.Emission;
  default: return nullptr;
  }
}

void TextureEditorPanel::Upload() {
  CE_PROFILE_FUNCTION();
  for (int v = 0; v < (int)View::Count; ++v) {
    const ImageOps::Image *image = MapFor((View)v);
    if (!image || image->Empty()) {
      m_Gpu[v].reset();
      continue;
    }
    Ref<Texture2D> &gpu = m_Gpu[v];
    if (!gpu || gpu->GetWidth() != image->Width || gpu->GetHeight() != image->Height) {
      TextureSpecification spec;
      spec.Width = image->Width;
      spec.Height = image->Height;
      spec.Format = ImageFormat::RGBA8;
      spec.MinFilter = spec.MagFilter = TextureParameter::Linear;
      spec.WrapOption = TextureWrapParameter::Repeat;
      spec.GenerateMips = false;
      gpu = Texture2D::Create(spec);
    } else if (v == (int)View::Source && !m_SourceUploadPending) {
      continue; // (the source changes only by painting)
    }
    Buffer data(const_cast<uint8_t *>(image->Pixels.data()), image->Pixels.size());
    gpu->SetData(data);
    data.Release();
  }
}

bool TextureEditorPanel::SaveMaps(bool makeMaterial) {
  CE_PROFILE_FUNCTION();
  if (m_Source.Empty())
    return false;
  if (!m_MapsFull || m_Dirty)
    Regenerate(true);
  auto am = Project::GetActive()->GetEditorAssetManager();
  const auto &meta = am->GetMetaData(m_Texture);
  const std::filesystem::path source = std::filesystem::absolute(Project::GetAssetDirectory() / meta.SourceFilePath);
  const std::filesystem::path dir = source.parent_path();
  const std::string base = source.stem().string();
  AssetHandle handles[(int)View::Count] = {};
  int written = 0;
  for (int v = 1; v < (int)View::Count; ++v) {
    const ImageOps::Image *image = MapFor((View)v);
    const std::filesystem::path stale = dir / (base + kViewSuffix[v] + ".png");
    if (!image || image->Empty()) {
      // A map turned off: one saved before goes (else materials would still find it, e.g. an
      // emission map making them glow).
      std::error_code ec;
      if (std::filesystem::exists(stale, ec)) {
        std::filesystem::path asset = stale;
        asset.replace_extension(".cattextureasset");
        if (AssetHandle old = am->GetAssetHandle(Hash::GenerateFNVHash(std::filesystem::absolute(asset).generic_string())))
          am->DeleteAsset(old); // (its asset file; the image is ours to remove too: this editor made it)
        std::filesystem::remove(stale, ec);
        CE_API_INFO("Texture Editor: removed '{}' (that map is off)", stale.filename().string());
      }
      continue;
    }
    const std::filesystem::path path = dir / (base + kViewSuffix[v] + ".png");
    if (!ImageOps::SavePNG(path, *image, /*bottomFirst*/ true)) {
      CE_API_ERROR("Texture Editor: couldn't write '{}'", path.generic_string());
      return false;
    }
    handles[v] = ImportOrReimport(path);
    ++written;
  }
  m_Unsaved = false;
  CE_API_INFO("Texture Editor: {} map(s) saved beside '{}'", written, source.filename().string());
  if (!makeMaterial)
    return true;

  // Beside the texture's asset (what the Assets panel shows: its image may be in another folder).
  const std::filesystem::path materialDir = std::filesystem::absolute(Project::GetAssetDirectory() / meta.FilePath).parent_path();
  const std::filesystem::path materialPath = materialDir / (base + "_Material.catmaterial");
  AssetHandle material = 0;
  std::error_code ec;
  if (std::filesystem::exists(materialPath, ec)) {
    std::filesystem::path asset = materialPath;
    asset.replace_extension(".catmaterialasset");
    material = am->GetAssetHandle(Hash::GenerateFNVHash(std::filesystem::absolute(asset).generic_string()));
  }
  if (!material)
    material = CreateNewMaterial(materialDir, base + "_Material");
  Ref<Material> m = material ? AssetManager::GetAsset<Material>(material) : nullptr;
  if (!m)
    return false;
  m->BaseColor = glm::vec4(1.0f);
  m->BaseColorTexture = m_Texture;
  m->NormalMap = handles[(int)View::Normal];
  m->MetallicRoughnessMap = handles[(int)View::MetallicRoughness];
  m->Roughness = m->Metallic = 1.0f; // (the map holds the values)
  m->OcclusionMap = handles[(int)View::Occlusion];
  m->EmissionMap = handles[(int)View::Emission];
  if (m->EmissionMap) {
    m->EmissionColor = glm::vec3(1.0f);
    m->EmissionStrength = m_PreviewEmission;
  } else {
    m->EmissionStrength = 0.0f; // (no map: a strength would make all of it glow)
  }
  am->MarkDirty(material); // (SaveAsset writes only assets marked dirty)
  if (!am->SaveAsset(material))
    CE_API_ERROR("Texture Editor: couldn't save the material");
  CE_API_INFO("Texture Editor: material '{}' made from them", am->GetMetaData(material).AssetName);
  return true;
}

// ---- Drawing ------------------------------------------------------------------------------------------

void TextureEditorPanel::OnImGuiRender(bool &isOpen) {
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
  auto am = Project::GetActive()->GetEditorAssetManager();
  const bool valid = m_Texture && am->IsAssetHandleValid(m_Texture) && am->GetAssetType(m_Texture) == AssetType::Texture2D;
  std::string title = "Texture Editor";
  if (valid)
    title += " - " + am->GetMetaData(m_Texture).AssetName + (m_Unsaved || m_SourceUnsaved ? " *" : "");
  title += kWindowName;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 4.0f));
  const bool visible = ImGui::Begin(title.c_str(), &isOpen, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                                                (m_Unsaved || m_SourceUnsaved ? ImGuiWindowFlags_UnsavedDocument : 0));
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
  s_ShownFrame = ImGui::GetFrameCount();

  if (!valid || !LoadSource()) {
    ImGui::TextDisabled(valid ? "This texture's file couldn't be read." : "Select a texture in the Assets panel and press Edit in the Inspector.");
    ImGui::End();
    return;
  }
  // The maps: at preview size while a slider moves (or a stroke goes on), full size once it stops.
  if (m_Dirty && !m_Stroking)
    Regenerate(!m_Editing);
  else if (!m_Editing && !m_Stroking && !m_MapsFull)
    Regenerate(true);
  if (m_Canvas.TakeChanged())
    SourceChanged(!m_Stroking);
  DrawUnsavedPopup();
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false))
    m_SourceUnsaved ? (void)SaveTexture() : (void)SaveMaps(false);

  DrawToolbar();
  const float sidebar = std::min(340.0f, ImGui::GetContentRegionAvail().x * 0.4f);
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  ImGui::BeginChild("##Main", ImVec2(avail.x - sidebar - 6.0f, avail.y), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
  {
    const float stripHeight = 96.0f;
    const ImVec2 inner = ImGui::GetContentRegionAvail();
    DrawView({inner.x, std::max(inner.y - stripHeight - 6.0f, 64.0f)});
    DrawStrip();
  }
  ImGui::EndChild();
  ImGui::SameLine(0.0f, 6.0f);
  ImGui::BeginChild("##Sidebar", ImVec2(sidebar, avail.y), ImGuiChildFlags_Borders);
  DrawSidebar();
  ImGui::EndChild();
  ImGui::End();
}

void TextureEditorPanel::DrawToolbar() {
  auto segment = [](const char *label, bool on) {
    ImGui::PushStyleColor(ImGuiCol_Button, on ? EditorTheme::Selection : EditorTheme::Button);
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleColor();
    return clicked;
  };
  if (segment("Maps", m_Mode == Mode::Maps))
    m_Mode = Mode::Maps;
  ImGui::SameLine(0.0f, 2.0f);
  if (segment("Paint", m_Mode == Mode::Paint)) {
    m_Mode = Mode::Paint;
    m_View = View::Source;
  }
  ImGui::SameLine();
  ImGui::TextUnformatted(Project::GetActive()->GetEditorAssetManager()->GetMetaData(m_Texture).AssetName.c_str());
  ImGui::SameLine();
  ImGui::TextDisabled("%u x %u", m_Source.Width, m_Source.Height);
  ImGui::SameLine();
  ImGui::BeginDisabled(!m_SourceUnsaved);
  if (ImGui::Button("Save Texture"))
    SaveTexture();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Write the painted texture to its PNG (Ctrl+S)");
  ImGui::SameLine();
  if (ImGui::Button("Replace Image..."))
    ReplaceImage();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Load another image file into this texture (then paint on it, or save it)");
  ImGui::SameLine();
  if (ImGui::Button("Save Maps"))
    SaveMaps(false);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Write the maps that are on as PNGs beside the texture (<Texture>_Normal.png...) and import them");
  ImGui::SameLine();
  if (ImGui::Button("Save + Create Material"))
    SaveMaps(true);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Save the maps, and make (or update) <Texture>_Material with the texture and every map in its slots");
}

void TextureEditorPanel::DrawView(const glm::vec2 &size) {
  ImGuiIO &io = ImGui::GetIO();
  const ImVec2 min = ImGui::GetCursorScreenPos();
  if (m_Mode == Mode::Paint)
    m_View = View::Source;
  ImGui::InvisibleButton("##View", ImVec2(size.x, size.y),
                         ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
  const bool hovered = ImGui::IsItemHovered();
  ImDrawList *draw = ImGui::GetWindowDrawList();
  draw->AddRectFilled(min, ImVec2(min.x + size.x, min.y + size.y), IM_COL32(24, 24, 28, 255));
  const Ref<Texture2D> &texture = m_Gpu[(int)m_View];
  const ImageOps::Image *image = MapFor(m_View);
  if (!texture || !image || image->Empty()) {
    draw->AddText(ImVec2(min.x + 12.0f, min.y + 12.0f), IM_COL32(150, 150, 150, 255), "This map is off (turn it on in the sidebar).");
    return;
  }
  if (hovered && io.MouseWheel != 0.0f) {
    // Zoom around the cursor.
    const glm::vec2 mouse(io.MousePos.x - min.x - size.x * 0.5f, io.MousePos.y - min.y - size.y * 0.5f);
    const float before = m_Zoom;
    m_Zoom = std::clamp(m_Zoom * std::pow(1.15f, io.MouseWheel), 0.1f, 32.0f);
    m_Pan = mouse - (mouse - m_Pan) * (m_Zoom / before);
  }
  if (ImGui::IsItemActive() && (ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle)))
    m_Pan += glm::vec2(io.MouseDelta.x, io.MouseDelta.y);
  if (hovered && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
    m_Zoom = 1.0f;
    m_Pan = glm::vec2(0.0f);
  }
  // Fitted, then zoomed and panned. Shown twice over each way when the texture tiles.
  const float fit = std::min(size.x / (float)image->Width, size.y / (float)image->Height) * 0.9f;
  const glm::vec2 extent = glm::vec2((float)image->Width, (float)image->Height) * fit * m_Zoom;
  const glm::vec2 center = glm::vec2(min.x, min.y) + size * 0.5f + m_Pan;
  draw->PushClipRect(min, ImVec2(min.x + size.x, min.y + size.y), true);
  const int repeat = m_Settings.Tiles && m_View != View::Source ? 1 : 0;
  for (int ty = -repeat; ty <= repeat; ++ty)
    for (int tx = -repeat; tx <= repeat; ++tx) {
      const glm::vec2 lo = center - extent * 0.5f + glm::vec2(tx, ty) * extent;
      draw->AddImage((ImTextureID)(uint64_t)texture->GetImGuiTextureID(), ImVec2(lo.x, lo.y), ImVec2(lo.x + extent.x, lo.y + extent.y),
                     ImVec2(0, 1), ImVec2(1, 0), (tx || ty) ? IM_COL32(255, 255, 255, 110) : IM_COL32_WHITE);
    }
  const glm::vec2 lo = center - extent * 0.5f;
  draw->AddRect(ImVec2(lo.x, lo.y), ImVec2(lo.x + extent.x, lo.y + extent.y), IM_COL32(255, 255, 255, 60));
  if (m_Mode == Mode::Paint) {
    HandlePaint(hovered, glm::vec2(io.MousePos.x, io.MousePos.y), lo, extent);
    // The brush: its tip, at its size on screen (and its hard core, fainter).
    if (hovered && (m_PaintTool == PaintTool::Brush || m_PaintTool == PaintTool::Eraser || m_PaintTool == PaintTool::Line ||
                    (IsShapeTool(m_PaintTool) && !m_ShapeFilled))) {
      const float scale = extent.x / (float)m_Source.Width;
      const float radius = std::max(m_Brush.Size * 0.5f * scale, 1.0f);
      const float angle = glm::radians(m_Brush.Angle), c = std::cos(angle), s = std::sin(angle);
      auto outline = [&](float size, ImU32 color, float thickness) {
        std::vector<glm::vec2> points; // the tip's edge, unturned, in its radius
        switch (m_Brush.Shape) {
          case Canvas::Tip::Square: points = {{1, 1}, {-1, 1}, {-1, -1}, {1, -1}}; break;
          case Canvas::Tip::Diamond: points = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}}; break;
          case Canvas::Tip::Flat:
            for (int i = 0; i < 32; ++i)
              points.emplace_back(std::cos(i * 6.2831853f / 32), 0.25f * std::sin(i * 6.2831853f / 32));
            break;
          default:
            draw->AddCircle(io.MousePos, size, color, 48, thickness);
            return;
        }
        std::vector<ImVec2> screen;
        for (const glm::vec2 &q : points) // (turned, then the image's rows going up)
          screen.emplace_back(io.MousePos.x + (c * q.x - s * q.y) * size, io.MousePos.y - (s * q.x + c * q.y) * size);
        draw->AddPolyline(screen.data(), (int)screen.size(), color, ImDrawFlags_Closed, thickness);
      };
      outline(radius, IM_COL32(255, 255, 255, 200), 1.5f);
      outline(std::max(radius * std::max(m_Brush.Hardness, 0.05f), 1.0f), IM_COL32(255, 255, 255, 90), 1.0f);
    } else if (hovered && IsShapeTool(m_PaintTool)) { // (a filled shape: a crosshair)
      draw->AddLine(ImVec2(io.MousePos.x - 7, io.MousePos.y), ImVec2(io.MousePos.x + 7, io.MousePos.y), IM_COL32(255, 255, 255, 200));
      draw->AddLine(ImVec2(io.MousePos.x, io.MousePos.y - 7), ImVec2(io.MousePos.x, io.MousePos.y + 7), IM_COL32(255, 255, 255, 200));
    }
  }
  draw->PopClipRect();
  draw->AddText(ImVec2(min.x + 8.0f, min.y + 6.0f), IM_COL32(220, 220, 220, 200), kViewNames[(int)m_View]);
  if (m_View == View::MetallicRoughness)
    draw->AddText(ImVec2(min.x + 8.0f, min.y + 22.0f), IM_COL32(170, 170, 170, 180), "green: roughness, blue: metallic");
}

void TextureEditorPanel::DrawStrip() {
  const float side = 72.0f;
  for (int v = 0; v < (int)View::Count; ++v) {
    if (v)
      ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::PushID(v);
    const bool selected = (int)m_View == v;
    ImGui::PushStyleColor(ImGuiCol_Button, selected ? EditorTheme::Selection : EditorTheme::Field);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, 2.0f));
    bool clicked;
    if (m_Gpu[v])
      clicked = ImGui::ImageButton("##Map", (ImTextureID)(uint64_t)m_Gpu[v]->GetImGuiTextureID(), ImVec2(side, side), ImVec2(0, 1), ImVec2(1, 0));
    else
      clicked = ImGui::Button("off", ImVec2(side + 4.0f, side + 4.0f));
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    if (clicked)
      m_View = (View)v;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
      ImGui::SetTooltip("%s", kViewNames[v]);
    ImGui::PopID();
    ImGui::EndGroup();
  }
}

void TextureEditorPanel::DrawSidebar() {
  // (sized as if the scrollbar were there: sized by what's left, it came and went as it showed)
  const ImGuiStyle &style = ImGui::GetStyle();
  const float side = std::max(ImGui::GetWindowWidth() - style.WindowPadding.x * 2.0f - style.ScrollbarSize, 32.0f);
  DrawPreview(side);
  ImGui::SetNextItemWidth(-FLT_MIN);
  const char *shapes[] = {"Sphere", "Cube", "Plane"};
  ImGui::Combo("##Shape", &m_PreviewShape, shapes, 3);
  ImGui::Spacing();
  if (m_Mode == Mode::Paint) {
    DrawPaintSettings();
    ImGui::Spacing();
    ImGui::TextDisabled("The maps (Maps mode) follow what's painted.");
    m_Editing = false;
    return;
  }
  if (DrawSettings()) {
    m_Dirty = true;
    m_Unsaved = true;
  }
  m_Editing = ImGui::IsAnyItemActive();
}

bool TextureEditorPanel::DrawSettings() {
  using namespace TextureMaps;
  Settings &s = m_Settings;
  bool changed = false;
  changed |= ImGuiDraw::CheckBox("Tiles", s.Tiles);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("The texture repeats: slopes and crevices read across its edges");

  if (ImGui::CollapsingHeader("Height", ImGuiTreeNodeFlags_DefaultOpen)) {
    changed |= ImGuiDraw::CheckBox("Invert", s.InvertHeight);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
      ImGui::SetTooltip("Dark is high (by default bright is)");
    changed |= ImGuiDraw::Int1("Smoothing", s.HeightBlur, 1, 0, 32);
    changed |= ImGuiDraw::Vec1("Contrast", s.HeightContrast, 0.01f, 0.0f, 8.0f);
  }
  if (ImGui::CollapsingHeader("Normal", ImGuiTreeNodeFlags_DefaultOpen)) {
    changed |= ImGuiDraw::CheckBox("Make##Normal", s.Normal);
    if (s.Normal) {
      changed |= ImGuiDraw::Vec1("Strength##Normal", s.NormalStrength, 0.02f, 0.0f, 32.0f);
      changed |= ImGuiDraw::CheckBox("DirectX (green down)", s.DirectX);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("For Unreal or 3ds Max. CatEngine, Blender, Godot and glTF use green up");
    }
  }
  if (ImGui::CollapsingHeader("Roughness", ImGuiTreeNodeFlags_DefaultOpen)) {
    changed |= ImGuiDraw::CheckBox("Make##Roughness", s.Roughness);
    if (s.Roughness) {
      changed |= ImGuiDraw::Vec1("Base", s.RoughnessBase, 0.01f, 0.0f, 1.0f);
      changed |= ImGuiDraw::Vec1("Variation", s.RoughnessVariation, 0.01f, 0.0f, 1.0f);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("How much brightness moves it from the base");
      changed |= ImGuiDraw::CheckBox("Bright Is Rough", s.BrightIsRough);
    }
  }
  if (ImGui::CollapsingHeader("Metallic", ImGuiTreeNodeFlags_DefaultOpen)) {
    int mode = (int)s.Metal;
    changed |= ImGuiDraw::Combo("Metal", mode, {"None", "Everywhere", "By Brightness", "By Colour"});
    s.Metal = (MetalMode)mode;
    if (s.Metal != MetalMode::None)
      changed |= ImGuiDraw::Vec1("Amount##Metal", s.MetalValue, 0.01f, 0.0f, 1.0f);
    if (s.Metal == MetalMode::Brightness) {
      changed |= ImGuiDraw::Vec1("Threshold##Metal", s.MetalThreshold, 0.005f, 0.0f, 1.0f);
      changed |= ImGuiDraw::Vec1("Softness##Metal", s.MetalSoftness, 0.005f, 0.0f, 0.5f);
    } else if (s.Metal == MetalMode::Color) {
      changed |= ImGuiDraw::ColorEdit3("Colour##Metal", s.MetalColor);
      changed |= ImGuiDraw::Vec1("Tolerance##Metal", s.MetalTolerance, 0.005f, 0.0f, 1.0f);
    }
  }
  if (ImGui::CollapsingHeader("Occlusion", ImGuiTreeNodeFlags_DefaultOpen)) {
    changed |= ImGuiDraw::CheckBox("Make##Occlusion", s.Occlusion);
    if (s.Occlusion) {
      changed |= ImGuiDraw::Vec1("Strength##Occlusion", s.OcclusionStrength, 0.02f, 0.0f, 8.0f);
      changed |= ImGuiDraw::Int1("Radius", s.OcclusionRadius, 1, 1, 128);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("In pixels: how wide a dip counts as a crevice");
    }
  }
  if (ImGui::CollapsingHeader("Emission", ImGuiTreeNodeFlags_DefaultOpen)) {
    int mode = (int)s.Emission;
    changed |= ImGuiDraw::Combo("Glows", mode, {"Nothing", "Brightest Parts", "A Colour"});
    s.Emission = (EmissionMode)mode;
    if (s.Emission == EmissionMode::Brightness) {
      changed |= ImGuiDraw::Vec1("Threshold##Emission", s.EmissionThreshold, 0.005f, 0.0f, 1.0f);
      changed |= ImGuiDraw::Vec1("Softness##Emission", s.EmissionSoftness, 0.005f, 0.0f, 0.5f);
    } else if (s.Emission == EmissionMode::Color) {
      changed |= ImGuiDraw::ColorEdit3("Colour##Emission", s.EmissionColor);
      changed |= ImGuiDraw::Vec1("Tolerance##Emission", s.EmissionTolerance, 0.005f, 0.0f, 1.0f);
    }
    if (s.Emission != EmissionMode::None) {
      changed |= ImGuiDraw::CheckBox("Own Colour", s.EmissionOwnColor);
      if (!s.EmissionOwnColor)
        changed |= ImGuiDraw::ColorEdit3("Tint", s.EmissionTint);
      ImGuiDraw::Vec1("Preview Strength", m_PreviewEmission, 0.05f, 0.0f, 20.0f);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("How bright it glows (the material's Emission Strength)");
    }
  }
  return changed;
}

// ---- Painting -----------------------------------------------------------------------------------------

void TextureEditorPanel::SourceChanged(bool strokeEnded) {
  CE_PROFILE_FUNCTION();
  m_SourceUnsaved = true;
  m_SourceUploadPending = true;
  Upload();
  m_SourceUploadPending = false;
  if (strokeEnded) {
    m_SourcePreview = ImageOps::Shrink(m_Source, kPreviewSide);
    m_Dirty = true; // (the maps, from it)
  }
}

void TextureEditorPanel::HandlePaint(bool hovered, const glm::vec2 &mouse, const glm::vec2 &imageMin, const glm::vec2 &extent) {
  ImGuiIO &io = ImGui::GetIO();
  // The pixel under the mouse (the image is drawn top row first; its rows go up).
  const glm::vec2 local = (mouse - imageMin) / extent;
  const glm::vec2 pixel(local.x * (float)m_Source.Width, (1.0f - local.y) * (float)m_Source.Height);
  m_CursorPixel = pixel;
  const bool wrap = m_Settings.Tiles;
  auto wrapped = [&](glm::ivec2 p) {
    const int w = (int)m_Source.Width, h = (int)m_Source.Height;
    if (wrap)
      return glm::ivec2((p.x % w + w) % w, (p.y % h + h) % h);
    return glm::clamp(p, glm::ivec2(0), glm::ivec2(w - 1, h - 1));
  };
  const bool inside = wrap || (pixel.x >= 0.0f && pixel.y >= 0.0f && pixel.x < (float)m_Source.Width && pixel.y < (float)m_Source.Height);

  // Keys (while the editor has them).
  if (IsFocused() && !io.WantTextInput) {
    if (ImGui::IsKeyPressed(ImGuiKey_B, false)) m_PaintTool = PaintTool::Brush;
    if (ImGui::IsKeyPressed(ImGuiKey_E, false) && !io.KeyCtrl) m_PaintTool = PaintTool::Eraser;
    if (ImGui::IsKeyPressed(ImGuiKey_G, false)) m_PaintTool = PaintTool::Fill;
    if (!io.KeyCtrl) {
      if (ImGui::IsKeyPressed(ImGuiKey_L, false)) m_PaintTool = PaintTool::Line;
      if (ImGui::IsKeyPressed(ImGuiKey_R, false)) m_PaintTool = PaintTool::Rectangle;
      if (ImGui::IsKeyPressed(ImGuiKey_O, false)) m_PaintTool = PaintTool::Ellipse;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket)) m_Brush.Size = std::max(m_Brush.Size / 1.15f, 1.0f);
    if (ImGui::IsKeyPressed(ImGuiKey_RightBracket)) m_Brush.Size = std::min(m_Brush.Size * 1.15f, 2048.0f);
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) m_Canvas.Undo(io.KeyShift);
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) m_Canvas.Undo(true);
  }

  if (hovered && inside && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    if (io.KeyAlt) { // the eyedropper
      m_Brush.Color = m_Canvas.Pick(wrapped(glm::ivec2(glm::floor(pixel))));
      return;
    }
    if (m_PaintTool == PaintTool::Fill) {
      m_Canvas.Fill(wrapped(glm::ivec2(glm::floor(pixel))), m_Brush.Color, m_FillTolerance, wrap);
      return;
    }
    if (IsShapeTool(m_PaintTool)) { // (painted when the mouse comes up)
      m_Shaping = true;
      m_ShapeStart = pixel;
      return;
    }
    m_Stroking = true;
    m_Canvas.BeginStroke();
    m_LastPixel = pixel;
  }
  if (m_Shaping) {
    const glm::vec2 end = ConstrainShape(m_ShapeStart, pixel);
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      DrawShapePreview(m_ShapeStart, end, imageMin, extent);
    } else {
      m_Shaping = false;
      if (end != m_ShapeStart) {
        PaintShape(m_ShapeStart, end, wrap);
        SourceChanged(true);
      }
    }
  }
  if (m_Stroking) {
    Canvas::Brush brush = m_Brush;
    brush.Erase = m_PaintTool == PaintTool::Eraser;
    if (pixel != m_LastPixel || ImGui::IsMouseClicked(ImGuiMouseButton_Left))
      m_Canvas.Segment(m_LastPixel, pixel, brush, wrap);
    m_LastPixel = pixel;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      m_Canvas.EndStroke();
      m_Stroking = false;
      SourceChanged(true);
    }
  }
}

void TextureEditorPanel::DrawPaintSettings() {
  const float w = ImGui::GetContentRegionAvail().x, third = (w - 8.0f) / 3.0f;
  ImGui::SeparatorText("Paint");
  auto tool = [&](const char *label, PaintTool t, const char *tip) {
    ImGui::PushStyleColor(ImGuiCol_Button, m_PaintTool == t ? EditorTheme::Selection : EditorTheme::Button);
    if (ImGui::Button(label, ImVec2(third, 0.0f)))
      m_PaintTool = t;
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
      ImGui::SetTooltip("%s", tip);
  };
  tool("Brush (B)", PaintTool::Brush, "Paint the colour on (its alpha too)");
  ImGui::SameLine(0.0f, 4.0f);
  tool("Eraser (E)", PaintTool::Eraser, "Take paint off, to transparent");
  ImGui::SameLine(0.0f, 4.0f);
  tool("Fill (G)", PaintTool::Fill, "Flood the colour over the area of like colour");
  tool("Line (L)", PaintTool::Line, "Drag a straight line, drawn with the brush (Shift: to 45 degrees)");
  ImGui::SameLine(0.0f, 4.0f);
  tool("Rect (R)", PaintTool::Rectangle, "Drag a rectangle, outlined with the brush or filled (Shift: a square)");
  ImGui::SameLine(0.0f, 4.0f);
  tool("Ellipse (O)", PaintTool::Ellipse, "Drag an ellipse, outlined with the brush or filled (Shift: a circle)");
  ImGui::ColorEdit4("Colour", &m_Brush.Color.x, ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Alt+click the texture to pick one from it");
  if (m_PaintTool == PaintTool::Rectangle || m_PaintTool == PaintTool::Ellipse) {
    ImGuiDraw::CheckBox("Filled", m_ShapeFilled);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
      ImGui::SetTooltip("Filled with the colour, or outlined with the brush");
  }
  const bool usesTip = m_PaintTool != PaintTool::Fill && !(IsShapeTool(m_PaintTool) && m_PaintTool != PaintTool::Line && m_ShapeFilled);
  if (m_PaintTool == PaintTool::Fill) {
    ImGuiDraw::Vec1("Tolerance", m_FillTolerance, 0.005f, 0.0f, 1.0f);
  } else if (usesTip) {
    // The tip: a row of its shapes.
    ImGui::TextDisabled("Tip");
    const float tipWidth = (w - 4.0f * ((int)Canvas::Tip::Count - 1)) / (float)Canvas::Tip::Count;
    for (int t = 0; t < (int)Canvas::Tip::Count; ++t) {
      if (t)
        ImGui::SameLine(0.0f, 4.0f);
      const Canvas::Tip tip = (Canvas::Tip)t;
      ImGui::PushStyleColor(ImGuiCol_Button, m_Brush.Shape == tip ? EditorTheme::Selection : EditorTheme::Button);
      if (ImGui::Button(Canvas::TipName(tip), ImVec2(tipWidth, 0.0f)))
        m_Brush.Shape = tip;
      ImGui::PopStyleColor();
    }
    ImGuiDraw::Vec1("Size", m_Brush.Size, 0.5f, 1.0f, 2048.0f);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
      ImGui::SetTooltip("In the texture's pixels ([ and ] change it)");
    ImGuiDraw::Vec1("Hardness", m_Brush.Hardness, 0.01f, 0.0f, 1.0f);
    if (m_Brush.Shape == Canvas::Tip::Square || m_Brush.Shape == Canvas::Tip::Diamond || m_Brush.Shape == Canvas::Tip::Flat) {
      ImGuiDraw::Vec1("Angle", m_Brush.Angle, 1.0f, -180.0f, 180.0f);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("The tip turned, in degrees");
    }
    if (m_Brush.Shape == Canvas::Tip::Spray) {
      ImGuiDraw::Vec1("Density", m_Brush.Density, 0.005f, 0.01f, 1.0f);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("How many of the pixels under the spray it paints");
    }
  }
  if (m_PaintTool != PaintTool::Fill)
    ImGuiDraw::Vec1("Opacity", m_Brush.Opacity, 0.01f, 0.0f, 1.0f);
  ImGuiDraw::CheckBox("Wrap (Tiles)", m_Settings.Tiles);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Strokes and fills run off one edge onto the other, for a texture that repeats");
  ImGui::Spacing();
  ImGui::BeginDisabled(!m_Canvas.CanUndo());
  if (ImGui::Button("Undo", ImVec2(w * 0.5f - 2.0f, 0.0f)))
    m_Canvas.Undo(false);
  ImGui::EndDisabled();
  ImGui::SameLine(0.0f, 4.0f);
  ImGui::BeginDisabled(!m_Canvas.CanRedo());
  if (ImGui::Button("Redo", ImVec2(-FLT_MIN, 0.0f)))
    m_Canvas.Undo(true);
  ImGui::EndDisabled();
}

glm::vec2 TextureEditorPanel::ConstrainShape(const glm::vec2 &a, glm::vec2 b) const {
  if (!ImGui::GetIO().KeyShift)
    return b;
  const glm::vec2 d = b - a;
  if (m_PaintTool == PaintTool::Line) { // to the nearest 45 degrees
    const float step = 0.78539816f;
    const float angle = std::round(std::atan2(d.y, d.x) / step) * step;
    return a + glm::length(d) * glm::vec2(std::cos(angle), std::sin(angle));
  }
  const float side = std::max(std::abs(d.x), std::abs(d.y)); // a square or circle
  return a + glm::vec2(std::copysign(side, d.x), std::copysign(side, d.y));
}

void TextureEditorPanel::PaintShape(const glm::vec2 &a, const glm::vec2 &b, bool wrap) {
  CE_PROFILE_FUNCTION();
  Canvas::Brush brush = m_Brush;
  brush.Erase = false;
  const glm::vec2 lo = glm::min(a, b), hi = glm::max(a, b);
  m_Canvas.BeginStroke();
  if (m_PaintTool == PaintTool::Line) {
    m_Canvas.Segment(a, b, brush, wrap);
  } else if (m_PaintTool == PaintTool::Rectangle) {
    if (m_ShapeFilled) {
      m_Canvas.Area(lo, hi, [lo, hi](const glm::vec2 &p) { // (its edges eased over a pixel)
        const float inside = std::min(std::min(p.x - lo.x, hi.x - p.x), std::min(p.y - lo.y, hi.y - p.y));
        return std::clamp(inside + 0.5f, 0.0f, 1.0f);
      }, brush, wrap);
    } else {
      const glm::vec2 corners[] = {lo, {hi.x, lo.y}, hi, {lo.x, hi.y}};
      for (int i = 0; i < 4; ++i)
        m_Canvas.Segment(corners[i], corners[(i + 1) % 4], brush, wrap);
    }
  } else if (m_PaintTool == PaintTool::Ellipse) {
    const glm::vec2 center = (lo + hi) * 0.5f, radii = glm::max((hi - lo) * 0.5f, glm::vec2(0.5f));
    if (m_ShapeFilled) {
      m_Canvas.Area(lo - 1.0f, hi + 1.0f, [center, radii](const glm::vec2 &p) {
        const float r = glm::length((p - center) / radii);
        return std::clamp((1.0f - r) * std::min(radii.x, radii.y) + 0.5f, 0.0f, 1.0f);
      }, brush, wrap);
    } else {
      const int n = std::clamp((int)((radii.x + radii.y) * 1.5f), 24, 512);
      glm::vec2 previous = center + glm::vec2(radii.x, 0.0f);
      for (int i = 1; i <= n; ++i) {
        const float t = (float)i / (float)n * 6.2831853f;
        const glm::vec2 point = center + radii * glm::vec2(std::cos(t), std::sin(t));
        m_Canvas.Segment(previous, point, brush, wrap);
        previous = point;
      }
    }
  }
  m_Canvas.EndStroke();
}

void TextureEditorPanel::DrawShapePreview(const glm::vec2 &a, const glm::vec2 &b, const glm::vec2 &imageMin, const glm::vec2 &extent) {
  ImDrawList *draw = ImGui::GetWindowDrawList();
  auto screen = [&](const glm::vec2 &p) { // (pixels to the view: the image's rows go up)
    return ImVec2(imageMin.x + p.x / (float)m_Source.Width * extent.x, imageMin.y + (1.0f - p.y / (float)m_Source.Height) * extent.y);
  };
  const ImVec2 sa = screen(a), sb = screen(b);
  const ImVec2 lo(std::min(sa.x, sb.x), std::min(sa.y, sb.y)), hi(std::max(sa.x, sb.x), std::max(sa.y, sb.y));
  const glm::vec4 &c = m_Brush.Color;
  const ImU32 paint = ImGui::GetColorU32(ImVec4(c.r, c.g, c.b, 0.45f * std::max(c.a, 0.3f)));
  const ImU32 guide = IM_COL32(255, 255, 255, 170);
  const float thickness = std::max(m_Brush.Size * extent.x / (float)m_Source.Width, 1.0f);
  const ImVec2 center((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f), radii((hi.x - lo.x) * 0.5f, (hi.y - lo.y) * 0.5f);
  switch (m_PaintTool) {
    case PaintTool::Line:
      draw->AddLine(sa, sb, paint, thickness);
      draw->AddLine(sa, sb, guide, 1.0f);
      break;
    case PaintTool::Rectangle:
      if (m_ShapeFilled)
        draw->AddRectFilled(lo, hi, paint);
      else
        draw->AddRect(lo, hi, paint, 0.0f, 0, thickness);
      draw->AddRect(lo, hi, guide);
      break;
    case PaintTool::Ellipse:
      if (m_ShapeFilled)
        draw->AddEllipseFilled(center, radii, paint);
      else
        draw->AddEllipse(center, radii, paint, 0.0f, 0, thickness);
      draw->AddEllipse(center, radii, guide);
      break;
    default: break;
  }
}

bool TextureEditorPanel::SaveTexture() {
  CE_PROFILE_FUNCTION();
  auto am = Project::GetActive()->GetEditorAssetManager();
  const auto &meta = am->GetMetaData(m_Texture);
  const std::filesystem::path source = std::filesystem::absolute(Project::GetAssetDirectory() / meta.SourceFilePath);
  const bool png = source.extension() == ".png" || source.extension() == ".PNG";
  // Not a PNG (a .jpg...): a .png beside it, as its own texture, which the editor then shows.
  const std::filesystem::path target = png ? source : source.parent_path() / (source.stem().string() + ".png");
  if (!ImageOps::SavePNG(target, m_Source, /*bottomFirst*/ true)) {
    CE_API_ERROR("Texture Editor: couldn't write '{}'", target.generic_string());
    return false;
  }
  m_SourceUnsaved = false;
  const AssetHandle handle = ImportOrReimport(target);
  CE_API_INFO("Texture Editor: '{}' saved", target.filename().string());
  if (!png && handle && handle != m_Texture) {
    m_Texture = m_LoadedFor = handle; // (the painting is already loaded)
    m_Canvas.Forget();
  }
  return true;
}

void TextureEditorPanel::ReplaceImage() {
  const std::string chosen = FileDialog::OpenFile({{"Images", "png,jpg,jpeg,tga,bmp,psd,gif,hdr"}});
  if (chosen.empty())
    return;
  ImageOps::Image image;
  if (!ImageOps::Load(chosen, image, /*bottomFirst*/ true)) {
    CE_API_ERROR("Texture Editor: couldn't read '{}'", chosen);
    return;
  }
  m_Canvas.Replace(ImageOps::Shrink(image, kMaxSide));
  for (auto &gpu : m_Gpu) // (another size, maybe)
    gpu.reset();
  SourceChanged(true);
}

void TextureEditorPanel::DrawUnsavedPopup() {
  if (m_PendingOpen && !ImGui::IsPopupOpen("Unsaved Painting"))
    ImGui::OpenPopup("Unsaved Painting");
  if (ImGui::BeginPopupModal("Unsaved Painting", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted("This texture has painting that isn't saved.");
    const AssetHandle next = m_PendingOpen;
    auto open = [&] {
      m_SourceUnsaved = false;
      m_PendingOpen = 0;
      Open(next);
      ImGui::CloseCurrentPopup();
    };
    if (ImGui::Button("Save")) {
      if (SaveTexture())
        open();
    }
    ImGui::SameLine();
    if (ImGui::Button("Discard"))
      open();
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) {
      m_PendingOpen = 0;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

void TextureEditorPanel::DrawPreview(float side) {
  CE_PROFILE_FUNCTION();
  const uint32_t size = (uint32_t)std::max(side, 32.0f);
  if (!m_PreviewTarget || m_PreviewTarget->GetSpecification().Width != size) {
    FramebufferSpecification spec;
    spec.Width = spec.Height = size;
    spec.Attachments = {FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth};
    m_PreviewTarget = Framebuffer::Create(spec);
  }
  static const MeshPrimitive shapes[] = {MeshPrimitive::Sphere, MeshPrimitive::Cube, MeshPrimitive::Plane};
  Ref<Mesh> mesh = MeshLibrary::Get(MeshLibrary::GetPrimitiveHandle(shapes[std::clamp(m_PreviewShape, 0, 2)]));
  SurfaceMaterial surface;
  surface.Texture = m_Gpu[(int)View::Source]; // (alpha and all: see-through parts show the checkers)
  surface.NormalMap = m_Gpu[(int)View::Normal];
  surface.MetallicRoughnessMap = m_Gpu[(int)View::MetallicRoughness];
  surface.Roughness = m_Settings.Roughness ? 1.0f : 0.6f;
  surface.Metallic = 1.0f;
  surface.OcclusionMap = m_Gpu[(int)View::Occlusion];
  surface.EmissionMap = m_Gpu[(int)View::Emission];
  surface.Emission = surface.EmissionMap ? glm::vec3(m_PreviewEmission) : glm::vec3(0.0f);

  const float distance = m_PreviewShape == 2 ? 2.2f : 2.6f;
  const glm::vec3 eye = distance * glm::vec3(std::cos(m_PreviewPitch) * std::sin(m_PreviewYaw), std::sin(m_PreviewPitch),
                                             std::cos(m_PreviewPitch) * std::cos(m_PreviewYaw));
  const glm::mat4 view = glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0, 1, 0));
  const glm::mat4 projection = glm::perspective(glm::radians(30.0f), 1.0f, 0.05f, 20.0f);
  LightEnvironment lights = LightEnvironment::Default();
  lights.Directional->Direction = glm::normalize(-eye + glm::vec3(0.0f, -1.2f, 0.0f) + glm::cross(glm::vec3(0, 1, 0), eye) * 0.4f);
  lights.Directional->CastShadows = false;
  lights.PointLights.push_back({-eye * 0.8f + glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.55f, 0.65f, 0.9f), 3.0f, 6.0f}); // (a rim)
  m_PreviewTarget->Bind();
  RenderCommand::Clear({0.0f, 0.0f, 0.0f, 0.0f}); // (transparent: drawn over checkers)
  Renderer3D::BeginScene(projection * view, eye, lights);
  if (mesh)
    Renderer3D::DrawMesh(glm::mat4(1.0f), mesh, surface);
  Renderer3D::EndScene();
  m_PreviewTarget->Unbind();

  // Checkers behind it, so what's see-through reads as such.
  const ImVec2 at = ImGui::GetCursorScreenPos();
  ImDrawList *draw = ImGui::GetWindowDrawList();
  const float cell = 16.0f;
  for (int y = 0; y * cell < side; ++y)
    for (int x = 0; x * cell < side; ++x)
      draw->AddRectFilled(ImVec2(at.x + x * cell, at.y + y * cell), ImVec2(std::min(at.x + (x + 1) * cell, at.x + side), std::min(at.y + (y + 1) * cell, at.y + side)),
                          (x + y) % 2 ? IM_COL32(58, 58, 64, 255) : IM_COL32(40, 40, 46, 255));
  ImGui::Image((ImTextureID)(uint64_t)m_PreviewTarget->GetColorAttachmentImGuiID(0), ImVec2(side, side), ImVec2(0, 1), ImVec2(1, 0));
  if (ImGui::IsItemHovered() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
    m_PreviewYaw -= ImGui::GetIO().MouseDelta.x * 0.01f;
    m_PreviewPitch = std::clamp(m_PreviewPitch + ImGui::GetIO().MouseDelta.y * 0.01f, -1.4f, 1.4f);
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Drag to turn it");
}

} // namespace CatEngine
