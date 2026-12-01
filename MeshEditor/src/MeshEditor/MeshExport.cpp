#include "cepch.h" // IWYU pragma: keep

#include "MeshEditor/MeshExport.h"

namespace CatEngine::MeshExport {

namespace {
// Material names as OBJ allows them (no spaces).
std::string SafeName(std::string name, size_t index) {
  if (name.empty())
    name = "Material" + std::to_string(index);
  for (char &c : name)
    if (std::isspace((unsigned char)c))
      c = '_';
  return name;
}
} // namespace

bool WriteOBJ(const PolyMesh &mesh, const std::filesystem::path &path, const std::vector<std::filesystem::path> &textures,
              std::string &error) {
  CE_PROFILE_FUNCTION();
  std::filesystem::path mtlPath = path;
  mtlPath.replace_extension(".mtl");
  const std::string name = path.stem().string();

  // ---- .mtl ----
  {
    std::ofstream mtl(mtlPath);
    if (!mtl) {
      error = "can't write " + mtlPath.string();
      return false;
    }
    mtl << "# CatEngine Mesh Editor\n";
    for (size_t i = 0; i < mesh.Materials.size(); ++i) {
      const MeshMaterial &m = mesh.Materials[i];
      mtl << "\nnewmtl " << SafeName(m.Name, i) << "\n";
      mtl << "Kd " << m.BaseColor.r << " " << m.BaseColor.g << " " << m.BaseColor.b << "\n";
      mtl << "d " << m.BaseColor.a << "\n";
      mtl << "Pr " << m.Roughness << "\nPm " << m.Metallic << "\n";
      mtl << "illum 2\n";
      if (i < textures.size() && !textures[i].empty()) {
        std::error_code ec;
        std::filesystem::path relative = std::filesystem::relative(textures[i], path.parent_path(), ec);
        mtl << "map_Kd " << (ec || relative.empty() ? textures[i] : relative).generic_string() << "\n";
      }
    }
  }

  // ---- .obj ----
  std::ofstream obj(path);
  if (!obj) {
    error = "can't write " + path.string();
    return false;
  }
  obj << "# CatEngine Mesh Editor\n";
  obj << "mtllib " << mtlPath.filename().string() << "\n";
  obj << "o " << SafeName(name, 0) << "\n";
  obj << std::setprecision(7);
  for (const glm::vec3 &p : mesh.Positions)
    obj << "v " << p.x << " " << p.y << " " << p.z << "\n";

  // UVs and normals per corner, each written once (corners sharing one share its index).
  const std::vector<glm::vec3> normals = mesh.CornerNormals();
  std::map<std::pair<int64_t, int64_t>, uint32_t> uvIndex;
  std::map<std::tuple<int64_t, int64_t, int64_t>, uint32_t> normalIndex;
  std::vector<std::pair<uint32_t, uint32_t>> cornerIndices; // (vt, vn), 1-based, face by face
  auto quantize = [](float v) { return (int64_t)std::llround(v * 1e6); };
  size_t k = 0;
  for (const PolyFace &face : mesh.Faces)
    for (const PolyCorner &c : face.Corners) {
      const auto uvKey = std::pair{quantize(c.UV.x), quantize(c.UV.y)};
      auto [uv, newUV] = uvIndex.try_emplace(uvKey, (uint32_t)uvIndex.size() + 1);
      if (newUV)
        obj << "vt " << c.UV.x << " " << c.UV.y << "\n";
      const glm::vec3 n = normals[k++];
      const auto nKey = std::tuple{quantize(n.x), quantize(n.y), quantize(n.z)};
      auto [nn, newN] = normalIndex.try_emplace(nKey, (uint32_t)normalIndex.size() + 1);
      if (newN)
        obj << "vn " << n.x << " " << n.y << " " << n.z << "\n";
      cornerIndices.push_back({uv->second, nn->second});
    }

  // Faces, grouped by material.
  std::vector<size_t> firstCorner(mesh.Faces.size() + 1, 0);
  for (size_t f = 0; f < mesh.Faces.size(); ++f)
    firstCorner[f + 1] = firstCorner[f] + mesh.Faces[f].Corners.size();
  const size_t slots = std::max<size_t>(1, mesh.Materials.size());
  for (size_t m = 0; m < slots; ++m) {
    bool any = false;
    for (size_t f = 0; f < mesh.Faces.size(); ++f) {
      const PolyFace &face = mesh.Faces[f];
      if (std::min<size_t>(face.Material, slots - 1) != m)
        continue;
      if (!any) {
        obj << "usemtl " << SafeName(m < mesh.Materials.size() ? mesh.Materials[m].Name : "", m) << "\n";
        obj << "s " << (mesh.SmoothAngle > 0.0f ? "1" : "off") << "\n";
        any = true;
      }
      obj << "f";
      for (size_t c = 0; c < face.Corners.size(); ++c) {
        const auto &[vt, vn] = cornerIndices[firstCorner[f] + c];
        obj << " " << face.Corners[c].Vertex + 1 << "/" << vt << "/" << vn;
      }
      obj << "\n";
    }
  }
  if (!obj.flush()) {
    error = "the write failed";
    return false;
  }
  return true;
}

} // namespace CatEngine::MeshExport
