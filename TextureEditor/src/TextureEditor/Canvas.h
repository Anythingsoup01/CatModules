#pragma once

#include "CatEngine/Renderer/ImageOps.h"

#include <glm/glm.hpp>

#include <functional>

// ---------------------------------------------------------------------------------------------
// Canvas: painting on an RGBA8 image (the Texture Editor's Paint mode).
//
// A brush (soft or hard edge, opacity, a colour with alpha) paints "over" what's there; the
// eraser takes alpha away. Its tip is a shape: round, square, diamond, flat (a calligraphy nib)
// turned to an angle, or a spray that touches only some of the pixels under it. A stroke is
// segments from one mouse position to the next, so it stays smooth however fast the mouse moves,
// and within one its opacity doesn't pile up. With `wrap` the brush runs off one edge onto the
// other (a texture that tiles). Area paints a filled shape the same way (the shape tools). Fill
// floods a colour over the area of similar colour. Undo per stroke, shape and fill.
// ---------------------------------------------------------------------------------------------
namespace CatEngine {

class Canvas {
public:
  enum class Tip : int { Round = 0, Square, Diamond, Flat, Spray, Count };
  static const char *TipName(Tip tip);

  struct Brush {
    glm::vec4 Color{0.9f, 0.3f, 0.2f, 1.0f};
    float Size = 32.0f;    // diameter, in pixels
    float Hardness = 0.6f; // 0 soft .. 1 hard
    float Opacity = 1.0f;
    bool Erase = false;
    Tip Shape = Tip::Round;
    float Angle = 0.0f;    // degrees: the Square, Diamond and Flat tips turned
    float Density = 0.25f; // Spray: the share of the pixels under it that it paints
  };
  // How strongly the tip covers `offset` (pixels from its centre): 0..1.
  static float TipCoverage(const Brush &brush, const glm::vec2 &offset);

  explicit Canvas(ImageOps::Image &image) : m_Image(image) {}

  void BeginStroke();
  // The brush along a -> b (pixel coordinates, (0, 0) the first pixel's corner).
  void Segment(const glm::vec2 &a, const glm::vec2 &b, const Brush &brush, bool wrap);
  // A filled shape, in a stroke: `coverage` (0..1) at each pixel centre in [lo, hi].
  void Area(const glm::vec2 &lo, const glm::vec2 &hi, const std::function<float(const glm::vec2 &)> &coverage,
            const Brush &brush, bool wrap);
  void EndStroke();
  bool InStroke() const { return m_InStroke; }

  // Floods `color` over the pixels joined to `at` within `tolerance` (0..1) of its colour.
  void Fill(const glm::ivec2 &at, const glm::vec4 &color, float tolerance, bool wrap);
  glm::vec4 Pick(const glm::ivec2 &at) const;

  // A whole new image (a replaced source), undoably.
  void Replace(const ImageOps::Image &image);

  bool CanUndo() const { return !m_Undo.empty(); }
  bool CanRedo() const { return !m_Redo.empty(); }
  void Undo(bool redo);
  void Forget() { m_Undo.clear(); m_Redo.clear(); } // (another image: the history doesn't apply)

  // Since the last call: whether pixels changed (to upload them).
  bool TakeChanged() {
    const bool changed = m_Changed;
    m_Changed = false;
    return changed;
  }

private:
  struct Record {
    uint32_t Width = 0, Height = 0; // the image's size then (a Replace changes it)
    int X0 = 0, Y0 = 0, X1 = -1, Y1 = -1;
    std::vector<uint8_t> Pixels; // the area
  };
  Record Capture(int x0, int y0, int x1, int y1) const;
  void Restore(const Record &record);
  void Push(Record record);
  // The brush at pixel (x, y) (wrapped, or skipped off the image) with this strength.
  void Blend(int x, int y, float strength, const Brush &brush, bool wrap);

  ImageOps::Image &m_Image;
  bool m_InStroke = false;
  uint32_t m_Seed = 0; // (the spray's pattern: a new one each stroke)
  std::vector<float> m_Mask;           // strongest coverage this stroke
  std::vector<uint8_t> m_Before;       // pixels as the stroke found them (where touched)
  int m_X0 = 0, m_Y0 = 0, m_X1 = -1, m_Y1 = -1; // the stroke's area
  std::vector<Record> m_Undo, m_Redo;
  bool m_Changed = false;
};

} // namespace CatEngine
