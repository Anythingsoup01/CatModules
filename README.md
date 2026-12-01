# CatModules

Optional features for [CatEngine](https://github.com/Anythingsoup01/CatEngine-CPP), each built as
its own shared library. The editor loads the enabled ones when it starts, so turning a module on
or off takes a restart, not a rebuild.

| Module | What it adds | Needs |
|---|---|---|
| `CodeEditor` | The Sources panel: scripts and text files with highlighting, VS Code or Vim (LazyVim) keys, and language servers (clangd, glsl_analyzer) | |
| `ShaderEditor` | Shader assets as code or a node graph (sprite, lit mesh or unlit mesh targets), with a live 2D or 3D preview; the material editor (a material's maps, UVs and emission beside its shader) | `CodeEditor` |
| `MeshEditor` | Model meshes (Blender-style edit mode, tool strip and sidebar: select, move / rotate / scale, extrude, inset, loop cut, bevel, knife, delete, merge), map UVs (seams, LSCM unwrap, smart / cube / view projection, packing, a UV editor), paint textures Substance-style (layers; colour, roughness, metallic and height; stencils), export glTF or OBJ | |
| `TextureEditor` | Paint textures (brush, eraser, fill; new blank ones), and make their material maps (normal, metallic / roughness, occlusion, emission, height) and a material from them | |

## Turning modules on and off

`Modules.ini` at the CatEngine repo root, or **Edit > Settings > Modules** in the editor
(which has **Restart Now**):

```ini
CodeEditor=ON
ShaderEditor=OFF
```

A module that isn't listed loads. A module whose requirement is off doesn't load (the editor
says why). Panels of a module that's off keep their saved state until it's back.

To leave a module out of the build entirely: `-DCATMODULES_BUILD_<Name>=OFF`.

## Layout

```
cmake/CatModule.cmake     catmodule_add(): a module's library and manifest
<Name>/CMakeLists.txt     catmodule_add(<Name> DISPLAY_NAME ... DESCRIPTION ... SOURCES ... REQUIRES ...)
<Name>/src/<Name>/        its code, included as "<Name>/..."
```

Each module builds `<Name>.so` and a manifest, `<Name>.module`, into `build/Modules/`, which is
where CatEngine's `ModuleManager` looks. `$CE_MODULES_PATH` adds more places to look.

## Writing a module

```cpp
#include "CatEngine/Module/EngineModule.h"
#include "CatEngine/Editor/EditorExtensions.h"
#include "CatEngine/Editor/PanelManager.h"

class MyModule : public CatEngine::EngineModule {
  void OnLoad() override {                   // add panels, register hooks
    CatEngine::PanelManager::Get().AddPanel<MyPanel>("MyPanel", false);
    CatEngine::EditorExtensions::RegisterAssetOpener(CatEngine::AssetType::Mesh, "Open in My Panel",
                                                     [](CatEngine::AssetHandle h) { MyPanel::Open(h); });
  }
  void OnUpdate(CatEngine::Time) override {} // every editor frame
  void OnUnload() override {}                // the editor is closing
};
CE_DECLARE_MODULE(MyModule)
```

Modules reach the editor through the engine's API (`PanelManager`, `AssetManager`, ...) and hook
in where the core offers it, in `EditorExtensions`:

- **Asset openers:** what opens an asset type (double-click, "Open in ...").
- **File openers:** what opens a file that isn't an asset (scripts, text).
- **Settings pages:** extra pages in Edit > Settings.
- **Keyboard capture:** "a text editor has the keyboard", so the editor's shortcuts step aside.

Then add it to `CMakeLists.txt` here (after the modules it needs).
