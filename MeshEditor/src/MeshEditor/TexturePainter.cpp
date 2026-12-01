#include "cepch.h" // IWYU pragma: keep

#include "MeshEditor/TexturePainter.h"

#include "CatEngine/Core/Buffer.h"

#include <stb_image.h>
#include <stb_image_write.h>

namespace CatEngine {

namespace {

constexpr size_t kMaxUndo = 32;
constexpr int kPadding = 4; // texels bled past island edges

uint8_t ToByte(float v) { return (uint8_t)std::clamp((int)std::lround(v * 255.0f), 0, 255); }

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
// little slack, so neighbouring triangles leave no gaps), within the texel box `limit`.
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

} // namespace

void TexturePainter::Create(uint32_t resolution, const Fill &fill) {
  CE_PROFILE_FUNCTION();
  m_Size = std::clamp(resolution, 64u, 4096u);
  m_Fill = fill;
  const size_t pixels = (size_t)m_Size * m_Size;
  m_Color.assign(pixels * 4, 0);
  m_MetallicRoughness.assign(pixels * 4, 0);
  for (size_t i = 0; i < pixels; ++i) {
    m_Color[i * 4 + 0] = ToByte(fill.Color.r);
    m_Color[i * 4 + 1] = ToByte(fill.Color.g);
    m_Color[i * 4 + 2] = ToByte(fill.Color.b);
    m_Color[i * 4 + 3] = 255;
    m_MetallicRoughness[i * 4 + 0] = 255;
    m_MetallicRoughness[i * 4 + 1] = ToByte(fill.Roughness);
    m_MetallicRoughness[i * 4 + 2] = ToByte(fill.Metallic);
    m_MetallicRoughness[i * 4 + 3] = 255;
  }
  m_Coverage.assign(pixels, 0);
  m_Undo.clear();
  m_Redo.clear();
  m_BaseColorTexture.reset();
  m_MetallicRoughnessTexture.reset();
  m_ColorDirty = m_MetallicRoughnessDirty = true;
  m_Modified = true;
}

bool TexturePainter::Load(const std::filesystem::path &baseColor, const std::filesystem::path &metallicRoughness) {
  CE_PROFILE_FUNCTION();
  int w0 = 0, h0 = 0, n0 = 0, w1 = 0, h1 = 0, n1 = 0;
  stbi_set_flip_vertically_on_load(1); // (row 0 at the bottom, like every engine texture)
  stbi_uc *color = stbi_load(baseColor.string().c_str(), &w0, &h0, &n0, 4);
  stbi_uc *mr = stbi_load(metallicRoughness.string().c_str(), &w1, &h1, &n1, 4);
  const bool ok = color && mr && w0 == h0 && w0 == w1 && h0 == h1 && w0 >= 64;
  if (ok) {
    Create((uint32_t)w0, m_Fill);
    std::memcpy(m_Color.data(), color, m_Color.size());
    std::memcpy(m_MetallicRoughness.data(), mr, m_MetallicRoughness.size());
    m_Modified = false;
  }
  stbi_image_free(color);
  stbi_image_free(mr);
  return ok;
}

void TexturePainter::SetMesh(const PolyMesh &mesh) {
  CE_PROFILE_FUNCTION();
  if (!m_Size)
    return;
  // Overlap: texels inside more than one triangle, exactly (neighbours touch, they don't overlap).
  std::fill(m_Coverage.begin(), m_Coverage.end(), 0);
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
}

void TexturePainter::BeginStroke() {
  if (!m_Size)
    return;
  m_InStroke = true;
  m_StrokeColor = m_Color;
  m_StrokeMetallicRoughness = m_MetallicRoughness;
  m_StrokeMask.assign((size_t)m_Size * m_Size, 0.0f);
  m_StrokeArea = {};
}

void TexturePainter::Dab(const PolyMesh &mesh, const Brush &brush, const glm::vec3 &center, float radius,
                         const glm::vec3 &viewDirection) {
  CE_PROFILE_FUNCTION();
  if (!m_InStroke || radius <= 0.0f)
    return;
  const float hardness = std::clamp(brush.Hardness, 0.0f, 0.999f);
  const glm::vec3 targetColor = brush.Erase ? m_Fill.Color : brush.Color;
  const float targetRoughness = brush.Erase ? m_Fill.Roughness : brush.Roughness;
  const float targetMetallic = brush.Erase ? m_Fill.Metallic : brush.Metallic;

  for (const PolyFace &face : mesh.Faces) {
    const auto &c = face.Corners;
    // Only faces turned toward the viewer, and near enough.
    const glm::vec3 normal = mesh.FaceNormal(face);
    if (glm::dot(normal, viewDirection) >= 0.0f)
      continue;
    for (size_t t = 1; t + 1 < c.size(); ++t) {
      const glm::vec3 p0 = mesh.Positions[c[0].Vertex], p1 = mesh.Positions[c[t].Vertex], p2 = mesh.Positions[c[t + 1].Vertex];
      const float plane = glm::dot(center - p0, normal);
      if (std::abs(plane) >= radius)
        continue;
      const glm::vec3 lo = glm::min(p0, glm::min(p1, p2)) - glm::vec3(radius);
      const glm::vec3 hi = glm::max(p0, glm::max(p1, p2)) + glm::vec3(radius);
      if (glm::any(glm::lessThan(center, lo)) || glm::any(glm::greaterThan(center, hi)))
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
      const glm::vec3 onPlane = center - normal * plane;
      const float footprint = std::sqrt(radius * radius - plane * plane);
      const glm::vec2 centerUV = uv0 + jacobian * glm::vec2(glm::dot(onPlane - p0, t1), glm::dot(onPlane - p0, t2));
      const glm::vec2 halfUV(footprint * glm::length(glm::vec2(jacobian[0][0], jacobian[1][0])),
                             footprint * glm::length(glm::vec2(jacobian[0][1], jacobian[1][1])));
      const glm::vec2 boxLo = (centerUV - halfUV) * (float)m_Size, boxHi = (centerUV + halfUV) * (float)m_Size;

      Rasterize(m_Size, uv0, uv1, uv2, (int)std::floor(boxLo.x) - 1, (int)std::floor(boxLo.y) - 1, (int)std::ceil(boxHi.x) + 1,
                (int)std::ceil(boxHi.y) + 1, [&](int x, int y, const glm::vec3 &w) {
                  const glm::vec3 point = p0 * w.x + p1 * w.y + p2 * w.z;
                  const float d = glm::length(point - center) / radius;
                  if (d >= 1.0f)
                    return;
                  // Full strength inside the hardness, easing to nothing at the edge.
                  const float e = std::clamp((d - hardness) / (1.0f - hardness), 0.0f, 1.0f);
                  const float strength = 1.0f - e * e * (3.0f - 2.0f * e);
                  const size_t i = (size_t)y * m_Size + x;
                  if (strength <= m_StrokeMask[i])
                    return;
                  m_StrokeMask[i] = strength;
                  const float k = strength * brush.Opacity;
                  auto blend = [k](uint8_t from, float to) { return ToByte(from / 255.0f + (to - from / 255.0f) * k); };
                  if (brush.PaintColor) {
                    for (int ch = 0; ch < 3; ++ch)
                      m_Color[i * 4 + ch] = blend(m_StrokeColor[i * 4 + ch], targetColor[ch]);
                    m_ColorDirty = true;
                  }
                  if (brush.PaintRoughness) {
                    m_MetallicRoughness[i * 4 + 1] = blend(m_StrokeMetallicRoughness[i * 4 + 1], targetRoughness);
                    m_MetallicRoughnessDirty = true;
                  }
                  if (brush.PaintMetallic) {
                    m_MetallicRoughness[i * 4 + 2] = blend(m_StrokeMetallicRoughness[i * 4 + 2], targetMetallic);
                    m_MetallicRoughnessDirty = true;
                  }
                  m_StrokeArea.Add(x, y);
                });
    }
  }
}

void TexturePainter::Pad(const Rect &area) {
  // Texels no face covers take a covered neighbour's value, a few rings out.
  if (area.Empty())
    return;
  const int x0 = std::max(area.X0 - kPadding, 0), y0 = std::max(area.Y0 - kPadding, 0);
  const int x1 = std::min(area.X1 + kPadding, (int)m_Size - 1), y1 = std::min(area.Y1 + kPadding, (int)m_Size - 1);
  std::vector<uint8_t> filled(m_Coverage);
  for (int ring = 0; ring < kPadding; ++ring) {
    std::vector<uint8_t> next = filled;
    for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x) {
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
          next[i] = 1;
          break;
        }
      }
    filled = std::move(next);
  }
}

