#include "cepch.h" // IWYU pragma: keep

#include "MeshEditor/TexturePainter.h"

#include "CatEngine/Core/Buffer.h"
#include "CatEngine/Renderer/ImageOps.h"

namespace CatEngine {

namespace {

constexpr size_t kMaxUndo = 32;
constexpr int kPadding = 4; // texels bled past island edges
constexpr char kMagic[8] = {'C', 'A', 'T', 'P', 'A', 'I', 'N', 'T'};
constexpr uint32_t kVersion = 1;

uint8_t ToByte(float v) { return (uint8_t)std::clamp((int)std::lround(v * 255.0f), 0, 255); }
float FromByte(uint8_t v) { return v / 255.0f; }

// Barycentric coordinates of p in the triangle (a, b, c), 2D.
bool Barycentric(const glm::vec2 &p, const glm::vec2 &a, const glm::vec2 &b, const glm::vec2 &c, glm::vec3 &out) {
  const glm::vec2 v0 = b - a, v1 = c - a, v2 = p - a;
  const float d = v0.x * v1.y - v1.x * v0.y;
  if (std::abs(d) < 1e-20f)
    return false;
  const float w1 = (v2.x * v1.y - v1.x * v2.y) / d;
  const float w2 = (v0.x * v2.y - v2.x * v0.y) / d;
  out = {1.0f - w1 - w2, w1, w2};
  return true;
}

// Calls `visit(x, y, weights)` for the texels whose centres fall inside the UV triangle (with a
// little slack, so neighbouring triangles leave no gaps), within the texel box given.
template <typename Visit>
void Rasterize(uint32_t size, const glm::vec2 &a, const glm::vec2 &b, const glm::vec2 &c, int x0, int y0, int x1, int y1,
               Visit visit, bool exact = false) {
  const glm::vec2 ta = a * (float)size, tb = b * (float)size, tc = c * (float)size;
  const glm::vec2 lo = glm::min(ta, glm::min(tb, tc)), hi = glm::max(ta, glm::max(tb, tc));
  x0 = std::max({x0, (int)std::floor(lo.x - 0.5f), 0});
  y0 = std::max({y0, (int)std::floor(lo.y - 0.5f), 0});
  x1 = std::min({x1, (int)std::ceil(hi.x - 0.5f), (int)size - 1});
  y1 = std::min({y1, (int)std::ceil(hi.y - 0.5f), (int)size - 1});
  const float slack = exact ? 0.0f : -0.6f / std::max(glm::length(tb - ta) + glm::length(tc - tb) + glm::length(ta - tc), 1.0f) * 3.0f;
  for (int y = y0; y <= y1; ++y)
    for (int x = x0; x <= x1; ++x) {
      glm::vec3 w;
      if (Barycentric({x + 0.5f, y + 0.5f}, ta, tb, tc, w) && w.x >= slack && w.y >= slack && w.z >= slack)
        visit(x, y, w);
    }
}

// Painting a value into a channel that has coverage: "over" (paint on top), or taking coverage
// off (erase). k is the dab's strength there.
void PaintOver(float &value, float &coverage, float target, float k) {
  const float covered = coverage + (1.0f - coverage) * k;
  value = covered > 1e-6f ? (value * coverage * (1.0f - k) + target * k) / covered : target;
  coverage = covered;
}

float HeightOf(const uint8_t *h) { return (float)((h[0] << 8) | h[1]) / 65535.0f; }
void SetHeight(uint8_t *h, float value) {
  const int v = std::clamp((int)std::lround(value * 65535.0f), 0, 65535);
  h[0] = (uint8_t)(v >> 8);
  h[1] = (uint8_t)(v & 0xFF);
}

// Reading and writing the .catpaint container.
void Put32(std::vector<uint8_t> &out, uint32_t v) { out.insert(out.end(), (uint8_t *)&v, (uint8_t *)&v + 4); }
void PutFloat(std::vector<uint8_t> &out, float v) { out.insert(out.end(), (uint8_t *)&v, (uint8_t *)&v + 4); }
void PutBlob(std::vector<uint8_t> &out, const std::vector<uint8_t> &blob) {
  Put32(out, (uint32_t)blob.size());
  out.insert(out.end(), blob.begin(), blob.end());
}
struct Reader {
  const std::vector<uint8_t> &Data;
  size_t At = 0;
  bool Ok = true;
  template <typename T> T Get() {
    T v{};
    if (At + sizeof(T) > Data.size()) {
      Ok = false;
      return v;
    }
    std::memcpy(&v, &Data[At], sizeof(T));
    At += sizeof(T);
    return v;
  }
  std::pair<const uint8_t *, size_t> Blob() {
    const uint32_t size = Get<uint32_t>();
    if (!Ok || At + size > Data.size()) {
      Ok = false;
      return {nullptr, 0};
    }
    const uint8_t *p = &Data[At];
    At += size;
    return {p, size};
  }
};

} // namespace

// ---- Set up ---------------------------------------------------------------------------------------

TexturePainter::Layer TexturePainter::MakeLayer(const std::string &name) const {
  const size_t pixels = (size_t)m_Size * m_Size;
  Layer layer;
  layer.Name = name;
  layer.Color.assign(pixels * 4, 0);
  layer.Material.assign(pixels * 4, 0);
  layer.Height.assign(pixels * 3, 0);
  for (size_t i = 0; i < pixels; ++i) {
    layer.Height[i * 3 + 0] = 0x80; // (0.5: flat)
    layer.Height[i * 3 + 1] = 0x00;
  }
  return layer;
}

void TexturePainter::Create(uint32_t resolution, const Fill &fill) {
  CE_PROFILE_FUNCTION();
  m_Size = std::clamp(resolution, 64u, 4096u);
  m_Fill = fill;
  const size_t pixels = (size_t)m_Size * m_Size;
  m_Layers.clear();
  m_Layers.push_back(MakeLayer("Layer 1"));
  m_Active = 0;
  m_HasHeight = false;
  m_Color.assign(pixels * 4, 255);
  m_MetallicRoughness.assign(pixels * 4, 255);
  m_HeightFlat.assign(pixels, 0.5f);
  m_Normal.assign(pixels * 4, 0);
  for (size_t i = 0; i < pixels; ++i) {
    m_Normal[i * 4 + 0] = m_Normal[i * 4 + 1] = 128;
    m_Normal[i * 4 + 2] = m_Normal[i * 4 + 3] = 255;
  }
  if (m_Coverage.size() != pixels)
    m_Coverage.assign(pixels, 1); // (until SetMesh says which texels faces cover)
  m_Undo.clear();
  m_Redo.clear();
  m_BaseColorTexture.reset();
  m_MetallicRoughnessTexture.reset();
  m_NormalTexture.reset();
  Flatten(Whole());
  m_Modified = true;
}

bool TexturePainter::Import(const std::filesystem::path &baseColor, const std::filesystem::path &metallicRoughness) {
  CE_PROFILE_FUNCTION();
  ImageOps::Image color, mr;
  if (!ImageOps::Load(baseColor, color) || !ImageOps::Load(metallicRoughness, mr) || color.Width != color.Height ||
      color.Width != mr.Width || color.Height != mr.Height || color.Width < 64)
    return false;
  Create(color.Width, m_Fill);
  Layer &layer = m_Layers[0];
  layer.Name = "Imported";
  for (size_t i = 0; i < (size_t)m_Size * m_Size; ++i) {
    std::memcpy(&layer.Color[i * 4], &color.Pixels[i * 4], 3);
    layer.Color[i * 4 + 3] = 255;
    layer.Material[i * 4 + 0] = mr.Pixels[i * 4 + 1];
    layer.Material[i * 4 + 1] = 255;
    layer.Material[i * 4 + 2] = mr.Pixels[i * 4 + 2];
    layer.Material[i * 4 + 3] = 255;
  }
  Flatten(Whole());
  m_Modified = false;
  return true;
}

bool TexturePainter::Load(const std::filesystem::path &project) {
  CE_PROFILE_FUNCTION();
  std::ifstream in(project, std::ios::binary);
  if (!in)
    return false;
  const std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (data.size() < 16 || std::memcmp(data.data(), kMagic, 8) != 0)
    return false;
  Reader r{data, 8};
  if (r.Get<uint32_t>() != kVersion)
    return false;
  const uint32_t size = r.Get<uint32_t>();
  Fill fill;
  fill.Color = {r.Get<float>(), r.Get<float>(), r.Get<float>()};
  fill.Roughness = r.Get<float>();
  fill.Metallic = r.Get<float>();
  const float bump = r.Get<float>();
  const uint32_t count = r.Get<uint32_t>();
  const int active = (int)r.Get<uint32_t>();
  if (!r.Ok || size < 64 || size > 4096 || count == 0 || count > 256)
    return false;
  std::vector<Layer> layers;
  for (uint32_t l = 0; l < count && r.Ok; ++l) {
    Layer layer;
    const auto [name, nameLength] = r.Blob();
    if (!r.Ok)
      break;
    layer.Name.assign((const char *)name, nameLength);
    layer.Visible = r.Get<uint8_t>() != 0;
    layer.Opacity = r.Get<float>();
    uint32_t w = 0, h = 0;
    for (auto [target, channels] : {std::pair{&layer.Color, 4}, {&layer.Material, 4}, {&layer.Height, 3}}) {
      const auto [blob, length] = r.Blob();
      if (!r.Ok || !ImageOps::DecodePNG(blob, length, channels, *target, w, h) || w != size || h != size)
        return false;
    }
    layers.push_back(std::move(layer));
  }
  if (!r.Ok || layers.size() != count)
    return false;
  Create(size, fill);
  m_Layers = std::move(layers);
  m_Active = std::clamp(active, 0, (int)m_Layers.size() - 1);
  m_Bump = bump;
  m_HasHeight = false;
  for (const Layer &layer : m_Layers)
    for (size_t i = 2; i < layer.Height.size() && !m_HasHeight; i += 3)
      m_HasHeight = layer.Height[i] != 0;
  Finish(Whole());
  m_Modified = false;
  return true;
}

bool TexturePainter::SaveProject(const std::filesystem::path &project) const {
  CE_PROFILE_FUNCTION();
  if (!m_Size)
    return false;
  std::vector<uint8_t> out(kMagic, kMagic + 8);
  Put32(out, kVersion);
  Put32(out, m_Size);
  PutFloat(out, m_Fill.Color.r);
  PutFloat(out, m_Fill.Color.g);
  PutFloat(out, m_Fill.Color.b);
  PutFloat(out, m_Fill.Roughness);
  PutFloat(out, m_Fill.Metallic);
  PutFloat(out, m_Bump);
  Put32(out, (uint32_t)m_Layers.size());
  Put32(out, (uint32_t)m_Active);
  for (const Layer &layer : m_Layers) {
    PutBlob(out, std::vector<uint8_t>(layer.Name.begin(), layer.Name.end()));
    out.push_back(layer.Visible ? 1 : 0);
    PutFloat(out, layer.Opacity);
    PutBlob(out, ImageOps::EncodePNG(layer.Color.data(), m_Size, m_Size, 4));
    PutBlob(out, ImageOps::EncodePNG(layer.Material.data(), m_Size, m_Size, 4));
    PutBlob(out, ImageOps::EncodePNG(layer.Height.data(), m_Size, m_Size, 3));
  }
  std::ofstream file(project, std::ios::binary);
  file.write((const char *)out.data(), (std::streamsize)out.size());
  return (bool)file;
}

bool TexturePainter::SaveTextures(const std::filesystem::path &baseColor, const std::filesystem::path &metallicRoughness,
                                  const std::filesystem::path &normal) const {
  CE_PROFILE_FUNCTION();
  if (!m_Size)
    return false;
  auto save = [&](const std::filesystem::path &path, const std::vector<uint8_t> &pixels) {
    ImageOps::Image image;
    image.Width = image.Height = m_Size;
    image.Pixels = pixels;
    return ImageOps::SavePNG(path, image, /*bottomFirst*/ true);
  };
  bool ok = save(baseColor, m_Color) && save(metallicRoughness, m_MetallicRoughness);
  if (ok && m_HasHeight && !normal.empty())
    ok = save(normal, m_Normal);
  return ok;
}

void TexturePainter::SetMesh(const PolyMesh &mesh) {
  CE_PROFILE_FUNCTION();
  if (!m_Size)
    return;
  // Overlap: texels inside more than one triangle, exactly (neighbours touch, they don't overlap).
  m_Coverage.assign((size_t)m_Size * m_Size, 0);
  size_t covered = 0, twice = 0;
  for (const PolyFace &face : mesh.Faces)
    for (size_t i = 1; i + 1 < face.Corners.size(); ++i)
      Rasterize(
          m_Size, face.Corners[0].UV, face.Corners[i].UV, face.Corners[i + 1].UV, 0, 0, (int)m_Size - 1, (int)m_Size - 1,
          [&](int x, int y, const glm::vec3 &) {
            uint8_t &c = m_Coverage[(size_t)y * m_Size + x];
            if (c < 2)
              ++c;
          },
          /*exact*/ true);
  for (uint8_t c : m_Coverage) {
    covered += c > 0;
    twice += c > 1;
  }
  m_Overlap = covered ? (float)twice / (float)covered : 0.0f;
  // Coverage for seam padding: with the slack painting uses.
  std::fill(m_Coverage.begin(), m_Coverage.end(), 0);
  for (const PolyFace &face : mesh.Faces)
    for (size_t i = 1; i + 1 < face.Corners.size(); ++i)
      Rasterize(m_Size, face.Corners[0].UV, face.Corners[i].UV, face.Corners[i + 1].UV, 0, 0, (int)m_Size - 1, (int)m_Size - 1,
                [&](int x, int y, const glm::vec3 &) { m_Coverage[(size_t)y * m_Size + x] = 1; });
  Finish(Whole());
}

// ---- Layers ---------------------------------------------------------------------------------------

void TexturePainter::SetActiveLayer(int index) {
  if (!m_InStroke)
    m_Active = std::clamp(index, 0, (int)m_Layers.size() - 1);
}

void TexturePainter::AddLayer(const std::string &name) {
  if (!m_Size || m_InStroke)
    return;
  std::string label = name;
  for (int n = (int)m_Layers.size() + 1; label.empty(); ++n) {
    const std::string candidate = "Layer " + std::to_string(n);
    if (std::none_of(m_Layers.begin(), m_Layers.end(), [&](const Layer &l) { return l.Name == candidate; }))
      label = candidate;
  }
  m_Layers.insert(m_Layers.begin() + m_Active + 1, MakeLayer(label));
  ++m_Active;
  // (undo records name layers by index: they'd point at the wrong ones now)
  m_Undo.clear();
  m_Redo.clear();
  m_Modified = true;
}

void TexturePainter::DeleteLayer(int index) {
  if (m_Layers.size() <= 1 || index < 0 || index >= (int)m_Layers.size() || m_InStroke)
    return;
  m_Layers.erase(m_Layers.begin() + index);
  m_Active = std::clamp(m_Active - (index <= m_Active && m_Active > 0 ? 1 : 0), 0, (int)m_Layers.size() - 1);
  m_Undo.clear();
  m_Redo.clear();
  Finish(Whole());
  m_Modified = true;
}

void TexturePainter::MoveLayer(int index, int delta) {
  const int to = index + delta;
  if (index < 0 || to < 0 || index >= (int)m_Layers.size() || to >= (int)m_Layers.size() || m_InStroke)
    return;
  std::swap(m_Layers[index], m_Layers[to]);
  if (m_Active == index)
    m_Active = to;
  else if (m_Active == to)
    m_Active = index;
  m_Undo.clear();
  m_Redo.clear();
  Finish(Whole());
  m_Modified = true;
}

void TexturePainter::SetLayerVisible(int index, bool visible) {
  if (index < 0 || index >= (int)m_Layers.size() || m_Layers[index].Visible == visible)
    return;
  m_Layers[index].Visible = visible;
  Finish(Whole());
  m_Modified = true;
}

void TexturePainter::SetLayerOpacity(int index, float opacity) {
  if (index < 0 || index >= (int)m_Layers.size())
    return;
  m_Layers[index].Opacity = std::clamp(opacity, 0.0f, 1.0f);
  Finish(Whole());
  m_Modified = true;
}

void TexturePainter::RenameLayer(int index, const std::string &name) {
  if (index >= 0 && index < (int)m_Layers.size() && !name.empty()) {
    m_Layers[index].Name = name;
    m_Modified = true;
  }
}

void TexturePainter::FillLayer(const Brush &brush) {
  CE_PROFILE_FUNCTION();
  if (!m_Size || m_InStroke)
    return;
  PushUndo(Capture(m_Active, Whole()));
  Layer &layer = m_Layers[m_Active];
  for (size_t i = 0; i < (size_t)m_Size * m_Size; ++i) {
    if (brush.PaintColor) {
      for (int ch = 0; ch < 3; ++ch)
        layer.Color[i * 4 + ch] = ToByte(brush.Color[ch]);
      layer.Color[i * 4 + 3] = 255;
    }
    if (brush.PaintRoughness) {
      layer.Material[i * 4 + 0] = ToByte(brush.Roughness);
      layer.Material[i * 4 + 1] = 255;
    }
    if (brush.PaintMetallic) {
      layer.Material[i * 4 + 2] = ToByte(brush.Metallic);
      layer.Material[i * 4 + 3] = 255;
    }
    if (brush.PaintHeight) {
      SetHeight(&layer.Height[i * 3], 0.5f + std::clamp(brush.Height, -1.0f, 1.0f) * 0.5f);
      layer.Height[i * 3 + 2] = 255;
    }
  }
  m_HasHeight |= brush.PaintHeight;
  Finish(Whole());
  m_Modified = true;
}

void TexturePainter::ClearLayer() {
  if (!m_Size || m_InStroke)
    return;
  PushUndo(Capture(m_Active, Whole()));
  m_Layers[m_Active] = [&] {
    Layer fresh = MakeLayer(m_Layers[m_Active].Name);
    fresh.Visible = m_Layers[m_Active].Visible;
    fresh.Opacity = m_Layers[m_Active].Opacity;
    return fresh;
  }();
  Finish(Whole());
  m_Modified = true;
}

void TexturePainter::SetBumpStrength(float strength) {
  if (std::abs(strength - m_Bump) < 1e-6f)
    return;
  m_Bump = strength;
  if (m_Size) {
    UpdateNormals(Whole());
    Pad(Whole());
  }
  m_Modified = true;
}

// ---- Flattening -------------------------------------------------------------------------------------

void TexturePainter::Flatten(const Rect &area) {
  CE_PROFILE_FUNCTION();
  if (area.Empty())
    return;
  for (int y = area.Y0; y <= area.Y1; ++y)
    for (int x = area.X0; x <= area.X1; ++x) {
      const size_t i = (size_t)y * m_Size + x;
      glm::vec3 color = m_Fill.Color;
      float roughness = m_Fill.Roughness, metallic = m_Fill.Metallic, height = 0.5f;
      for (const Layer &layer : m_Layers) {
        if (!layer.Visible || layer.Opacity <= 0.0f)
          continue;
        const float o = layer.Opacity;
        if (const uint8_t a = layer.Color[i * 4 + 3])
          color = glm::mix(color, glm::vec3(FromByte(layer.Color[i * 4]), FromByte(layer.Color[i * 4 + 1]), FromByte(layer.Color[i * 4 + 2])),
                           FromByte(a) * o);
        if (const uint8_t a = layer.Material[i * 4 + 1])
          roughness = glm::mix(roughness, FromByte(layer.Material[i * 4]), FromByte(a) * o);
        if (const uint8_t a = layer.Material[i * 4 + 3])
          metallic = glm::mix(metallic, FromByte(layer.Material[i * 4 + 2]), FromByte(a) * o);
        // Height adds up: each layer's bumps sit on the ones below (full 16-bit precision).
        if (layer.Height[i * 3 + 2])
          height += (HeightOf(&layer.Height[i * 3]) - 0.5f) * o;
      }
      m_Color[i * 4 + 0] = ToByte(color.r);
      m_Color[i * 4 + 1] = ToByte(color.g);
      m_Color[i * 4 + 2] = ToByte(color.b);
      m_Color[i * 4 + 3] = 255;
      m_MetallicRoughness[i * 4 + 0] = 255;
      m_MetallicRoughness[i * 4 + 1] = ToByte(roughness);
      m_MetallicRoughness[i * 4 + 2] = ToByte(metallic);
      m_MetallicRoughness[i * 4 + 3] = 255;
      m_HeightFlat[i] = std::clamp(height, 0.0f, 1.0f);
    }
  m_ColorDirty = m_MetallicRoughnessDirty = true;
}

void TexturePainter::UpdateNormals(const Rect &area) {
  if (area.Empty())
    return;
  ImageOps::HeightToNormal(m_HeightFlat.data(), m_Size, m_Size, m_Bump, /*wrap*/ false, m_Normal.data(), m_Coverage.data(), area.X0,
                           area.Y0, area.X1, area.Y1);
  m_NormalDirty = true;
}

void TexturePainter::Pad(const Rect &area) {
  // Texels no face covers take a covered neighbour's value, a few rings out.
  if (area.Empty())
    return;
  const Rect grown = area.Grown(kPadding, (int)m_Size);
  std::vector<uint8_t> filled(m_Coverage);
  for (int ring = 0; ring < kPadding; ++ring) {
    std::vector<uint8_t> next = filled;
    for (int y = grown.Y0; y <= grown.Y1; ++y)
      for (int x = grown.X0; x <= grown.X1; ++x) {
        const size_t i = (size_t)y * m_Size + x;
        if (filled[i])
          continue;
        for (const auto &[dx, dy] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
          const int nx = x + dx, ny = y + dy;
          if (nx < 0 || ny < 0 || nx >= (int)m_Size || ny >= (int)m_Size)
            continue;
          const size_t j = (size_t)ny * m_Size + nx;
          if (!filled[j])
            continue;
          std::memcpy(&m_Color[i * 4], &m_Color[j * 4], 4);
          std::memcpy(&m_MetallicRoughness[i * 4], &m_MetallicRoughness[j * 4], 4);
          std::memcpy(&m_Normal[i * 4], &m_Normal[j * 4], 4);
          m_HeightFlat[i] = m_HeightFlat[j];
          next[i] = 1;
          break;
        }
      }
    filled = std::move(next);
  }
}

void TexturePainter::Finish(const Rect &area) {
  CE_PROFILE_FUNCTION();
  const Rect grown = area.Grown(kPadding + 1, (int)m_Size);
  Flatten(grown);
  UpdateNormals(grown);
  Pad(area);
}

// ---- Strokes -----------------------------------------------------------------------------------------

void TexturePainter::BeginStroke() {
  if (!m_Size)
    return;
  m_InStroke = true;
  const size_t pixels = (size_t)m_Size * m_Size;
  m_StrokeMask.assign(pixels, 0.0f);
  // (the layer as it was, copied texel by texel as the stroke first touches each)
  m_StrokeColor.resize(pixels * 4);
  m_StrokeMaterial.resize(pixels * 4);
  m_StrokeHeight.resize(pixels * 3);
  m_StrokeArea = {};
}

void TexturePainter::Dab(const PolyMesh &mesh, const Brush &brush, const glm::vec3 &center, float radius,
                         const glm::vec3 &viewDirection, const Mask &mask, const glm::vec3 *from) {
  CE_PROFILE_FUNCTION();
  if (!m_InStroke || radius <= 0.0f || m_Layers.empty())
    return;
  Layer &layer = m_Layers[m_Active];
  const float hardness = std::clamp(brush.Hardness, 0.0f, 0.999f);
  const float targetHeight = 0.5f + std::clamp(brush.Height, -1.0f, 1.0f) * 0.5f;
  const glm::vec3 start = from ? *from : center;
  const glm::vec3 segment = center - start;
  const float segment2 = glm::dot(segment, segment);
  // How far a point is from the dab (the segment from `start` to `center`).
  auto distance = [&](const glm::vec3 &p) {
    const float t = segment2 > 1e-12f ? std::clamp(glm::dot(p - start, segment) / segment2, 0.0f, 1.0f) : 1.0f;
    return glm::length(p - (start + segment * t));
  };
  Rect touched;

  for (const PolyFace &face : mesh.Faces) {
    const auto &c = face.Corners;
    // Only faces turned toward the viewer, and near enough.
    const glm::vec3 normal = mesh.FaceNormal(face);
    if (glm::dot(normal, viewDirection) >= 0.0f)
      continue;
    for (size_t t = 1; t + 1 < c.size(); ++t) {
      const glm::vec3 p0 = mesh.Positions[c[0].Vertex], p1 = mesh.Positions[c[t].Vertex], p2 = mesh.Positions[c[t + 1].Vertex];
      const float plane = glm::dot(center - p0, normal), planeStart = glm::dot(start - p0, normal);
      if (std::min(std::abs(plane), std::abs(planeStart)) >= radius && (plane > 0.0f) == (planeStart > 0.0f))
        continue;
      const glm::vec3 lo = glm::min(p0, glm::min(p1, p2)) - glm::vec3(radius);
      const glm::vec3 hi = glm::max(p0, glm::max(p1, p2)) + glm::vec3(radius);
      const glm::vec3 dabLo = glm::min(center, start), dabHi = glm::max(center, start);
      if (glm::any(glm::lessThan(dabHi, lo)) || glm::any(glm::greaterThan(dabLo, hi)))
        continue;
      const glm::vec2 uv0 = c[0].UV, uv1 = c[t].UV, uv2 = c[t + 1].UV;

      // The brush's footprint on the triangle's plane (a circle) mapped into UV space: only
      // that box of texels is visited.
      const glm::vec3 e1 = p1 - p0, e2 = p2 - p0;
      const glm::vec3 t1 = glm::normalize(e1), t2 = glm::normalize(glm::cross(normal, t1));
      const glm::mat2 ab(glm::dot(e1, t1), glm::dot(e1, t2), glm::dot(e2, t1), glm::dot(e2, t2));
      if (std::abs(glm::determinant(ab)) < 1e-20f)
        continue;
      const glm::mat2 jacobian = glm::mat2(uv1 - uv0, uv2 - uv0) * glm::inverse(ab); // plane (t1, t2) -> UV
      // (both ends of the dab, each with the brush's whole radius: a box holding the capsule)
      auto toUV = [&](const glm::vec3 &p) {
        const glm::vec3 onPlane = p - normal * glm::dot(p - p0, normal);
        return uv0 + jacobian * glm::vec2(glm::dot(onPlane - p0, t1), glm::dot(onPlane - p0, t2));
      };
      const glm::vec2 centerUV = toUV(center), startUV = toUV(start);
      const glm::vec2 halfUV(radius * glm::length(glm::vec2(jacobian[0][0], jacobian[1][0])),
                             radius * glm::length(glm::vec2(jacobian[0][1], jacobian[1][1])));
      const glm::vec2 boxLo = (glm::min(centerUV, startUV) - halfUV) * (float)m_Size,
                      boxHi = (glm::max(centerUV, startUV) + halfUV) * (float)m_Size;

      Rasterize(m_Size, uv0, uv1, uv2, (int)std::floor(boxLo.x) - 1, (int)std::floor(boxLo.y) - 1, (int)std::ceil(boxHi.x) + 1,
                (int)std::ceil(boxHi.y) + 1, [&](int x, int y, const glm::vec3 &w) {
                  const glm::vec3 point = p0 * w.x + p1 * w.y + p2 * w.z;
                  const float d = distance(point) / radius;
                  if (d >= 1.0f)
                    return;
                  // Full strength inside the hardness, easing to nothing at the edge.
                  const float e = std::clamp((d - hardness) / (1.0f - hardness), 0.0f, 1.0f);
                  float strength = 1.0f - e * e * (3.0f - 2.0f * e);
                  if (mask)
                    strength *= std::clamp(mask(point), 0.0f, 1.0f);
                  const size_t i = (size_t)y * m_Size + x;
                  if (strength <= m_StrokeMask[i])
                    return;
                  if (m_StrokeMask[i] == 0.0f) { // first touch this stroke: keep the layer as it was
                    std::memcpy(&m_StrokeColor[i * 4], &layer.Color[i * 4], 4);
                    std::memcpy(&m_StrokeMaterial[i * 4], &layer.Material[i * 4], 4);
                    std::memcpy(&m_StrokeHeight[i * 3], &layer.Height[i * 3], 3);
                  }
                  m_StrokeMask[i] = strength;
                  const float k = strength * brush.Opacity;
                  // From the layer as the stroke found it (so the stroke doesn't pile up).
                  auto channel = [&](const uint8_t *before, uint8_t *after, int valueAt, int coverageAt, float target) {
                    float value = FromByte(before[valueAt]), coverage = FromByte(before[coverageAt]);
                    if (brush.Erase)
                      coverage *= 1.0f - k;
                    else
                      PaintOver(value, coverage, target, k);
                    after[valueAt] = ToByte(value);
                    after[coverageAt] = ToByte(coverage);
                  };
                  if (brush.PaintColor) {
                    const uint8_t *before = &m_StrokeColor[i * 4];
                    uint8_t *after = &layer.Color[i * 4];
                    const float coverage0 = FromByte(before[3]);
                    float coverage = coverage0;
                    glm::vec3 value(FromByte(before[0]), FromByte(before[1]), FromByte(before[2]));
                    if (brush.Erase) {
                      coverage *= 1.0f - k;
                    } else {
                      const float covered = coverage0 + (1.0f - coverage0) * k;
                      value = covered > 1e-6f ? (value * coverage0 * (1.0f - k) + brush.Color * k) / covered : brush.Color;
                      coverage = covered;
                    }
                    for (int ch = 0; ch < 3; ++ch)
                      after[ch] = ToByte(value[ch]);
                    after[3] = ToByte(coverage);
                  }
                  if (brush.PaintRoughness)
                    channel(&m_StrokeMaterial[i * 4], &layer.Material[i * 4], 0, 1, brush.Roughness);
                  if (brush.PaintMetallic)
                    channel(&m_StrokeMaterial[i * 4], &layer.Material[i * 4], 2, 3, brush.Metallic);
                  if (brush.PaintHeight) {
                    // Toward the target (the eraser: toward flat), in 16 bits.
                    const float value = HeightOf(&m_StrokeHeight[i * 3]);
                    const float target = brush.Erase ? 0.5f : targetHeight;
                    SetHeight(&layer.Height[i * 3], value + (target - value) * k);
                    layer.Height[i * 3 + 2] = 255;
                  }
                  touched.Add(x, y);
                });
    }
  }
  if (touched.Empty())
    return;
  m_HasHeight |= brush.PaintHeight && !brush.Erase;
  m_StrokeArea.Add(touched.X0, touched.Y0);
  m_StrokeArea.Add(touched.X1, touched.Y1);
  // Shown as it's painted (the seams padded when the stroke ends).
  const Rect grown = touched.Grown(1, (int)m_Size);
  Flatten(grown);
  UpdateNormals(grown);
}

void TexturePainter::EndStroke() {
  CE_PROFILE_FUNCTION();
  if (!m_InStroke)
    return;
  m_InStroke = false;
  if (!m_StrokeArea.Empty()) {
    // The undo record: the layer's area as it was (the texels the stroke touched, from the copies).
    const Rect area = m_StrokeArea;
    Record before = Capture(m_Active, area);
    const size_t width = (size_t)(area.X1 - area.X0 + 1);
    for (int y = area.Y0, row = 0; y <= area.Y1; ++y, ++row)
      for (int x = area.X0; x <= area.X1; ++x) {
        const size_t i = (size_t)y * m_Size + x, k = row * width + (x - area.X0);
        if (m_StrokeMask[i] <= 0.0f)
          continue;
        std::memcpy(&before.Color[k * 4], &m_StrokeColor[i * 4], 4);
        std::memcpy(&before.Material[k * 4], &m_StrokeMaterial[i * 4], 4);
        std::memcpy(&before.Height[k * 3], &m_StrokeHeight[i * 3], 3);
      }
    PushUndo(std::move(before));
    Finish(area);
    m_Modified = true;
  }
  m_StrokeMask.clear();
  m_StrokeMask.shrink_to_fit();
  m_StrokeColor = {};
  m_StrokeMaterial = {};
  m_StrokeHeight = {};
}

// ---- Undo --------------------------------------------------------------------------------------------

TexturePainter::Record TexturePainter::Capture(int layerIndex, const Rect &area) const {
  Record r;
  r.Layer = layerIndex;
  r.Area = area;
  r.PreviousFill = m_Fill;
  if (layerIndex < 0 || layerIndex >= (int)m_Layers.size())
    return r;
  const Layer &layer = m_Layers[layerIndex];
  for (int y = area.Y0; y <= area.Y1; ++y) {
    const size_t start = (size_t)y * m_Size + area.X0, count = (size_t)(area.X1 - area.X0 + 1);
    r.Color.insert(r.Color.end(), layer.Color.begin() + start * 4, layer.Color.begin() + (start + count) * 4);
    r.Material.insert(r.Material.end(), layer.Material.begin() + start * 4, layer.Material.begin() + (start + count) * 4);
    r.Height.insert(r.Height.end(), layer.Height.begin() + start * 3, layer.Height.begin() + (start + count) * 3);
  }
  return r;
}

void TexturePainter::Restore(const Record &r) {
  if (r.Layer < 0) {
    m_Fill = r.PreviousFill;
    Finish(Whole());
    m_Modified = true;
    return;
  }
  if (r.Layer >= (int)m_Layers.size())
    return;
  Layer &layer = m_Layers[r.Layer];
  const size_t count = (size_t)(r.Area.X1 - r.Area.X0 + 1);
  for (int y = r.Area.Y0, k = 0; y <= r.Area.Y1; ++y, ++k) {
    const size_t start = (size_t)y * m_Size + r.Area.X0;
    std::memcpy(&layer.Color[start * 4], &r.Color[k * count * 4], count * 4);
    std::memcpy(&layer.Material[start * 4], &r.Material[k * count * 4], count * 4);
    std::memcpy(&layer.Height[start * 3], &r.Height[k * count * 3], count * 3);
  }
  Finish(r.Area);
  m_Modified = true;
}

void TexturePainter::PushUndo(Record record) {
  m_Undo.push_back(std::move(record));
  if (m_Undo.size() > kMaxUndo)
    m_Undo.erase(m_Undo.begin());
  m_Redo.clear();
}

void TexturePainter::Undo(bool redo) {
  auto &from = redo ? m_Redo : m_Undo;
  auto &to = redo ? m_Undo : m_Redo;
  if (from.empty() || m_InStroke)
    return;
  Record record = std::move(from.back());
  from.pop_back();
  to.push_back(Capture(record.Layer, record.Area));
  Restore(record);
}

void TexturePainter::FillAll(const Fill &fill) {
  CE_PROFILE_FUNCTION();
  if (!m_Size)
    return;
  PushUndo(Capture(-1, Whole()));
  m_Fill = fill;
  Finish(Whole());
  m_Modified = true;
}

// ---- Output ------------------------------------------------------------------------------------------

glm::vec4 TexturePainter::SampleColor(uint32_t x, uint32_t y) const {
  const size_t i = (size_t)y * m_Size + x;
  return {FromByte(m_Color[i * 4]), FromByte(m_Color[i * 4 + 1]), FromByte(m_Color[i * 4 + 2]), FromByte(m_MetallicRoughness[i * 4 + 1])};
}

namespace {

void Upload(Ref<Texture2D> &texture, bool &dirty, uint32_t size, std::vector<uint8_t> &pixels) {
  if (!size || (texture && !dirty))
    return;
  if (!texture) {
    TextureSpecification spec;
    spec.Width = spec.Height = size;
    spec.Format = ImageFormat::RGBA8;
    spec.MinFilter = spec.MagFilter = TextureParameter::Linear;
    spec.WrapOption = TextureWrapParameter::ClampToEdge;
    spec.GenerateMips = false; // (refreshed while painting: no stale mips)
    texture = Texture2D::Create(spec);
  }
  Buffer data(pixels.data(), pixels.size());
  texture->SetData(data);
  data.Release();
  dirty = false;
}

} // namespace

const Ref<Texture2D> &TexturePainter::GetBaseColorTexture() {
  Upload(m_BaseColorTexture, m_ColorDirty, m_Size, m_Color);
  return m_BaseColorTexture;
}

const Ref<Texture2D> &TexturePainter::GetMetallicRoughnessTexture() {
  Upload(m_MetallicRoughnessTexture, m_MetallicRoughnessDirty, m_Size, m_MetallicRoughness);
  return m_MetallicRoughnessTexture;
}

const Ref<Texture2D> &TexturePainter::GetNormalTexture() {
  Upload(m_NormalTexture, m_NormalDirty, m_Size, m_Normal);
  return m_NormalTexture;
}

} // namespace CatEngine
