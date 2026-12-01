#include "cepch.h" // IWYU pragma: keep

#include "TextureEditor/TextureEditorPanel.h"

#include "CatEngine/Editor/EditorExtensions.h"
#include "CatEngine/Editor/PanelManager.h"
#include "CatEngine/Module/EngineModule.h"

namespace CatEngine {

// A texture's material maps (normal, metallic / roughness, occlusion, emission, height), made
// from it, saved as textures and put together as a material.
class TextureEditorModule : public EngineModule {
public:
  void OnLoad() override {
    PanelManager::Get().AddPanel<TextureEditorPanel>("TextureEditorPanel", false);
    EditorExtensions::RegisterAssetOpener(AssetType::Texture2D, "Open in Texture Editor",
                                          [](AssetHandle handle) { TextureEditorPanel::Open(handle); });
    EditorExtensions::RegisterKeyboardCapture([] { return TextureEditorPanel::IsFocused(); });
    EditorExtensions::RegisterEditingFocus([] { return TextureEditorPanel::IsShowing(); });
  }
};

} // namespace CatEngine

CE_DECLARE_MODULE(CatEngine::TextureEditorModule)
