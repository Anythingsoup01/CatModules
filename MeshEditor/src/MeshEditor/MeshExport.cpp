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

// ---- glTF ------------------------------------------------------------------------------------------

namespace CatEngine::MeshExport {

namespace {

std::string JsonString(const std::string &text) {
  std::string out = "\"";
  for (char c : text) {
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\n': out += "\\n"; break;
    case '\t': out += "\\t"; break;
    default:
      if ((unsigned char)c < 0x20) {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "\\u%04x", c);
        out += buf;
      } else {
        out += c;
      }
    }
  }
  return out + "\"";
}

std::string Float(float v) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.9g", std::isfinite(v) ? v : 0.0f);
  return buf;
}

// The binary chunk being built: views into it, 4-byte aligned.
struct Binary {
  std::vector<uint8_t> Bytes;
  std::vector<std::string> Views;
  size_t Add(const void *data, size_t size, int target) {
    while (Bytes.size() % 4)
      Bytes.push_back(0);
    const size_t offset = Bytes.size();
    Bytes.insert(Bytes.end(), (const uint8_t *)data, (const uint8_t *)data + size);
    std::string view = "{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) + ",\"byteLength\":" + std::to_string(size);
    if (target)
      view += ",\"target\":" + std::to_string(target);
    Views.push_back(view + "}");
    return Views.size() - 1;
  }
};

} // namespace

