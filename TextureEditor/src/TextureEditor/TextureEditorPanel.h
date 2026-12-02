#pragma once

#include "TextureEditor/Canvas.h"
#include "TextureEditor/TextureMaps.h"

#include "CatEngine/AssetManager/Asset.h"
#include "CatEngine/Editor/EditorPanel.h"
#include "CatEngine/Renderer/Framebuffer.h"
#include "CatEngine/Renderer/Texture.h"

// ---------------------------------------------------------------------------------------------
// Texture Editor: painting a texture, and its material maps, made from it (TextureMaps) and
// saved beside it.
//
// Paint mode: B brush, E eraser, G fill, L line, R rectangle, O ellipse; Alt+click picks a
// colour, [ ] size, Ctrl+Z / Ctrl+Y. The brush's tip is round, square, diamond, flat or a spray
// (Paint settings). Line, Rectangle and Ellipse drag out a shape, drawn with the brush or (the
// last two) filled; Shift keeps lines to 45 degrees and makes squares and circles. Strokes wrap
// round the edges when the texture tiles. Save Texture (Ctrl+S) writes its PNG (a
// .png beside it if it was another format); Replace Image loads another file into it. The maps
// follow what's painted. A texture made blank (Assets > Create Texture) opens here to paint.
//
// The map being looked at fills the view (the wheel zooms, right- or middle-drag pans); the
// strip below picks it. The sidebar has a live preview of the whole material (sphere, cube or
// plane; drag to turn it) and each map's settings. Save Maps writes <Texture>_Normal.png,
// _MetallicRoughness.png, _Occlusion.png, _Emission.png and _Height.png (the ones turned on) and
// imports them; Create Material makes <Texture>_Material using them all.
//
// While a slider moves the maps follow at preview size; they're made at full size when it stops.
// ---------------------------------------------------------------------------------------------
namespace CatEngine {

class TextureEditorPanel : public EditorPanel {
public:
  void OnImGuiRender(bool &isOpen) override;
  void SaveState(YAML::Emitter &out) const override;
  void LoadState(const YAML::Node &state) override;

  static void Open(AssetHandle texture);
  static bool IsShowing();
  static bool IsFocused(); // its keys are its own (Ctrl+Z, [ ], B / E / G while painting)

private:
  enum class View : int { Source = 0, Height, Normal, MetallicRoughness, Occlusion, Emission, Count };
  enum class Mode : int { Maps = 0, Paint };
  enum class PaintTool : int { Brush = 0, Eraser, Fill, Line, Rectangle, Ellipse };
  static bool IsShapeTool(PaintTool tool) { return tool >= PaintTool::Line; }

  bool LoadSource();          // the texture's pixels (from its file)
  void Regenerate(bool full); // the maps (at preview size while editing, else full)
  void Upload();              // the maps to the GPU
  void DrawToolbar();
  void DrawView(const glm::vec2 &size);
  void DrawStrip();
  void DrawSidebar();
  bool DrawSettings();        // true if a setting changed
  void DrawPreview(float side);
  bool SaveMaps(bool makeMaterial);
  bool SaveTexture();
  void ReplaceImage();
  void HandlePaint(bool hovered, const glm::vec2 &mouse, const glm::vec2 &imageMin, const glm::vec2 &extent);
  void DrawPaintSettings();
  // The shape from `a` to `b` (pixels) painted, as one undo step; and drawn on screen as a preview.
  void PaintShape(const glm::vec2 &a, const glm::vec2 &b, bool wrap);
  void DrawShapePreview(const glm::vec2 &a, const glm::vec2 &b, const glm::vec2 &imageMin, const glm::vec2 &extent);
  glm::vec2 ConstrainShape(const glm::vec2 &a, glm::vec2 b) const; // (Shift: 45 degrees, squares, circles)
  void DrawUnsavedPopup();
  void SourceChanged(bool strokeEnded); // the GPU copy, and the maps once a stroke ends
  const ImageOps::Image *MapFor(View view) const;

private:
  AssetHandle m_Texture = 0, m_LoadedFor = 0;
  bool m_DockToViewport = false, m_FocusPending = false;
  ImageOps::Image m_Source, m_SourcePreview;
  Canvas m_Canvas{m_Source};
  Mode m_Mode = Mode::Maps;
  PaintTool m_PaintTool = PaintTool::Brush;
  Canvas::Brush m_Brush;
  float m_FillTolerance = 0.1f;
  bool m_Stroking = false;
  bool m_Shaping = false, m_ShapeFilled = false;
  glm::vec2 m_ShapeStart{0.0f};
  glm::vec2 m_LastPixel{0.0f};
  bool m_SourceUnsaved = false;   // painted since saved
  bool m_SourceUploadPending = false;
  AssetHandle m_PendingOpen = 0;  // waiting on "unsaved painting?"
  glm::vec2 m_CursorPixel{-1.0f};
  TextureMaps::Settings m_Settings;
  TextureMaps::Maps m_Maps;
  bool m_MapsFull = false;    // m_Maps are at the texture's full size
  bool m_Editing = false;     // a slider is moving (preview size until it stops)
  bool m_Dirty = true;
  bool m_Unsaved = false;

  Ref<Texture2D> m_Gpu[(int)View::Count];
  View m_View = View::Normal;
  float m_Zoom = 1.0f;
  glm::vec2 m_Pan{0.0f};

  // The material preview
  Ref<Framebuffer> m_PreviewTarget;
  int m_PreviewShape = 0; // sphere, cube, plane
  float m_PreviewYaw = 3.74f, m_PreviewPitch = 0.35f; // (facing the middle of the texture on the sphere)
  float m_PreviewEmission = 1.0f;
};

} // namespace CatEngine
