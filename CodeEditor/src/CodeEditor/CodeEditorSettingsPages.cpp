#include "cepch.h" // IWYU pragma: keep

#include "CodeEditor/CodeEditorSettingsPages.h"

#include "CodeEditor/LanguageServer/LanguageServers.h"

#include "CatEngine/Editor/CodeEditorSettings.h"
#include "CatEngine/Editor/ImGui/CEImGui.h"
#include "CatEngine/Project/Project.h"

#include <imgui.h>

// Edit > Settings: the Code Editor and Language Servers pages (registered by CodeEditorModule).
namespace CatEngine {

namespace {
void SectionTitle(const char *title) {
  ImGui::Spacing();
  ImGui::SeparatorText(title);
}
} // namespace

void DrawCodeEditorSettings() {
  CE_PROFILE_FUNCTION();
  CodeEditorSettings s = Project::GetConfig().CodeEditor;
  bool changed = false;
  ImGui::TextWrapped("The Sources panel and the Shader Editor, for this project.");

  SectionTitle("Style");
  int style = (int)s.Style;
  if (ImGuiDraw::Combo("Editor Style", style, {"Generic (VS Code)", "Advanced (LazyVim)"})) {
    s.Style = (CodeEditorStyle)style;
    changed = true;
  }
  ImGui::PushTextWrapPos(0.0f);
  if (s.Style == CodeEditorStyle::Generic) {
    ImGui::TextDisabled("VS Code's keys. Ctrl+C/X/V (a whole line with nothing selected), Ctrl+Z/Y, Ctrl+/ comments, "
                        "Alt+Up/Down moves lines, Ctrl+L selects a line. Several cursors: Alt+click, Ctrl+Alt+Up/Down, "
                        "Ctrl+D (next match), Ctrl+Shift+L (all), Shift+Alt+drag (a box).");
  } else {
    ImGui::TextDisabled("Vim, set up as LazyVim: normal, insert and visual modes, counts, operators and text objects, "
                        ". to repeat, / to search, :w :q :s. LazyVim's keys: gd definition, K hover, gcc comment, "
                        "]d [d diagnostics, H / L tabs, <Space>cf format, <Space>h header/source. Pause after Space, "
                        "g, z, [ ] or an operator to see what can follow. Yanks use the system clipboard.");
  }
  ImGui::PopTextWrapPos();
  if (s.Style == CodeEditorStyle::Advanced) {
    char seq[3] = {};
    std::strncpy(seq, s.VimEscapeSequence.c_str(), 2);
    ImGuiDraw::PropertyLabel("Escape With", "Two keys typed quickly in insert mode that act as Esc, such as jk or jj.\nEmpty: off.");
    if (ImGui::InputTextWithHint("##EscapeSequence", "off (e.g. jk)", seq, sizeof(seq))) {
      s.VimEscapeSequence = std::strlen(seq) == 2 ? std::string(seq) : std::string();
      changed = true;
    }
    changed |= ImGuiDraw::CheckBox("Relative Line Numbers", s.RelativeLineNumbers);
  }

  SectionTitle("Indentation");
  ImGuiDraw::PropertyLabel("Tab Size", "Columns per indent level, and how wide a tab character is drawn");
  changed |= ImGui::SliderInt("##TabSize", &s.TabSize, CodeEditorSettings::kMinTabSize, CodeEditorSettings::kMaxTabSize);
  int indentWith = s.InsertSpaces ? 0 : 1;
  if (ImGuiDraw::Combo("Indent With", indentWith, {"Spaces", "Tabs"})) {
    s.InsertSpaces = indentWith == 0;
    changed = true;
  }
  changed |= ImGuiDraw::CheckBox("Auto Indent", s.AutoIndent);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Enter keeps the line's indent (one level more after { ( [),\n"
                      "and a closing bracket typed on an empty line lines up with its opener");

  SectionTitle("When Saving");
  changed |= ImGuiDraw::CheckBox("Trim Trailing Whitespace", s.TrimTrailingWhitespace);
  changed |= ImGuiDraw::CheckBox("Insert Final Newline", s.InsertFinalNewline);

  SectionTitle("Display");
  changed |= ImGuiDraw::CheckBox("Line Numbers", s.ShowLineNumbers);
  changed |= ImGuiDraw::CheckBox("Highlight Current Line", s.HighlightCurrentLine);

  ImGui::Spacing();
  ImGui::Spacing();
  ImGui::BeginDisabled(s == CodeEditorSettings{});
  if (ImGui::Button("Reset to Defaults")) {
    s = CodeEditorSettings{};
    changed = true;
  }
  ImGui::EndDisabled();

  if (changed) {
    s.TabSize = std::clamp(s.TabSize, CodeEditorSettings::kMinTabSize, CodeEditorSettings::kMaxTabSize);
    Project::GetConfig().CodeEditor = s;
    Project::SaveActive();
  }
}


void DrawLanguageServerSettings() {
  CE_PROFILE_FUNCTION();
  CodeEditorSettings &s = Project::GetConfig().CodeEditor;
  ImGui::TextWrapped("Language servers give the code editors completion, hover info, errors as you type, go to "
                     "definition and formatting.");
  SectionTitle("Language Servers");
  if (ImGuiDraw::CheckBox("Enabled", s.LanguageServers))
    Project::SaveActive();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("Off: highlighting only, and no server processes are started");

  ImGui::Spacing();
  if (ImGui::BeginTable("##Servers", 3, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Server", ImGuiTableColumnFlags_WidthFixed, 120.0f);
    ImGui::TableSetupColumn("Languages", ImGuiTableColumnFlags_WidthFixed, 90.0f);
    ImGui::TableSetupColumn("Status");
    ImGui::TableHeadersRow();
    for (const LanguageServerDefinition &d : LanguageServers::GetDefinitions()) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextUnformatted(d.Name.c_str());
      ImGui::TableSetColumnIndex(1);
      std::string languages;
      for (const std::string &l : d.Languages)
        languages += (languages.empty() ? "" : ", ") + l;
      ImGui::TextUnformatted(languages.c_str());
      ImGui::TableSetColumnIndex(2);
      const std::filesystem::path where = LanguageServers::Locate(d);
      ImGui::PushTextWrapPos(0.0f);
      if (where.empty())
        ImGui::TextColored(EditorTheme::Warning, "Not installed");
      else
        ImGui::TextUnformatted(LanguageServers::GetStatus(d.Languages.front()).c_str());
      ImGui::TextDisabled("%s", where.empty() ? "" : where.string().c_str());
      ImGui::PopTextWrapPos();
    }
    ImGui::EndTable();
  }
  ImGui::Spacing();
  ImGui::TextDisabled("Bundled servers: run Resources/Tools/LanguageServers/Fetch.sh. Otherwise one on PATH is used.");
}
} // namespace CatEngine
