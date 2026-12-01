catmodule_add(TextureEditor
  DISPLAY_NAME "Texture Editor"
  DESCRIPTION "Paint textures, and make a texture's material maps (normal, metallic / roughness, occlusion, emission, height) and a material from them."
  SOURCES
    src/TextureEditor/TextureEditorModule.cpp
    src/TextureEditor/TextureEditorPanel.cpp
    src/TextureEditor/TextureMaps.cpp
    src/TextureEditor/Canvas.cpp
)
