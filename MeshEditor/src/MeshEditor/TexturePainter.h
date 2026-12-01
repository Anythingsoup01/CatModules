#pragma once

#include "CatEngine/Renderer/PolyMesh.h"
#include "CatEngine/Renderer/Texture.h"

#include <glm/glm.hpp>

// ---------------------------------------------------------------------------------------------
// TexturePainter: painting a mesh's surface into its textures, the way Substance Painter does.
//
// - A texture set: Base Color (rgb) and Metallic / Roughness (green roughness, blue metallic,
//   as glTF packs them), at one resolution, through the mesh's UVs (which mustn't overlap).
// - A material brush paints any of colour, roughness and metallic at once. Dabs land on the
//   texels whose spot on the surface is inside the brush (on faces turned toward the viewer),
//   falling off by hardness. Within a stroke opacity doesn't pile up.
// - The eraser paints back to the fill. Undo is per stroke.
// - Strokes bleed a few texels past each UV island's edge, so seams don't show when the
//   texture is filtered.
// ---------------------------------------------------------------------------------------------
namespace CatEngine {

class TexturePainter {
public:
  struct Brush {
    float Size = 60.0f;      // diameter, in screen pixels
    float Hardness = 0.5f;   // 0 soft .. 1 hard edge
    float Opacity = 1.0f;
    float Spacing = 0.12f;   // between dabs, as a fraction of the size
    bool Erase = false;
    bool MirrorX = false;    // paint the other side of X too
    glm::vec3 Color{0.85f, 0.25f, 0.2f};
    float Roughness = 0.4f;
    float Metallic = 0.0f;
    bool PaintColor = true, PaintRoughness = true, PaintMetallic = false;
  };
  struct Fill {
    glm::vec3 Color{0.8f};
    float Roughness = 0.6f;
    float Metallic = 0.0f;
  };

  // A fresh texture set of `resolution` (square), everything at the fill.
  void Create(uint32_t resolution, const Fill &fill);
  // Continues from saved textures (the same size); false if they can't be read.
  bool Load(const std::filesystem::path &baseColor, const std::filesystem::path &metallicRoughness);
  bool IsReady() const { return m_Size > 0; }
  uint32_t GetResolution() const { return m_Size; }
  Fill &GetFill() { return m_Fill; }

  // The UV coverage (which texels belong to a face) for seam padding and the overlap check.
  void SetMesh(const PolyMesh &mesh);
  // Share of the UV area that more than one face covers (0: no overlap).
  float GetOverlap() const { return m_Overlap; }

  void BeginStroke();
  // One dab: everything within `radius` of `center` on the faces facing along -`viewDirection`.
  void Dab(const PolyMesh &mesh, const Brush &brush, const glm::vec3 &center, float radius, const glm::vec3 &viewDirection);
  void EndStroke();
  bool InStroke() const { return m_InStroke; }

  void FillAll(const Fill &fill); // (undoable)
  bool CanUndo() const { return !m_Undo.empty(); }
  bool CanRedo() const { return !m_Redo.empty(); }
  void Undo(bool redo);

  // GPU textures, refreshed from the buffers when they changed.
  const Ref<Texture2D> &GetBaseColorTexture();
  const Ref<Texture2D> &GetMetallicRoughnessTexture();

  // As PNGs (row 0 at the top, as image files are).
  bool Save(const std::filesystem::path &baseColor, const std::filesystem::path &metallicRoughness) const;
  bool IsModified() const { return m_Modified; }
  void MarkSaved() { m_Modified = false; }

private:
  struct Rect {
    int X0 = 0, Y0 = 0, X1 = -1, Y1 = -1; // inclusive
    bool Empty() const { return X1 < X0 || Y1 < Y0; }
    void Add(int x, int y) {
      if (Empty()) {
        X0 = X1 = x;
        Y0 = Y1 = y;
      } else {
        X0 = std::min(X0, x);
        Y0 = std::min(Y0, y);
        X1 = std::max(X1, x);
        Y1 = std::max(Y1, y);
      }
    }
  };
  struct Record {
    Rect Area;
    std::vector<uint8_t> Color, MetallicRoughness; // the area's pixels (before / after, swapped by undo)
  };
  Record Capture(const Rect &area) const;
  void Restore(const Record &record);
  void Pad(const Rect &area);

private:
  uint32_t m_Size = 0;
  Fill m_Fill;
  std::vector<uint8_t> m_Color;             // RGBA, row 0 at v = 0 (the bottom)
  std::vector<uint8_t> m_MetallicRoughness; // RGBA: g roughness, b metallic
  std::vector<uint8_t> m_Coverage;          // per texel: faces covering it (capped at 2)
  float m_Overlap = 0.0f;

  bool m_InStroke = false;
  std::vector<uint8_t> m_StrokeColor, m_StrokeMetallicRoughness; // as the stroke began
  std::vector<float> m_StrokeMask;                                // strongest coverage so far
  Rect m_StrokeArea;
  std::vector<Record> m_Undo, m_Redo;
  bool m_Modified = false;

  Ref<Texture2D> m_BaseColorTexture, m_MetallicRoughnessTexture;
  bool m_ColorDirty = true, m_MetallicRoughnessDirty = true;
};

} // namespace CatEngine