void TexturePainter::EndStroke() {
  CE_PROFILE_FUNCTION();
  if (!m_InStroke)
    return;
  m_InStroke = false;
  if (m_StrokeArea.Empty())
    return;
  Rect area = m_StrokeArea;
  Pad(area);
  area.X0 = std::max(area.X0 - kPadding, 0);
  area.Y0 = std::max(area.Y0 - kPadding, 0);
  area.X1 = std::min(area.X1 + kPadding, (int)m_Size - 1);
  area.Y1 = std::min(area.Y1 + kPadding, (int)m_Size - 1);
  // The undo record: the area as it was before the stroke.
  Record before;
  before.Area = area;
  for (int y = area.Y0; y <= area.Y1; ++y) {
    const size_t row = ((size_t)y * m_Size + area.X0) * 4, bytes = (size_t)(area.X1 - area.X0 + 1) * 4;
    before.Color.insert(before.Color.end(), m_StrokeColor.begin() + row, m_StrokeColor.begin() + row + bytes);
    before.MetallicRoughness.insert(before.MetallicRoughness.end(), m_StrokeMetallicRoughness.begin() + row,
                                    m_StrokeMetallicRoughness.begin() + row + bytes);
  }
  m_Undo.push_back(std::move(before));
  if (m_Undo.size() > kMaxUndo)
    m_Undo.erase(m_Undo.begin());
  m_Redo.clear();
  m_StrokeColor.clear();
  m_StrokeMetallicRoughness.clear();
  m_StrokeMask.clear();
  m_ColorDirty = m_MetallicRoughnessDirty = m_Modified = true;
}

