catmodule_add(ShaderEditor
  DISPLAY_NAME "Shader Editor"
  DESCRIPTION "Edit shader assets as code or as a node graph, with a live preview."
  REQUIRES CodeEditor
  SOURCES
    src/ShaderEditor/ShaderEditorModule.cpp
    src/ShaderEditor/ShaderEditorPanel.cpp
)
