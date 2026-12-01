#pragma once

#include "CatEngine/Renderer/PolyMesh.h"
#include "CatEngine/Renderer/Texture.h"

#include <functional>
#include <glm/glm.hpp>

// ---------------------------------------------------------------------------------------------
// TexturePainter: painting a mesh's surface into its textures, the way Substance Painter does.
//
// - A texture set: Base Color, Metallic / Roughness (green roughness, blue metallic, as glTF
//   packs them) and Normal (from painted height), one resolution, through the mesh's UVs (which
//   mustn't overlap).
// - Layers, bottom to top over the fill. Each holds colour, roughness, metallic and height, each
//   with its own coverage (what was painted there), and has an opacity and can be hidden.
// - A material brush paints any of those channels at once into the active layer. Dabs land on
//   the texels whose spot on the surface is inside the brush (on faces turned toward the
//   viewer), falling off by hardness, times an optional mask (a stencil). Within a stroke
//   opacity doesn't pile up. The eraser takes paint off the layer.
// - Height becomes the normal map's bumps (raised where it's above the middle). Layers' heights
//   add up (a layer's bumps sit on those below; its opacity scales them).
// - Strokes bleed a few texels past each UV island's edge, so seams don't show when filtered.
// - Undo per stroke (and per fill). Saved as a .catpaint (the layers, to carry on) and the
//   flattened textures (what materials use).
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
    float Height = 0.5f;     // -1 (dent) .. 1 (raise)
    bool PaintColor = true, PaintRoughness = true, PaintMetallic = false, PaintHeight = false;
  };
  struct Fill {
    glm::vec3 Color{0.8f};
    float Roughness = 0.6f;
    float Metallic = 0.0f;
  };
  struct Layer {
    std::string Name;
    bool Visible = true;
    float Opacity = 1.0f;
    std::vector<uint8_t> Color;    // RGBA: a = how much colour is painted there
    std::vector<uint8_t> Material; // RGBA: r roughness, g its coverage, b metallic, a its coverage
    std::vector<uint8_t> Height;   // 3 per texel: 16-bit height (hi, lo; 0.5 is flat), painted (255)
  };
  using Mask = std::function<float(const glm::vec3 &)>; // 0..1 by spot on the surface

  // A fresh texture set of `resolution` (square): the fill and one empty layer.
  void Create(uint32_t resolution, const Fill &fill);
  // Carries on from a saved .catpaint; false if it can't be read.
  bool Load(const std::filesystem::path &project);
  // Flattened textures (older saves) as the one layer; false if they can't be read.
  bool Import(const std::filesystem::path &baseColor, const std::filesystem::path &metallicRoughness);
  bool IsReady() const { return m_Size > 0; }
  uint32_t GetResolution() const { return m_Size; }
  Fill &GetFill() { return m_Fill; }

  // The UV coverage (which texels belong to a face) for seam padding and the overlap check.
  void SetMesh(const PolyMesh &mesh);
  // Share of the UV area that more than one face covers (0: no overlap).
  float GetOverlap() const { return m_Overlap; }

  // ---- Layers (index 0 is the bottom) ----
  const std::vector<Layer> &GetLayers() const { return m_Layers; }
  int GetActiveLayer() const { return m_Active; }
  void SetActiveLayer(int index);
  void AddLayer(const std::string &name = {}); // above the active one, and made active
  void DeleteLayer(int index);                 // (one always stays)
  void MoveLayer(int index, int delta);        // +1 up, -1 down
  void SetLayerVisible(int index, bool visible);
  void SetLayerOpacity(int index, float opacity);
  void RenameLayer(int index, const std::string &name);
  void FillLayer(const Brush &brush); // the active layer, everywhere, in the brush's channels (undoable)
  void ClearLayer();                  // the active layer emptied (undoable)

  // How strongly painted height bends the normals.
  float GetBumpStrength() const { return m_Bump; }
  void SetBumpStrength(float strength);
  bool HasHeight() const { return m_HasHeight; } // anything painted in height (a normal map to save)

  void BeginStroke();
  // One dab: everything within `radius` of `center` on the faces facing along -`viewDirection`.
  // With `from` (the stroke's previous dab), everything within `radius` of the line from there:
  // the stroke stays smooth however far apart the dabs are.
  void Dab(const PolyMesh &mesh, const Brush &brush, const glm::vec3 &center, float radius, const glm::vec3 &viewDirection,
           const Mask &mask = {}, const glm::vec3 *from = nullptr);
  void EndStroke();
  bool InStroke() const { return m_InStroke; }

  void FillAll(const Fill &fill); // the fill under every layer (undoable)
  bool CanUndo() const { return !m_Undo.empty(); }
  bool CanRedo() const { return !m_Redo.empty(); }
  void Undo(bool redo);

  // GPU textures (of the flattened layers), refreshed when they changed.
  const Ref<Texture2D> &GetBaseColorTexture();
  const Ref<Texture2D> &GetMetallicRoughnessTexture();
  const Ref<Texture2D> &GetNormalTexture();

  // The layers, to carry on painting.
  bool SaveProject(const std::filesystem::path &project) const;
  // The flattened textures as PNGs (row 0 at the top, as image files are). `normal` is written
  // only if there's height (else empty paths are fine).
  bool SaveTextures(const std::filesystem::path &baseColor, const std::filesystem::path &metallicRoughness,
                    const std::filesystem::path &normal) const;
  bool IsModified() const { return m_Modified; }
  void MarkSaved() { m_Modified = false; }

  // The flattened texel (for tests and pickers): colour, roughness, metallic, height.
  glm::vec4 SampleColor(uint32_t x, uint32_t y) const;
  float SampleHeight(uint32_t x, uint32_t y) const { return m_HeightFlat[(size_t)y * m_Size + x]; }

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
    Rect Grown(int by, int size) const {
      return {std::max(X0 - by, 0), std::max(Y0 - by, 0), std::min(X1 + by, size - 1), std::min(Y1 + by, size - 1)};
    }
  };
  struct Record {
    int Layer = -1; // -1: the fill
    Rect Area;
    std::vector<uint8_t> Color, Material, Height; // the layer's area (swapped by undo)
    Fill PreviousFill;
  };
  Layer MakeLayer(const std::string &name) const;
  Record Capture(int layer, const Rect &area) const;
  void Restore(const Record &record);
  void PushUndo(Record record);
  void Flatten(const Rect &area);   // the layers over the fill -> the flat buffers
  void Finish(const Rect &area);    // flatten, pad the seams, normals
  void UpdateNormals(const Rect &area);
  void Pad(const Rect &area);
  Rect Whole() const { return {0, 0, (int)m_Size - 1, (int)m_Size - 1}; }

