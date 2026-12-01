catmodule_add(CodeEditor
  DISPLAY_NAME "Code Editor"
  DESCRIPTION "The Sources panel: scripts and text files with highlighting, VS Code or Vim keys, and language servers (clangd, glsl_analyzer)."
  SOURCES
    src/CodeEditor/CodeEditorModule.cpp
    src/CodeEditor/CodeEditorSettingsPages.cpp
    src/CodeEditor/CodeEditor.cpp
    src/CodeEditor/SyntaxHighlighter.cpp
    src/CodeEditor/TextDocument.cpp
    src/CodeEditor/VimMode.cpp
    src/CodeEditor/SourcesPanel.cpp
    src/CodeEditor/LanguageServer/LanguageClient.cpp
    src/CodeEditor/LanguageServer/LanguageServerProcess.cpp
    src/CodeEditor/LanguageServer/LanguageServers.cpp
)
