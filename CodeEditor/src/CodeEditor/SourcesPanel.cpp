#include "cepch.h" // IWYU pragma: keep

#include "SourcesPanel.h"

#include "CodeEditor/CodeEditor.h"
#include "CatEngine/Editor/ImGui/CEImGui.h"
#include "CatEngine/Editor/ImGui/EditorFonts.h"
#include "CodeEditor/LanguageServer/LanguageServers.h"
#include "CatEngine/Editor/PanelManager.h"
#include "CatEngine/Project/Project.h"

#include <imgui_internal.h>
#include <yaml-cpp/yaml.h>

#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#endif

namespace CatEngine {

static int s_ShownFrame = -10;      // the last frame a file's window was showing
static int s_PanelShownFrame = -10; // the last frame the Sources panel itself was (its tab in front)


namespace {

constexpr const char *kPanelID = "SourcesPanel";
constexpr double kDiskCheckInterval = 1.0; // seconds

// Whether the window with this name (or a child of it) has keyboard focus, asked of ImGui
// directly so it's right even after the window closes.
bool WindowHasFocus(const char *name) {
  CE_PROFILE_FUNCTION();
  ImGuiContext *ctx = ImGui::GetCurrentContext();
  if (!ctx || !ctx->NavWindow)
    return false;
  ImGuiWindow *window = ImGui::FindWindowByName(name);
  return window && window->WasActive && ctx->NavWindow->RootWindow == window->RootWindow;
}

std::filesystem::path Normalize(const std::filesystem::path &path) {
  CE_PROFILE_FUNCTION();
  std::error_code ec;
  std::filesystem::path out = std::filesystem::weakly_canonical(path, ec);
  return ec ? std::filesystem::absolute(path).lexically_normal() : out;
}

bool ReadFile(const std::filesystem::path &path, std::string &out) {
  CE_PROFILE_FUNCTION();
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return false;
  std::stringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

bool IsWritable(const std::filesystem::path &path) {
CE_PROFILE_FUNCTION();
#if defined(__unix__) || defined(__APPLE__)
  return access(path.c_str(), W_OK) == 0;
#else
  std::error_code ec;
  return (std::filesystem::status(path, ec).permissions() & std::filesystem::perms::owner_write) !=
         std::filesystem::perms::none;
#endif
}

std::filesystem::file_time_type DiskTime(const std::filesystem::path &path) {
  CE_PROFILE_FUNCTION();
  std::error_code ec;
  const auto t = std::filesystem::last_write_time(path, ec);
  return ec ? std::filesystem::file_time_type::min() : t;
}

// Shown in the toolbar: relative to the project's assets when inside them.
std::string DisplayPath(const std::filesystem::path &path) {
  CE_PROFILE_FUNCTION();
  if (Project::GetActive()) {
    std::error_code ec;
    const std::filesystem::path assets = std::filesystem::weakly_canonical(Project::GetAssetDirectory(), ec);
    const std::filesystem::path rel = path.lexically_relative(assets);
    if (!ec && !rel.empty() && *rel.begin() != "..")
      return "Assets/" + rel.generic_string();
  }
  return path.generic_string();
}

// The header for a source file and the other way round, if it exists.
std::optional<std::filesystem::path> Counterpart(const std::filesystem::path &path) {
  CE_PROFILE_FUNCTION();
  static const std::vector<std::string> kSources = {".cpp", ".cc", ".cxx", ".c"};
  static const std::vector<std::string> kHeaders = {".h", ".hpp", ".hh", ".hxx"};
  const std::string ext = path.extension().string();
  const bool isHeader = std::find(kHeaders.begin(), kHeaders.end(), ext) != kHeaders.end();
  const bool isSource = std::find(kSources.begin(), kSources.end(), ext) != kSources.end();
  if (!isHeader && !isSource)
    return std::nullopt;
  std::error_code ec;
  for (const std::string &other : isHeader ? kSources : kHeaders) {
    std::filesystem::path candidate = path;
    candidate.replace_extension(other);
    if (std::filesystem::exists(candidate, ec))
      return candidate;
  }
  return std::nullopt;
}

} // namespace

struct SourcesPanel::SourceFile {
  std::filesystem::path Path;
  std::string Text, SavedText;
  std::filesystem::file_time_type SavedTime;
  bool ChangedOnDisk = false; // while it has unsaved edits
  bool ReadOnly = false;
  std::unique_ptr<CodeEditor> Editor;
  TextPosition RestoreCursor;   // from the saved layout, until first shown
  bool Dirty() const { CE_PROFILE_FUNCTION(); return Text != SavedText; }
};

// (A fixed ID: files can open before the panel has been drawn.)
SourcesPanel::SourcesPanel() : m_DockspaceID(ImHashStr("SourcesPanel##Dock")) {}
SourcesPanel::~SourcesPanel() = default;

bool SourcesPanel::CanOpen(const std::filesystem::path &path) {
  CE_PROFILE_FUNCTION();
  std::string ext = path.extension().string();
  for (char &c : ext)
    c = (char)std::tolower((unsigned char)c);
  static const std::unordered_set<std::string> kText = {
      ".cpp", ".cc",   ".cxx",  ".c",    ".h",    ".hpp", ".hh",   ".hxx", ".inl",  ".glsl", ".vert",
      ".frag", ".geom", ".comp", ".tesc", ".tese", ".txt", ".md",   ".json", ".yaml", ".yml", ".lua",
      ".py",  ".cs",   ".cmake", ".ini", ".cfg",  ".toml", ".template", ".clangd"};
  return kText.contains(ext) || path.filename() == ".clangd" || path.filename() == "CMakeLists.txt";
}

bool SourcesPanel::IsShowing() { return s_ShownFrame >= ImGui::GetFrameCount() - 1; }

bool SourcesPanel::IsFocused() {
  CE_PROFILE_FUNCTION();
  if (WindowHasFocus("Sources"))
    return true;
  // Or one of the file windows, wherever they're docked.
  ImGuiContext *ctx = ImGui::GetCurrentContext();
  auto panel = PanelManager::Get().GetPanel<SourcesPanel>(kPanelID);
  if (!panel || !ctx || !ctx->NavWindow)
    return false;
  const ImGuiID root = ctx->NavWindow->RootWindow->ID;
  return std::any_of(panel->m_Tabs.begin(), panel->m_Tabs.end(), [root](const Tab &t) { return t.WindowID == root; });
}

bool SourcesPanel::HasUnsavedChanges() const {
  CE_PROFILE_FUNCTION();
  return std::any_of(m_Files.begin(), m_Files.end(), [](const auto &f) { return f->Dirty(); });
}

SourcesPanel::SourceFile *SourcesPanel::Find(const std::filesystem::path &path) {
  CE_PROFILE_FUNCTION();
  for (auto &f : m_Files)
    if (f->Path == path)
      return f.get();
  return nullptr;
}

SourcesPanel::SourceFile *SourcesPanel::Load(const std::filesystem::path &path) {
  CE_PROFILE_FUNCTION();
  if (SourceFile *existing = Find(path))
    return existing;
  auto file = std::make_unique<SourceFile>();
  file->Path = path;
  if (!ReadFile(path, file->Text)) {
    CE_API_ERROR("Couldn't open '{}'", path.string());
    return nullptr;
  }
  file->SavedText = file->Text;
  file->SavedTime = DiskTime(path);
  file->ReadOnly = !IsWritable(path);

  file->Editor = std::make_unique<CodeEditor>();
  const std::string language = LanguageServers::LanguageForPath(path);
  file->Editor->SetLanguage(language);
  if (LanguageServers::FindDefinition(language))
    file->Editor->SetDocument(PathToUri(path));
  file->Editor->SetReadOnly(file->ReadOnly);
  file->Editor->OnOpenLocation = [](const CodeLocation &location) {
    std::error_code ec;
    if (!location.Path.empty() && std::filesystem::is_regular_file(location.Path, ec))
      SourcesPanel::Open(location.Path, location.Range.Start);
  };
  // Vim's :w :q, H / L, <Space>h: on the tab showing this file.
  file->Editor->OnAction = [this, path](VimHost::Action action) {
    const int tab = FindTab(path);
    return tab >= 0 && HandleAction(tab, (int)action);
  };
  m_Files.push_back(std::move(file));
  return m_Files.back().get();
}

// ---- Opening ---------------------------------------------------------------------------------

void SourcesPanel::Open(const std::filesystem::path &rawPath, std::optional<TextPosition> at) {
  CE_PROFILE_FUNCTION();
  auto panel = PanelManager::Get().GetPanel<SourcesPanel>(kPanelID);
  if (!panel)
    return;
  panel->OpenFile(Normalize(rawPath), at);
  PanelData &data = PanelManager::Get().GetPanelData(kPanelID);
  if (!data.IsOpen)
    panel->m_DockToViewport = true;
  panel->m_FocusPending = true;
  data.IsOpen = true;
  PanelManager::Get().Serialize(); // what's open survives even if the editor doesn't quit cleanly
}

int SourcesPanel::FindTab(const std::filesystem::path &shown) const {
  CE_PROFILE_FUNCTION();
  for (int t = 0; t < (int)m_Tabs.size(); ++t)
    if (m_Tabs[t].Path == shown)
      return t;
  return -1;
}

void SourcesPanel::OpenFile(const std::filesystem::path &path, std::optional<TextPosition> at) {
  CE_PROFILE_FUNCTION();
  SourceFile *file = Load(path);
  if (!file)
    return;
  if (at)
    file->Editor->GoTo(*at);
  else
    file->Editor->Focus();
  // Already a tab: show that one.
  if (const int t = FindTab(path); t >= 0) {
    SelectTab(t);
    return;
  }
  // The other half of a tab (its header, its source): that tab swaps to it.
  for (int t = 0; t < (int)m_Tabs.size(); ++t)
    if (const auto other = Counterpart(m_Tabs[t].Path); other && Normalize(*other) == path) {
      m_Tabs[t].Path = path;
      SelectTab(t);
      return;
    }
  // A new window, docked beside the file last used (or in the panel).
  Tab tab;
  tab.Path = path;
  tab.DockTarget = m_DockspaceID;
  if (const int last = FindTab(m_LastUsed); last >= 0)
    if (ImGuiWindow *window = ImGui::FindWindowByID(m_Tabs[last].WindowID); window && window->DockId)
      tab.DockTarget = window->DockId;
  m_Tabs.push_back(tab);
  SelectTab((int)m_Tabs.size() - 1);
}

void SourcesPanel::SelectTab(int index) {
  CE_PROFILE_FUNCTION();
  if (index < 0 || index >= (int)m_Tabs.size())
    return;
  m_Tabs[index].FocusRequest = true;
  m_LastUsed = m_Tabs[index].Path;
  if (SourceFile *f = Find(m_Tabs[index].Path))
    f->Editor->Focus();
}

void SourcesPanel::CycleTab(int index, int step) {
  CE_PROFILE_FUNCTION();
  if (index < 0 || index >= (int)m_Tabs.size())
    return;
  // The tabs beside it in its dock node, in the order shown; all of them when it's floating.
  std::vector<int> order;
  ImGuiWindow *window = ImGui::FindWindowByID(m_Tabs[index].WindowID);
  if (window && window->DockNode && window->DockNode->TabBar) {
    for (const ImGuiTabItem &item : window->DockNode->TabBar->Tabs)
      for (int t = 0; t < (int)m_Tabs.size(); ++t)
        if (item.Window && item.Window->ID == m_Tabs[t].WindowID)
          order.push_back(t);
  } else {
    for (int t = 0; t < (int)m_Tabs.size(); ++t)
      order.push_back(t);
  }
  const auto at = std::find(order.begin(), order.end(), index);
  if (order.size() < 2 || at == order.end())
    return;
  const int n = (int)order.size();
  SelectTab(order[((int)(at - order.begin()) + step % n + n) % n]);
}

bool SourcesPanel::TabDirty(const std::filesystem::path &shown) {
  CE_PROFILE_FUNCTION();
  if (SourceFile *f = Find(shown); f && f->Dirty())
    return true;
  if (const auto other = Counterpart(shown))
    if (SourceFile *f = Find(Normalize(*other)); f && f->Dirty())
      return true;
  return false;
}

void SourcesPanel::SwapHeaderSource(int index) {
  CE_PROFILE_FUNCTION();
  if (index < 0 || index >= (int)m_Tabs.size())
    return;
  const auto other = Counterpart(m_Tabs[index].Path);
  if (!other)
    return;
  const std::filesystem::path path = Normalize(*other);
  // Shown in a tab of its own already: go there instead.
  if (const int t = FindTab(path); t >= 0) {
    SelectTab(t);
    return;
  }
  if (!Load(path))
    return;
  m_Tabs[index].Path = path; // the same tab, the other file (both stay loaded, edits and all)
  SelectTab(index);
}

// ---- Saving ----------------------------------------------------------------------------------

bool SourcesPanel::Save(SourceFile &file) {
  CE_PROFILE_FUNCTION();
  if (file.ReadOnly)
    return false;
  // Settings > Code Editor: trailing whitespace, final newline.
  file.Text = ApplySaveCleanup(file.Text, CodeEditor::GetSettings());
  // Written beside it, then swapped in: a failed write never leaves half a file.
  std::filesystem::path temp = file.Path;
  temp += ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out || !(out << file.Text) || !out.flush()) {
      CE_API_ERROR("Couldn't save '{}'", file.Path.string());
      std::error_code ec;
      std::filesystem::remove(temp, ec);
      return false;
    }
  }
  std::error_code ec;
  std::filesystem::rename(temp, file.Path, ec);
  if (ec) {
    CE_API_ERROR("Couldn't save '{}': {}", file.Path.string(), ec.message());
    std::filesystem::remove(temp, ec);
    return false;
  }
  file.SavedText = file.Text;
  file.SavedTime = DiskTime(file.Path);
  file.ChangedOnDisk = false;
  file.Editor->NotifySaved();
  return true;
}

