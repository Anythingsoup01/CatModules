#include "cepch.h" // IWYU pragma: keep

#include "CodeEditor/CodeEditor.h"
#include "CodeEditor/CodeEditorSettingsPages.h"
#include "CodeEditor/LanguageServer/LanguageServers.h"
#include "CodeEditor/SourcesPanel.h"

#include "CatEngine/Editor/EditorExtensions.h"
#include "CatEngine/Editor/PanelManager.h"
#include "CatEngine/Module/EngineModule.h"
#include "CatEngine/Project/Project.h"

namespace CatEngine {

// The Sources panel (scripts and text files), the code editor it and the Shader Editor use,
// and their language servers.
class CodeEditorModule : public EngineModule {
public:
  void OnLoad() override {
    PanelManager::Get().AddPanel<SourcesPanel>("SourcesPanel", false);

    EditorExtensions::RegisterFileOpener({"Open in Sources",
                                          [](const std::filesystem::path &path) { return SourcesPanel::CanOpen(path); },
                                          [](const std::filesystem::path &path) { SourcesPanel::Open(path); }});
    EditorExtensions::RegisterSettingsPage({"Code Editor", EditorExtensions::SettingsSection::Project,
                                            DrawCodeEditorSettings, "Style, keys, indentation, saving"});
    EditorExtensions::RegisterSettingsPage({"Language Servers", EditorExtensions::SettingsSection::Project,
                                            DrawLanguageServerSettings, "clangd and glsl_analyzer"});
    // Ctrl+S in a Sources tab saves the file, not the scene.
    EditorExtensions::RegisterKeyboardCapture([] { return SourcesPanel::IsFocused(); });
    EditorExtensions::RegisterEditingFocus([] { return SourcesPanel::IsShowing(); });
  }

  void OnUpdate(Time) override {
    // The code editors follow the open project's settings (Settings > Code Editor).
    CodeEditor::SetSettings(!Project::GetProjectFilePath().empty() ? Project::GetConfig().CodeEditor
                                                                   : CodeEditorSettings{});
  }

  void OnUnload() override {
    LanguageServers::Shutdown(); // clangd / glsl_analyzer
  }
};

} // namespace CatEngine

CE_DECLARE_MODULE(CatEngine::CodeEditorModule)
