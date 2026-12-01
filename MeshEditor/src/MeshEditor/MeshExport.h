#pragma once

#include "CatEngine/Renderer/PolyMesh.h"

#include <filesystem>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------------------------
// Export for other modelling programs (Blender, Maya, 3ds Max, ZBrush, Substance...).
//
// Wavefront OBJ, the format every one of them reads: faces kept as they are (quads, n-gons),
// shared positions, UVs and shading normals per corner, a group per material. Beside it a .mtl
// with each material's colour, roughness and metallic (Pr / Pm, which Blender reads) and, if
// given, its base colour texture (map_Kd, relative to the .obj).
// ---------------------------------------------------------------------------------------------
namespace CatEngine::MeshExport {

// `textures[i]`: material i's base colour image (empty: none).
bool WriteOBJ(const PolyMesh &mesh, const std::filesystem::path &path, const std::vector<std::filesystem::path> &textures,
              std::string &error);

// glTF 2.0 binary (.glb), what Blender, Godot, Unity, Unreal and three.js read best: the shaded
// mesh (triangles, a primitive per material) with metal / roughness PBR materials and their
// images (PNG) inside the one file.
struct MaterialImages {
  std::filesystem::path BaseColor;
  std::filesystem::path MetallicRoughness; // G roughness, B metallic (glTF's layout)
  std::filesystem::path Normal;
};
// `images[i]`: material i's images (missing or short: none). With images, the factors they
// scale are 1 (the image holds the values).
bool WriteGLB(const PolyMesh &mesh, const std::filesystem::path &path, const std::vector<MaterialImages> &images,
              std::string &error);

} // namespace CatEngine::MeshExport