void SourcesPanel::Reload(SourceFile &file) {
  CE_PROFILE_FUNCTION();
  std::string text;
  if (!ReadFile(file.Path, text))
    return;
  file.Text = file.SavedText = text; // (the editor takes it as one undoable change)
  file.SavedTime = DiskTime(file.Path);
  file.ChangedOnDisk = false;
}

void SourcesPanel::CheckDisk(SourceFile &file) {
  CE_PROFILE_FUNCTION();
  const auto time = DiskTime(file.Path);
  if (time == file.SavedTime || time == std::filesystem::file_time_type::min())
    return;
  std::string text;
  if (!ReadFile(file.Path, text))
    return;
  file.SavedTime = time;
  if (text == file.SavedText)
    return; // touched, not changed
  if (file.Dirty())
    file.ChangedOnDisk = true; // ask (the banner above the text)
  else
    file.Text = file.SavedText = text;
}

// ---- Closing ---------------------------------------------------------------------------------

void SourcesPanel::RequestCloseTab(int index, bool force) {
  CE_PROFILE_FUNCTION();
  if (index < 0 || index >= (int)m_Tabs.size())
    return;
  // The tab's file and its other half (if loaded and not shown in another tab) go with it.
  std::vector<std::filesystem::path> dirty;
  auto consider = [&](const std::filesystem::path &path) {
    SourceFile *f = Find(path);
    if (!f || !f->Dirty())
      return;
    for (int t = 0; t < (int)m_Tabs.size(); ++t)
      if (t != index && m_Tabs[t].Path == path)
        return; // still shown elsewhere
    dirty.push_back(path);
  };
  consider(m_Tabs[index].Path);
  if (const auto other = Counterpart(m_Tabs[index].Path))
    consider(Normalize(*other));
  if (!dirty.empty() && !force) {
    m_ClosePrompt = {m_Tabs[index].Path, dirty};
    m_OpenClosePrompt = true;
    return;
  }
  CloseTab(index);
}

