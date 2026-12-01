catmodule_add(MeshEditor
  DISPLAY_NAME "Mesh Editor"
  DESCRIPTION "Model meshes (Blender-style edit mode and tools), map their UVs, paint their textures (Substance-style), export OBJ."
  SOURCES
    src/MeshEditor/MeshEditorModule.cpp
    src/MeshEditor/MeshEditorPanel.cpp
    src/MeshEditor/MeshOps.cpp
    src/MeshEditor/MeshOpsCut.cpp
    src/MeshEditor/MeshUV.cpp
    src/MeshEditor/MeshExport.cpp
    src/MeshEditor/TexturePainter.cpp
    src/MeshEditor/MeshEditorUVPaint.cpp
    src/MeshEditor/MeshEditorCut.cpp
)
