#include "cepch.h" // IWYU pragma: keep

#include "ShaderEditor/ShaderEditorPanel.h"

#include "CatEngine/Editor/EditorExtensions.h"
#include "CatEngine/Editor/PanelManager.h"
#include "CatEngine/Module/EngineModule.h"

namespace CatEngine {

// Shader assets as code or a node graph, with a live preview. Its code view is the Code Editor
// module's editor.
class ShaderEditorModule : public EngineModule {
public:
  void OnLoad() override {
    PanelManager::Get().AddPanel<ShaderEditorPanel>("ShaderEditorPanel", false);
    EditorExtensions::RegisterAssetOpener(AssetType::Shader, "Open in Shader Editor",
                                          [](AssetHandle handle) { ShaderEditorPanel::Open(handle); });
    EditorExtensions::RegisterAssetOpener(AssetType::Material, "Edit Material",
                                          [](AssetHandle handle) { ShaderEditorPanel::OpenMaterial(handle); });
    EditorExtensions::RegisterKeyboardCapture([] { return ShaderEditorPanel::IsFocused(); });
    EditorExtensions::RegisterEditingFocus([] { return ShaderEditorPanel::IsShowing(); });
  }
};

} // namespace CatEngine

CE_DECLARE_MODULE(CatEngine::ShaderEditorModule)