void SourcesPanel::CloseTab(int index) {
  CE_PROFILE_FUNCTION();
  if (index < 0 || index >= (int)m_Tabs.size())
    return;
  m_Tabs.erase(m_Tabs.begin() + index);
  UnloadUnused();
}

void SourcesPanel::UnloadUnused() {
  CE_PROFILE_FUNCTION();
  // Files no tab shows (nor is the other half of): closed, unless they have unsaved edits.
  std::erase_if(m_Files, [&](const std::unique_ptr<SourceFile> &f) {
    for (const Tab &t : m_Tabs) {
      if (t.Path == f->Path)
        return false;
      if (const auto other = Counterpart(t.Path); other && Normalize(*other) == f->Path && f->Dirty())
        return false;
    }
    return true;
  });
}

// Vim's :w :q, H / L, <Space>h... for the tab they were typed in.
bool SourcesPanel::HandleAction(int index, int raw) {
  CE_PROFILE_FUNCTION();
  using A = VimHost::Action;
  if (index < 0 || index >= (int)m_Tabs.size())
    return false;
  SourceFile *file = Find(m_Tabs[index].Path);
  switch ((A)raw) {
  case A::Save:
    return file && Save(*file);
  case A::SaveAndClose:
    if (file && !Save(*file))
      return false;
    RequestCloseTab(index, false);
    return true;
  case A::Close:
    RequestCloseTab(index, false);
    return true;
  case A::ForceClose:
    if (file)
      Reload(*file); // the edits are dropped
    CloseTab(index);
    return true;
  case A::NextTab:
    CycleTab(index, 1);
    return true;
  case A::PrevTab:
    CycleTab(index, -1);
    return true;
  case A::SwitchHeaderSource:
    SwapHeaderSource(index);
    return true;
  default:
    return false;
  }
}

