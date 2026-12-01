#include "cepch.h" // IWYU pragma: keep

#include "MeshEditor/MeshEditorPanel.h"

#include "CatEngine/Editor/EditorExtensions.h"
#include "CatEngine/Editor/PanelManager.h"
#include "CatEngine/Module/EngineModule.h"

namespace CatEngine {

// Meshes: modelling them, mapping their UVs, painting their textures, exporting them.
class MeshEditorModule : public EngineModule {
public:
  void OnLoad() override {
    PanelManager::Get().AddPanel<MeshEditorPanel>("MeshEditorPanel", false);
    EditorExtensions::RegisterAssetOpener(AssetType::Mesh, "Open in Mesh Editor",
                                          [](AssetHandle handle) { MeshEditorPanel::Open(handle); });
    // G, S, X, Ctrl+Z, Ctrl+S... in the Mesh Editor are its own, not the scene's.
    EditorExtensions::RegisterKeyboardCapture([] { return MeshEditorPanel::IsFocused(); });
    EditorExtensions::RegisterEditingFocus([] { return MeshEditorPanel::IsShowing(); });
  }
};

} // namespace CatEngine

CE_DECLARE_MODULE(CatEngine::MeshEditorModule)