TexturePainter::Record TexturePainter::Capture(const Rect &area) const {
  Record r;
  r.Area = area;
  for (int y = area.Y0; y <= area.Y1; ++y) {
    const size_t row = ((size_t)y * m_Size + area.X0) * 4, bytes = (size_t)(area.X1 - area.X0 + 1) * 4;
    r.Color.insert(r.Color.end(), m_Color.begin() + row, m_Color.begin() + row + bytes);
    r.MetallicRoughness.insert(r.MetallicRoughness.end(), m_MetallicRoughness.begin() + row,
                               m_MetallicRoughness.begin() + row + bytes);
  }
  return r;
}

void TexturePainter::Restore(const Record &r) {
  const size_t bytes = (size_t)(r.Area.X1 - r.Area.X0 + 1) * 4;
  for (int y = r.Area.Y0, k = 0; y <= r.Area.Y1; ++y, ++k) {
    const size_t row = ((size_t)y * m_Size + r.Area.X0) * 4;
    std::memcpy(&m_Color[row], &r.Color[k * bytes], bytes);
    std::memcpy(&m_MetallicRoughness[row], &r.MetallicRoughness[k * bytes], bytes);
  }
  m_ColorDirty = m_MetallicRoughnessDirty = m_Modified = true;
}

void TexturePainter::Undo(bool redo) {
  auto &from = redo ? m_Redo : m_Undo;
  auto &to = redo ? m_Undo : m_Redo;
  if (from.empty() || m_InStroke)
    return;
  Record record = std::move(from.back());
  from.pop_back();
  to.push_back(Capture(record.Area));
  Restore(record);
}