// ---- State -----------------------------------------------------------------------------------

void SourcesPanel::SaveState(YAML::Emitter &out) const {
  CE_PROFILE_FUNCTION();
  // (Where each tab is docked is ImGui's: imgui.ini.)
  out << YAML::Key << "Tabs" << YAML::Value << YAML::BeginSeq;
  for (const Tab &t : m_Tabs)
    out << t.Path.string();
  out << YAML::EndSeq;
  out << YAML::Key << "LastUsed" << YAML::Value << m_LastUsed.string();
  out << YAML::Key << "Files" << YAML::Value << YAML::BeginSeq;
  for (const auto &f : m_Files) {
    out << YAML::BeginMap;
    out << YAML::Key << "Path" << YAML::Value << f->Path.string();
    const TextPosition cursor = f->Editor->GetCursor();
    out << YAML::Key << "Line" << YAML::Value << cursor.Line;
    out << YAML::Key << "Column" << YAML::Value << cursor.Column;
    if (f->Dirty()) // kept until it's saved or discarded, even across a restart
      out << YAML::Key << "Unsaved" << YAML::Value << YAML::Literal << f->Text;
    out << YAML::EndMap;
  }
  out << YAML::EndSeq;
}

void SourcesPanel::LoadState(const YAML::Node &state) {
  CE_PROFILE_FUNCTION();
  m_Files.clear();
  m_Tabs.clear();
  std::error_code ec;
  if (const YAML::Node files = state["Files"]) {
    for (const YAML::Node &f : files) {
      const std::filesystem::path path = f["Path"].as<std::string>("");
      if (path.empty() || !std::filesystem::is_regular_file(path, ec))
        continue;
      SourceFile *file = Load(path);
      if (!file)
        continue;
      if (const YAML::Node unsaved = f["Unsaved"])
        file->Text = unsaved.as<std::string>(file->Text);
      file->Editor->GoTo({f["Line"].as<int>(0), f["Column"].as<int>(0)});
    }
  }
  auto addTab = [&](const std::string &path) {
    if (!path.empty() && Find(path) && FindTab(path) < 0)
      m_Tabs.push_back(Tab{path});
  };
  if (const YAML::Node tabs = state["Tabs"]; tabs && tabs.IsSequence()) {
    for (const YAML::Node &t : tabs)
      addTab(t.as<std::string>(""));
  } else if (const YAML::Node panes = state["Panes"]; panes && panes.IsSequence()) {
    for (const YAML::Node &p : panes) // the split panes this replaced: one list
      for (const YAML::Node &t : p["Tabs"])
        addTab(t.as<std::string>(""));
  } else { // the earliest format: every file a tab
    for (const auto &f : m_Files)
      addTab(f->Path.string());
  }
  m_LastUsed = state["LastUsed"].as<std::string>("");
}