private:
  uint32_t m_Size = 0;
  Fill m_Fill;
  std::vector<Layer> m_Layers;
  int m_Active = 0;
  float m_Bump = 3.0f;
  bool m_HasHeight = false;

  // Flattened
  std::vector<uint8_t> m_Color;             // RGBA, row 0 at v = 0 (the bottom)
  std::vector<uint8_t> m_MetallicRoughness; // RGBA: g roughness, b metallic
  std::vector<float> m_HeightFlat;          // 0..1, 0.5 flat
  std::vector<uint8_t> m_Normal;            // RGBA
  std::vector<uint8_t> m_Coverage;          // per texel: a face covers it
  float m_Overlap = 0.0f;

  // The stroke
  bool m_InStroke = false;
  std::vector<float> m_StrokeMask;                    // strongest coverage so far this stroke
  std::vector<uint8_t> m_StrokeColor, m_StrokeMaterial, m_StrokeHeight; // the layer before (where touched)
  Rect m_StrokeArea;
  std::vector<Record> m_Undo, m_Redo;
  bool m_Modified = false;

  Ref<Texture2D> m_BaseColorTexture, m_MetallicRoughnessTexture, m_NormalTexture;
  bool m_ColorDirty = true, m_MetallicRoughnessDirty = true, m_NormalDirty = true;
};

} // namespace CatEngine
