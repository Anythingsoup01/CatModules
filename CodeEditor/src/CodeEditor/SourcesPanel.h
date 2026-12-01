#pragma once

#include "CatEngine/Editor/EditorPanel.h"
#include "CodeEditor/LanguageServer/CodeTypes.h"

#include <imgui.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace CatEngine {

class CodeEditor;

// ---------------------------------------------------------------------------------------------
// "Sources": the project's source files (scripts, and any text file), edited with CodeEditor:
// highlighting, VS Code or Vim keys, and a language server (clangd for C++, rooted at the asset
// folder where the script build writes compile_commands.json).
//
// - Each open file is a window docked in the panel (a dockspace): drag its tab to a side to put
//   files side by side, or out of the panel altogether. Where they are is kept (imgui.ini).
// - Double-click a script in the Assets panel to open it; go to definition opens the file it
//   lands in. A new file opens beside the one last used.
// - Header / Source swaps the tab between a .cpp and its .h (both stay open, edits and undo kept).
// - Ctrl+S saves the tab; Vim's :w :q :wq, H / L (tabs) and <Space>h (header) work too.
// - A file changed on disk reloads when it has no unsaved edits (and asks when it has).
// - Open tabs, and unsaved edits, survive restarts.
// ---------------------------------------------------------------------------------------------
class SourcesPanel : public EditorPanel {
public:
  SourcesPanel();
  ~SourcesPanel() override;

  void OnImGuiRender(bool &isOpen) override;
  void SaveState(YAML::Emitter &out) const override;
  void LoadState(const YAML::Node &state) override;

  // Opens a file (or shows it where it's already open), optionally at a position.
  static void Open(const std::filesystem::path &path, std::optional<TextPosition> at = std::nullopt);
  static bool CanOpen(const std::filesystem::path &path); // text files Sources edits
  bool HasUnsavedChanges() const;
  static bool IsFocused(); // a Sources tab has keyboard focus (Ctrl+S is the tab's, not the scene's)
  static bool IsShowing(); // a file's tab is the one showing (the scene panels step aside)

private:
  struct SourceFile;
  // An open file's window. Its ID is the path without the extension, so it keeps its place when
  // Header / Source swaps it between the two.
  struct Tab {
    std::filesystem::path Path; // the file shown
    ImGuiID WindowID = 0;       // (once drawn)
    ImGuiID DockTarget = 0;     // dock it here on its next frame (new tabs, an emptied side)
    bool FocusRequest = false;
  };

  SourceFile *Find(const std::filesystem::path &path);
  SourceFile *Load(const std::filesystem::path &path);
  void OpenFile(const std::filesystem::path &path, std::optional<TextPosition> at);
  bool Save(SourceFile &file);
  void Reload(SourceFile &file);
  void CheckDisk(SourceFile &file);
  bool TabDirty(const std::filesystem::path &shown);
  int FindTab(const std::filesystem::path &shown) const;
  void SwapHeaderSource(int tab);
  void SelectTab(int tab);
  void CycleTab(int tab, int step); // the next / previous tab where this one is docked
  void RequestCloseTab(int tab, bool force);
  void CloseTab(int tab);
  void UnloadUnused();
  bool HandleAction(int tab, int action);
  void DrawTab(int tab, int &closeTab);
  void DrawToolbar(int tab, SourceFile &file);
  void CollapseEmptyCentralNode();
  void DrawClosePrompt();

private:
  std::vector<std::unique_ptr<SourceFile>> m_Files; // loaded (shown, or the other half of a tab)
  std::vector<Tab> m_Tabs;
  std::filesystem::path m_LastUsed;                 // the tab last focused: new files open beside it
  ImGuiID m_DockspaceID = 0;
  // A tab whose close waits on "save changes?"
  struct ClosePrompt {
    std::filesystem::path Tab; // what it shows
    std::vector<std::filesystem::path> Dirty;
  } m_ClosePrompt;
  bool m_OpenClosePrompt = false;
  bool m_DockToViewport = false;
  bool m_FocusPending = false;
  double m_LastDiskCheck = 0.0;
};

} // namespace CatEngine