// ---- Drawing ---------------------------------------------------------------------------------

void SourcesPanel::OnImGuiRender(bool &isOpen) {
  CE_PROFILE_FUNCTION();
  ImGui::SetNextWindowSize(ImVec2(960.0f, 640.0f), ImGuiCond_FirstUseEver);
  // Just opened: a tab beside the scene Viewport (floating if the Viewport isn't docked).
  if (m_DockToViewport) {
    if (ImGuiWindow *viewport = ImGui::FindWindowByName("Viewport"); viewport && viewport->DockId)
      ImGui::SetNextWindowDockID(viewport->DockId, ImGuiCond_Always);
    m_DockToViewport = false;
  }
  const bool focus = m_FocusPending;
  if (focus)
    ImGui::SetNextWindowFocus();
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  const bool visible = ImGui::Begin("Sources", &isOpen, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar();
  if (visible)
    s_PanelShownFrame = ImGui::GetFrameCount();
  if (focus) {
    ImGuiWindow *window = ImGui::GetCurrentWindow();
    if (window->DockNode && window->DockNode->TabBar)
      window->DockNode->TabBar->NextSelectedTabId = window->TabId;
    m_FocusPending = false;
  }
  // The files dock in here. Kept alive while the panel is hidden behind another tab, so they
  // stay put (hidden with it).
  if (!visible || m_Tabs.empty()) {
    if (visible) {
      ImGui::SetCursorPos(ImVec2(8.0f, 8.0f));
      ImGui::BeginGroup();
      ImGui::TextDisabled("No source files open.");
      ImGui::TextDisabled("Double-click a script in the Assets panel to edit it here.");
      ImGui::EndGroup();
    }
    ImGui::DockSpace(m_DockspaceID, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_KeepAliveOnly);
  } else {
    ImGui::DockSpace(m_DockspaceID, ImGui::GetContentRegionAvail());
  }
  ImGui::End();

  // Changes made outside the editor (another editor, a git checkout...).
  if (ImGui::GetTime() - m_LastDiskCheck > kDiskCheckInterval) {
    m_LastDiskCheck = ImGui::GetTime();
    for (auto &f : m_Files)
      CheckDisk(*f);
  }

  int closeTab = -1;
  for (int t = 0; t < (int)m_Tabs.size(); ++t)
    DrawTab(t, closeTab);
  if (closeTab >= 0)
    RequestCloseTab(closeTab, false);
  CollapseEmptyCentralNode();

  // (Not tied to a window's ID: a file floating elsewhere can ask too.)
  ImGui::PushOverrideID(ImHashStr("SourcesPanel##Prompts"));
  DrawClosePrompt();
  ImGui::PopID();
}

void SourcesPanel::DrawTab(int index, int &closeTab) {
  CE_PROFILE_FUNCTION();
  Tab &tab = m_Tabs[index];
  if (tab.DockTarget) {
    ImGui::SetNextWindowDockID(tab.DockTarget, ImGuiCond_Always);
    tab.DockTarget = 0;
  } else {
    ImGui::SetNextWindowDockID(m_DockspaceID, ImGuiCond_FirstUseEver); // one imgui.ini doesn't know
  }
  if (tab.FocusRequest) {
    ImGui::SetNextWindowFocus();
    tab.FocusRequest = false;
  }
  // The ID stays with the tab while it swaps between a .cpp and its .h.
  std::filesystem::path id = tab.Path;
  id.replace_extension();
  const std::string name = tab.Path.filename().string() + "###Source:" + id.generic_string();
  ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse;
  if (TabDirty(tab.Path))
    flags |= ImGuiWindowFlags_UnsavedDocument;
  bool open = true;
  ImGui::SetNextWindowSize(ImVec2(720.0f, 560.0f), ImGuiCond_FirstUseEver);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 4.0f));
  const bool visible = ImGui::Begin(name.c_str(), &open, flags);
  ImGui::PopStyleVar();
  tab.WindowID = ImGui::GetCurrentWindow()->ID;
  // Showing (so the scene panels step aside) only where it can be seen: in the Sources panel
  // while that's the tab in front, or docked somewhere of its own. A file in the panel's
  // dockspace kept alive behind another tab can report visible on a frame the layout is
  // rebuilt; counting that hid the Hierarchy and Inspector, which rebuilt the layout again: they
  // flickered open and closed.
  if (visible) {
    ImGuiWindow *window = ImGui::GetCurrentWindow();
    const bool inPanel = window->DockNode && ImGui::DockNodeGetRootNode(window->DockNode)->ID == m_DockspaceID;
    if (!inPanel || s_PanelShownFrame == ImGui::GetFrameCount())
      s_ShownFrame = ImGui::GetFrameCount();
  }
  if (!open)
    closeTab = index;
  SourceFile *file = Find(tab.Path);
  if (!visible || !file) {
    ImGui::End();
    return;
  }
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
    m_LastUsed = tab.Path;

  DrawToolbar(index, *file);
  if (file->ChangedOnDisk) {
    ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Warning);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("This file changed on disk.");
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::SmallButton("Load the disk version"))
      Reload(*file);
    ImGui::SameLine();
    if (ImGui::SmallButton("Keep mine"))
      file->ChangedOnDisk = false;
  }
  if (file->Editor->IsFocused() && ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_S, false))
    Save(*file);

  ImGui::PushStyleColor(ImGuiCol_FrameBg, EditorTheme::BgDeep);
  ImGui::PushID(file->Path.string().c_str());
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  EditorFonts::Push(EditorFontSlot::CodeEditor);
  file->Editor->Draw("##Source", file->Text, ImVec2(avail.x, std::max(50.0f, avail.y)));
  EditorFonts::Pop();
  ImGui::PopID();
  ImGui::PopStyleColor();
  ImGui::End();
}