void TexturePainter::FillAll(const Fill &fill) {
  CE_PROFILE_FUNCTION();
  if (!m_Size)
    return;
  m_Undo.push_back(Capture({0, 0, (int)m_Size - 1, (int)m_Size - 1}));
  if (m_Undo.size() > kMaxUndo)
    m_Undo.erase(m_Undo.begin());
  m_Redo.clear();
  m_Fill = fill;
  for (size_t i = 0; i < (size_t)m_Size * m_Size; ++i) {
    m_Color[i * 4 + 0] = ToByte(fill.Color.r);
    m_Color[i * 4 + 1] = ToByte(fill.Color.g);
    m_Color[i * 4 + 2] = ToByte(fill.Color.b);
    m_MetallicRoughness[i * 4 + 1] = ToByte(fill.Roughness);
    m_MetallicRoughness[i * 4 + 2] = ToByte(fill.Metallic);
  }
  m_ColorDirty = m_MetallicRoughnessDirty = m_Modified = true;
}

const Ref<Texture2D> &TexturePainter::GetBaseColorTexture() {
  if (m_Size && (!m_BaseColorTexture || m_ColorDirty)) {
    if (!m_BaseColorTexture) {
      TextureSpecification spec;
      spec.Width = spec.Height = m_Size;
      spec.Format = ImageFormat::RGBA8;
      spec.MinFilter = spec.MagFilter = TextureParameter::Linear;
      spec.WrapOption = TextureWrapParameter::ClampToEdge;
      spec.GenerateMips = false; // (refreshed while painting: no stale mips)
      m_BaseColorTexture = Texture2D::Create(spec);
    }
    Buffer data(m_Color.data(), m_Color.size());
    m_BaseColorTexture->SetData(data);
    data.Release();
    m_ColorDirty = false;
  }
  return m_BaseColorTexture;
}

const Ref<Texture2D> &TexturePainter::GetMetallicRoughnessTexture() {
  if (m_Size && (!m_MetallicRoughnessTexture || m_MetallicRoughnessDirty)) {
    if (!m_MetallicRoughnessTexture) {
      TextureSpecification spec;
      spec.Width = spec.Height = m_Size;
      spec.Format = ImageFormat::RGBA8;
      spec.MinFilter = spec.MagFilter = TextureParameter::Linear;
      spec.WrapOption = TextureWrapParameter::ClampToEdge;
      spec.GenerateMips = false;
      m_MetallicRoughnessTexture = Texture2D::Create(spec);
    }
    Buffer data(m_MetallicRoughness.data(), m_MetallicRoughness.size());
    m_MetallicRoughnessTexture->SetData(data);
    data.Release();
    m_MetallicRoughnessDirty = false;
  }
  return m_MetallicRoughnessTexture;
}

bool TexturePainter::Save(const std::filesystem::path &baseColor, const std::filesystem::path &metallicRoughness) const {
  CE_PROFILE_FUNCTION();
  if (!m_Size)
    return false;
  stbi_flip_vertically_on_write(1); // (the buffers' row 0 is the bottom)
  const int stride = (int)m_Size * 4;
  const bool ok = stbi_write_png(baseColor.string().c_str(), (int)m_Size, (int)m_Size, 4, m_Color.data(), stride) &&
                  stbi_write_png(metallicRoughness.string().c_str(), (int)m_Size, (int)m_Size, 4, m_MetallicRoughness.data(), stride);
  stbi_flip_vertically_on_write(0);
  return ok;
}

} // namespace CatEngine