bool WriteGLB(const PolyMesh &mesh, const std::filesystem::path &path, const std::vector<MaterialImages> &images,
              std::string &error) {
  CE_PROFILE_FUNCTION();
  std::vector<MeshVertex> vertices;
  std::vector<uint32_t> indices;
  std::vector<SubMesh> submeshes;
  mesh.Build(vertices, indices, submeshes);
  if (vertices.empty() || indices.empty()) {
    error = "the mesh has no faces";
    return false;
  }
  Binary bin;
  std::vector<std::string> accessors;

  // Shared vertex streams (each primitive indexes into them).
  std::vector<glm::vec3> positions, normals;
  std::vector<glm::vec2> uvs;
  glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
  for (const MeshVertex &v : vertices) {
    positions.push_back(v.Position);
    normals.push_back(glm::length(v.Normal) > 1e-8f ? glm::normalize(v.Normal) : glm::vec3(0, 1, 0));
    uvs.push_back({v.TexCoord.x, 1.0f - v.TexCoord.y}); // glTF's V points down
    lo = glm::min(lo, v.Position);
    hi = glm::max(hi, v.Position);
  }
  const std::string count = std::to_string(vertices.size());
  const size_t posView = bin.Add(positions.data(), positions.size() * sizeof(glm::vec3), 34962);
  accessors.push_back("{\"bufferView\":" + std::to_string(posView) + ",\"componentType\":5126,\"count\":" + count +
                      ",\"type\":\"VEC3\",\"min\":[" + Float(lo.x) + "," + Float(lo.y) + "," + Float(lo.z) + "],\"max\":[" +
                      Float(hi.x) + "," + Float(hi.y) + "," + Float(hi.z) + "]}");
  const size_t normalView = bin.Add(normals.data(), normals.size() * sizeof(glm::vec3), 34962);
  accessors.push_back("{\"bufferView\":" + std::to_string(normalView) + ",\"componentType\":5126,\"count\":" + count +
                      ",\"type\":\"VEC3\"}");
  const size_t uvView = bin.Add(uvs.data(), uvs.size() * sizeof(glm::vec2), 34962);
  accessors.push_back("{\"bufferView\":" + std::to_string(uvView) + ",\"componentType\":5126,\"count\":" + count +
                      ",\"type\":\"VEC2\"}");

  // Images (PNG bytes inside the file), each once.
  std::vector<std::string> imagesJson, texturesJson;
  std::map<std::filesystem::path, int> textureOf;
  auto texture = [&](const std::filesystem::path &file) -> int {
    if (file.empty())
      return -1;
    if (const auto it = textureOf.find(file); it != textureOf.end())
      return it->second;
    std::ifstream in(file, std::ios::binary);
    if (!in)
      return textureOf[file] = -1;
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() < 8 || bytes[0] != 0x89 || bytes[1] != 'P') // PNG only (what glTF readers all take)
      return textureOf[file] = -1;
    const size_t view = bin.Add(bytes.data(), bytes.size(), 0);
    imagesJson.push_back("{\"bufferView\":" + std::to_string(view) + ",\"mimeType\":\"image/png\",\"name\":" +
                         JsonString(file.stem().string()) + "}");
    texturesJson.push_back("{\"sampler\":0,\"source\":" + std::to_string(imagesJson.size() - 1) + "}");
    return textureOf[file] = (int)texturesJson.size() - 1;
  };

  // Materials.
  std::vector<std::string> materials;
  for (size_t m = 0; m < mesh.Materials.size(); ++m) {
    const MeshMaterial &material = mesh.Materials[m];
    const MaterialImages none;
    const MaterialImages &maps = m < images.size() ? images[m] : none;
    const int base = texture(maps.BaseColor), mr = texture(maps.MetallicRoughness), normal = texture(maps.Normal);
    const glm::vec4 color = base >= 0 ? glm::vec4(1.0f) : material.BaseColor;
    std::string json = "{\"name\":" + JsonString(material.Name.empty() ? "Material" : material.Name) +
                       ",\"pbrMetallicRoughness\":{\"baseColorFactor\":[" + Float(color.r) + "," + Float(color.g) + "," +
                       Float(color.b) + "," + Float(color.a) + "],\"metallicFactor\":" + Float(mr >= 0 ? 1.0f : material.Metallic) +
                       ",\"roughnessFactor\":" + Float(mr >= 0 ? 1.0f : material.Roughness);
    if (base >= 0)
      json += ",\"baseColorTexture\":{\"index\":" + std::to_string(base) + "}";
    if (mr >= 0)
      json += ",\"metallicRoughnessTexture\":{\"index\":" + std::to_string(mr) + "}";
    json += "}";
    if (normal >= 0)
      json += ",\"normalTexture\":{\"index\":" + std::to_string(normal) + "}";
    if (glm::length(material.Emissive) > 0.0f)
      json += ",\"emissiveFactor\":[" + Float(std::min(material.Emissive.r, 1.0f)) + "," + Float(std::min(material.Emissive.g, 1.0f)) +
              "," + Float(std::min(material.Emissive.b, 1.0f)) + "]";
    if (color.a < 1.0f)
      json += ",\"alphaMode\":\"BLEND\"";
    materials.push_back(json + "}");
  }

  // A primitive per submesh (one material each).
  std::vector<std::string> primitives;
  for (const SubMesh &sub : submeshes) {
    if (sub.IndexCount == 0)
      continue;
    const size_t view = bin.Add(indices.data() + sub.IndexOffset, sub.IndexCount * sizeof(uint32_t), 34963);
    accessors.push_back("{\"bufferView\":" + std::to_string(view) + ",\"componentType\":5125,\"count\":" +
                        std::to_string(sub.IndexCount) + ",\"type\":\"SCALAR\"}");
    std::string primitive = "{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":" +
                            std::to_string(accessors.size() - 1) + ",\"mode\":4";
    if (sub.MaterialIndex < materials.size())
      primitive += ",\"material\":" + std::to_string(sub.MaterialIndex);
    primitives.push_back(primitive + "}");
  }

  auto join = [](const std::vector<std::string> &items) {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i)
      out += (i ? "," : "") + items[i];
    return out;
  };
  while (bin.Bytes.size() % 4)
    bin.Bytes.push_back(0);
  const std::string name = path.stem().string();
  std::string json = "{\"asset\":{\"version\":\"2.0\",\"generator\":\"CatEngine Mesh Editor\"},\"scene\":0,"
                     "\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0,\"name\":" + JsonString(name) + "}],"
                     "\"meshes\":[{\"name\":" + JsonString(name) + ",\"primitives\":[" + join(primitives) + "]}],"
                     "\"accessors\":[" + join(accessors) + "],\"bufferViews\":[" + join(bin.Views) + "],"
                     "\"buffers\":[{\"byteLength\":" + std::to_string(bin.Bytes.size()) + "}]";
  if (!materials.empty())
    json += ",\"materials\":[" + join(materials) + "]";
  if (!texturesJson.empty())
    json += ",\"samplers\":[{\"magFilter\":9729,\"minFilter\":9987,\"wrapS\":10497,\"wrapT\":10497}],\"images\":[" +
            join(imagesJson) + "],\"textures\":[" + join(texturesJson) + "]";
  json += "}";
  while (json.size() % 4)
    json += ' ';

  std::ofstream out(path, std::ios::binary);
  if (!out) {
    error = "couldn't write the file";
    return false;
  }
  auto u32 = [&](uint32_t v) { out.write((const char *)&v, 4); };
  u32(0x46546C67); // "glTF"
  u32(2);
  u32((uint32_t)(12 + 8 + json.size() + 8 + bin.Bytes.size()));
  u32((uint32_t)json.size());
  u32(0x4E4F534A); // "JSON"
  out.write(json.data(), (std::streamsize)json.size());
  u32((uint32_t)bin.Bytes.size());
  u32(0x004E4942); // "BIN"
  out.write((const char *)bin.Bytes.data(), (std::streamsize)bin.Bytes.size());
  if (!out) {
    error = "couldn't write the file";
    return false;
  }
  return true;
}

} // namespace CatEngine::MeshExport