// A dockspace keeps its central node even when it's empty: closing every file on one side of a
// split would leave a blank area. The files of another side move into it instead (next frame),
// which closes the split.
void SourcesPanel::CollapseEmptyCentralNode() {
  CE_PROFILE_FUNCTION();
  ImGuiDockNode *root = ImGui::DockBuilderGetNode(m_DockspaceID);
  if (!root || !root->IsSplitNode() || !root->CentralNode || !root->CentralNode->Windows.empty())
    return;
  // The first leaf holding any of our files.
  std::vector<ImGuiDockNode *> stack{root};
  while (!stack.empty()) {
    ImGuiDockNode *node = stack.back();
    stack.pop_back();
    if (node->IsLeafNode() && node != root->CentralNode && !node->Windows.empty()) {
      bool moved = false;
      for (Tab &t : m_Tabs)
        for (ImGuiWindow *window : node->Windows)
          if (window->ID == t.WindowID) {
            t.DockTarget = root->CentralNode->ID;
            moved = true;
          }
      if (moved)
        return;
    }
    for (ImGuiDockNode *child : node->ChildNodes)
      if (child)
        stack.push_back(child);
  }
}

void SourcesPanel::DrawToolbar(int tab, SourceFile &file) {
  CE_PROFILE_FUNCTION();
  CodeEditor &editor = *file.Editor;
  ImGui::BeginDisabled(!file.Dirty() || file.ReadOnly);
  if (ImGui::Button("Save"))
    Save(file);
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip(file.ReadOnly ? "This file is read-only" : file.Dirty() ? "Write the file (Ctrl+S)" : "No unsaved changes");

  ImGui::SameLine();
  ImGui::BeginDisabled(!editor.CanFormat());
  if (ImGui::Button("Format"))
    editor.Format();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("Format the file with the language server (Ctrl+Shift+I, Vim: <Space>cf).\nclangd follows a .clang-format if the project has one.");

  if (const auto other = Counterpart(file.Path)) {
    ImGui::SameLine();
    const bool toHeader = other->extension().string().starts_with(".h");
    if (ImGui::Button(toHeader ? "Header" : "Source"))
      SwapHeaderSource(tab);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
      ImGui::SetTooltip("Show %s in this tab (Vim: <Space>h)", other->filename().string().c_str());
  }
  ImGui::SameLine(0.0f, 14.0f);
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s%s", DisplayPath(file.Path).c_str(), file.ReadOnly ? "  (read-only)" : "");

  // Right: line/column, problems, the language server.
  const TextPosition cursor = editor.GetCursor();
  const int errors = editor.CountDiagnostics(DiagnosticSeverity::Error);
  const int warnings = editor.CountDiagnostics(DiagnosticSeverity::Warning);
  char right[96];
  std::snprintf(right, sizeof(right), "Ln %d, Col %d", cursor.Line + 1, cursor.Column + 1);
  const std::string status = editor.GetServerStatus();
  const float dot = ImGui::GetFontSize() * 0.6f;
  const float problemsW = (errors || warnings) ? ImGui::CalcTextSize("00 errors  00 warnings").x + 12.0f : 0.0f;
  const float width = ImGui::CalcTextSize(right).x + problemsW + dot + 24.0f;
  ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 12.0f, ImGui::GetContentRegionMax().x - width));
  ImGui::TextDisabled("%s", right);
  if (errors) {
    ImGui::SameLine(0.0f, 12.0f);
    ImGui::TextColored(EditorTheme::Error, "%d error%s", errors, errors == 1 ? "" : "s");
  }
  if (warnings) {
    ImGui::SameLine(0.0f, errors ? 8.0f : 12.0f);
    ImGui::TextColored(EditorTheme::Warning, "%d warning%s", warnings, warnings == 1 ? "" : "s");
  }
  ImGui::SameLine(0.0f, 10.0f);
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const ImVec4 color = editor.IsServerReady()                          ? EditorTheme::Success
                       : status.find("starting") != std::string::npos ? EditorTheme::TextDisabled
                       : status.find("No language") == 0             ? EditorTheme::TextDisabled
                                                                        : EditorTheme::Warning;
  ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + dot * 0.5f, p.y + ImGui::GetTextLineHeight() * 0.5f + 2.0f),
                                              dot * 0.5f, ImGui::GetColorU32(color));
  ImGui::Dummy(ImVec2(dot, ImGui::GetTextLineHeight()));
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s", status.c_str());
}

