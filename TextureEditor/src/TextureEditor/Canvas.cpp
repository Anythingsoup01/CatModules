#include "cepch.h" // IWYU pragma: keep

#include "TextureEditor/Canvas.h"

#include <queue>

namespace CatEngine {

namespace {

constexpr size_t kMaxUndo = 48;

uint8_t ToByte(float v) { return (uint8_t)std::clamp((int)std::lround(v * 255.0f), 0, 255); }

float SegmentDistance(const glm::vec2 &p, const glm::vec2 &a, const glm::vec2 &b) {
  const glm::vec2 ab = b - a;
  const float length2 = glm::dot(ab, ab);
  const float t = length2 > 1e-8f ? std::clamp(glm::dot(p - a, ab) / length2, 0.0f, 1.0f) : 0.0f;
  return glm::length(p - (a + ab * t));
}

// A spray's pixels: which of them it touches this stroke (0..1 per pixel, the same all stroke).
float Hash(int x, int y, uint32_t seed) {
  uint32_t h = (uint32_t)x * 0x8da6b343u ^ (uint32_t)y * 0xd8163841u ^ seed * 0xcb1ab31fu;
  h ^= h >> 13;
  h *= 0x5bd1e995u;
  h ^= h >> 15;
  return (h & 0xFFFFFF) / float(0x1000000);
}

} // namespace

const char *Canvas::TipName(Tip tip) {
  static const char *names[] = {"Round", "Square", "Diamond", "Flat", "Spray"};
  return names[std::clamp((int)tip, 0, (int)Tip::Count - 1)];
}

float Canvas::TipCoverage(const Brush &brush, const glm::vec2 &offset) {
  const float radius = std::max(brush.Size * 0.5f, 0.5f);
  const float a = glm::radians(brush.Angle), c = std::cos(a), s = std::sin(a);
  const glm::vec2 q = glm::vec2(c * offset.x + s * offset.y, -s * offset.x + c * offset.y) / radius; // (turned back)
  float d = 0.0f;
  switch (brush.Shape) {
    case Tip::Square: d = std::max(std::abs(q.x), std::abs(q.y)); break;
    case Tip::Diamond: d = std::abs(q.x) + std::abs(q.y); break;
    case Tip::Flat: d = glm::length(glm::vec2(q.x, q.y / 0.25f)); break; // (a nib a quarter as thick as wide)
    default: d = glm::length(q); break;
  }
  if (d >= 1.0f)
    return 0.0f;
  const float hardness = std::clamp(brush.Hardness, 0.0f, 0.999f);
  const float e = std::clamp((d - hardness) / (1.0f - hardness), 0.0f, 1.0f);
  return 1.0f - e * e * (3.0f - 2.0f * e);
}

void Canvas::BeginStroke() {
  if (m_Image.Empty())
    return;
  m_InStroke = true;
  ++m_Seed;
  const size_t pixels = (size_t)m_Image.Width * m_Image.Height;
  m_Mask.assign(pixels, 0.0f);
  m_Before.resize(pixels * 4);
  m_X0 = m_Y0 = 0;
  m_X1 = m_Y1 = -1;
}

void Canvas::Blend(int x, int y, float strength, const Brush &brush, bool wrap) {
  const int w = (int)m_Image.Width, h = (int)m_Image.Height;
  int px = x, py = y;
  if (wrap) {
    px = (px % w + w) % w;
    py = (py % h + h) % h;
  } else if (px < 0 || py < 0 || px >= w || py >= h) {
    return;
  }
  if (brush.Shape == Tip::Spray && Hash(px, py, m_Seed) >= brush.Density)
    return;
  const size_t i = (size_t)py * w + px;
  if (strength <= m_Mask[i])
    return;
  if (m_Mask[i] == 0.0f)
    std::memcpy(&m_Before[i * 4], &m_Image.Pixels[i * 4], 4);
  m_Mask[i] = strength;
  const uint8_t *before = &m_Before[i * 4];
  uint8_t *out = &m_Image.Pixels[i * 4];
  const float alpha0 = before[3] / 255.0f;
  if (brush.Erase) {
    out[3] = ToByte(alpha0 * (1.0f - strength * brush.Opacity));
  } else {
    // Over: the brush's colour on top of what was there.
    const float k = strength * brush.Opacity * brush.Color.a;
    const float alpha = alpha0 + (1.0f - alpha0) * k;
    for (int c = 0; c < 3; ++c) {
      const float value = alpha > 1e-6f ? (before[c] / 255.0f * alpha0 * (1.0f - k) + brush.Color[c] * k) / alpha : brush.Color[c];
      out[c] = ToByte(value);
    }
    out[3] = ToByte(alpha);
  }
  if (m_X1 < m_X0) {
    m_X0 = m_X1 = px;
    m_Y0 = m_Y1 = py;
  } else {
    m_X0 = std::min(m_X0, px);
    m_Y0 = std::min(m_Y0, py);
    m_X1 = std::max(m_X1, px);
    m_Y1 = std::max(m_Y1, py);
  }
  m_Changed = true;
}

void Canvas::Segment(const glm::vec2 &a, const glm::vec2 &b, const Brush &brush, bool wrap) {
  CE_PROFILE_FUNCTION();
  if (!m_InStroke)
    return;
  const float radius = std::max(brush.Size * 0.5f, 0.5f);
  if (brush.Shape == Tip::Round || brush.Shape == Tip::Spray) {
    // A round tip swept along the segment: each pixel by its distance to it.
    const float hardness = std::clamp(brush.Hardness, 0.0f, 0.999f);
    const glm::vec2 lo = glm::min(a, b) - radius, hi = glm::max(a, b) + radius;
    for (int y = (int)std::floor(lo.y); y <= (int)std::ceil(hi.y); ++y)
      for (int x = (int)std::floor(lo.x); x <= (int)std::ceil(hi.x); ++x) {
        const float d = SegmentDistance(glm::vec2(x + 0.5f, y + 0.5f), a, b) / radius;
        if (d >= 1.0f)
          continue;
        const float e = std::clamp((d - hardness) / (1.0f - hardness), 0.0f, 1.0f);
        Blend(x, y, 1.0f - e * e * (3.0f - 2.0f * e), brush, wrap);
      }
    return;
  }
  // Other tips: stamped along it, close enough together to read as one stroke.
  const float spacing = std::max(radius * 0.15f, 0.5f);
  const int stamps = std::max(1, (int)std::ceil(glm::length(b - a) / spacing));
  const float reach = radius * 1.42f; // (a turned square's corners)
  for (int k = 0; k <= stamps; ++k) {
    const glm::vec2 c = a + (b - a) * ((float)k / (float)stamps);
    for (int y = (int)std::floor(c.y - reach); y <= (int)std::ceil(c.y + reach); ++y)
      for (int x = (int)std::floor(c.x - reach); x <= (int)std::ceil(c.x + reach); ++x)
        if (const float strength = TipCoverage(brush, glm::vec2(x + 0.5f, y + 0.5f) - c); strength > 0.0f)
          Blend(x, y, strength, brush, wrap);
  }
}

void Canvas::Area(const glm::vec2 &lo, const glm::vec2 &hi, const std::function<float(const glm::vec2 &)> &coverage,
                  const Brush &brush, bool wrap) {
  CE_PROFILE_FUNCTION();
  if (!m_InStroke)
    return;
  for (int y = (int)std::floor(lo.y); y <= (int)std::ceil(hi.y); ++y)
    for (int x = (int)std::floor(lo.x); x <= (int)std::ceil(hi.x); ++x)
      if (const float strength = coverage(glm::vec2(x + 0.5f, y + 0.5f)); strength > 0.0f)
        Blend(x, y, std::min(strength, 1.0f), brush, wrap);
}

void Canvas::EndStroke() {
  if (!m_InStroke)
    return;
  m_InStroke = false;
  if (m_X1 >= m_X0) {
    Record record = Capture(m_X0, m_Y0, m_X1, m_Y1);
    const int width = m_X1 - m_X0 + 1;
    for (int y = m_Y0; y <= m_Y1; ++y)
      for (int x = m_X0; x <= m_X1; ++x) {
        const size_t i = (size_t)y * m_Image.Width + x;
        if (m_Mask[i] > 0.0f)
          std::memcpy(&record.Pixels[((size_t)(y - m_Y0) * width + (x - m_X0)) * 4], &m_Before[i * 4], 4);
      }
    Push(std::move(record));
  }
  m_Mask = {};
  m_Before = {};
}

void Canvas::Fill(const glm::ivec2 &at, const glm::vec4 &color, float tolerance, bool wrap) {
  CE_PROFILE_FUNCTION();
  const int w = (int)m_Image.Width, h = (int)m_Image.Height;
  if (m_Image.Empty() || at.x < 0 || at.y < 0 || at.x >= w || at.y >= h)
    return;
  const glm::vec4 key = Pick(at);
  const uint8_t paint[4] = {ToByte(color.r), ToByte(color.g), ToByte(color.b), ToByte(color.a)};
  std::vector<uint8_t> seen((size_t)w * h, 0);
  std::queue<glm::ivec2> open;
  open.push(at);
  seen[(size_t)at.y * w + at.x] = 1;
  int x0 = at.x, y0 = at.y, x1 = at.x, y1 = at.y;
  std::vector<glm::ivec2> region;
  while (!open.empty()) {
    const glm::ivec2 p = open.front();
    open.pop();
    region.push_back(p);
    x0 = std::min(x0, p.x), y0 = std::min(y0, p.y), x1 = std::max(x1, p.x), y1 = std::max(y1, p.y);
    for (const glm::ivec2 d : {glm::ivec2(1, 0), glm::ivec2(-1, 0), glm::ivec2(0, 1), glm::ivec2(0, -1)}) {
      glm::ivec2 n = p + d;
      if (wrap)
        n = {(n.x % w + w) % w, (n.y % h + h) % h};
      else if (n.x < 0 || n.y < 0 || n.x >= w || n.y >= h)
        continue;
      uint8_t &s = seen[(size_t)n.y * w + n.x];
      if (s)
        continue;
      s = 1;
      if (glm::length(Pick(n) - key) * 0.5f <= tolerance)
        open.push(n);
    }
  }
  Push(Capture(x0, y0, x1, y1));
  for (const glm::ivec2 &p : region)
    std::memcpy(m_Image.At((uint32_t)p.x, (uint32_t)p.y), paint, 4);
  m_Changed = true;
}

glm::vec4 Canvas::Pick(const glm::ivec2 &at) const {
  const uint8_t *p = m_Image.At((uint32_t)at.x, (uint32_t)at.y);
  return glm::vec4(p[0], p[1], p[2], p[3]) / 255.0f;
}

void Canvas::Replace(const ImageOps::Image &image) {
  Record whole = Capture(0, 0, (int)m_Image.Width - 1, (int)m_Image.Height - 1);
  Push(std::move(whole));
  m_Image = image;
  m_Changed = true;
}

Canvas::Record Canvas::Capture(int x0, int y0, int x1, int y1) const {
  Record r;
  r.Width = m_Image.Width;
  r.Height = m_Image.Height;
  r.X0 = x0, r.Y0 = y0, r.X1 = x1, r.Y1 = y1;
  for (int y = y0; y <= y1; ++y) {
    const uint8_t *row = m_Image.At((uint32_t)x0, (uint32_t)y);
    r.Pixels.insert(r.Pixels.end(), row, row + (size_t)(x1 - x0 + 1) * 4);
  }
  return r;
}

void Canvas::Restore(const Record &r) {
  if (r.Width != m_Image.Width || r.Height != m_Image.Height) // (a Replace: the whole image)
    m_Image = ImageOps::Image::Make(r.Width, r.Height);
  const size_t bytes = (size_t)(r.X1 - r.X0 + 1) * 4;
  for (int y = r.Y0, k = 0; y <= r.Y1; ++y, ++k)
    std::memcpy(m_Image.At((uint32_t)r.X0, (uint32_t)y), &r.Pixels[k * bytes], bytes);
  m_Changed = true;
}

void Canvas::Push(Record record) {
  m_Undo.push_back(std::move(record));
  if (m_Undo.size() > kMaxUndo)
    m_Undo.erase(m_Undo.begin());
  m_Redo.clear();
}

void Canvas::Undo(bool redo) {
  auto &from = redo ? m_Redo : m_Undo;
  auto &to = redo ? m_Undo : m_Redo;
  if (from.empty() || m_InStroke)
    return;
  Record record = std::move(from.back());
  from.pop_back();
  // What's there now, for the other way (the whole image if the size is changing back).
  if (record.Width != m_Image.Width || record.Height != m_Image.Height)
    to.push_back(Capture(0, 0, (int)m_Image.Width - 1, (int)m_Image.Height - 1));
  else
    to.push_back(Capture(record.X0, record.Y0, record.X1, record.Y1));
  Restore(record);
}

} // namespace CatEngine
