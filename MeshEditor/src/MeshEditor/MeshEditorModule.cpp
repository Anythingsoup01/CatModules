#include "cepch.h" // IWYU pragma: keep

#include "MeshEditor/MeshEditorPanel.h"

#include "CatEngine/Editor/EditorExtensions.h"
#include "CatEngine/Editor/PanelManager.h"
#include "CatEngine/Module/EngineModule.h"

namespace CatEngine {

// Meshes in a view of their own (and, as it grows, modelling, UV mapping and texture painting).
class MeshEditorModule : public EngineModule {
public:
  void OnLoad() override {
    PanelManager::Get().AddPanel<MeshEditorPanel>("MeshEditorPanel", false);
    EditorExtensions::RegisterAssetOpener(AssetType::Mesh, "Open in Mesh Editor",
                                          [](AssetHandle handle) { MeshEditorPanel::Open(handle); });
  }
};

} // namespace CatEngine

CE_DECLARE_MODULE(CatEngine::MeshEditorModule)