void SourcesPanel::DrawClosePrompt() {
  CE_PROFILE_FUNCTION();
  constexpr const char *kTitle = "Unsaved Changes##Sources";
  if (m_OpenClosePrompt) {
    ImGui::OpenPopup(kTitle);
    m_OpenClosePrompt = false;
  }
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  if (!ImGui::BeginPopupModal(kTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove))
    return;
  const int promptTab = FindTab(m_ClosePrompt.Tab);
  if (promptTab < 0) {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  for (const auto &path : m_ClosePrompt.Dirty)
    ImGui::Text("'%s' has unsaved changes.", path.filename().string().c_str());
  ImGui::TextDisabled("Save them before closing?");
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  const ImVec2 button(100.0f, 0.0f);
  bool close = false, done = false;
  if (ImGui::Button("Save", button)) {
    close = true;
    for (const auto &path : m_ClosePrompt.Dirty)
      if (SourceFile *f = Find(path))
        close &= Save(*f);
    done = true;
  }
  ImGui::SameLine();
  if (ImGui::Button("Discard", button)) {
    for (const auto &path : m_ClosePrompt.Dirty)
      if (SourceFile *f = Find(path))
        Reload(*f); // back to what's on disk
    close = done = true;
  }
  ImGui::SameLine();
  if (ImGui::Button("Cancel", button) || ImGui::IsKeyPressed(ImGuiKey_Escape))
    done = true;
  if (done) {
    if (close)
      CloseTab(promptTab);
    m_ClosePrompt = {};
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

} // namespace CatEngine
