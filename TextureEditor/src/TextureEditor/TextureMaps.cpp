#include "cepch.h" // IWYU pragma: keep

#include "TextureEditor/TextureMaps.h"

namespace CatEngine::TextureMaps {

namespace {

uint8_t ToByte(float v) { return (uint8_t)std::clamp((int)std::lround(v * 255.0f), 0, 255); }

float Smooth(float edge0, float edge1, float x) {
  if (edge1 <= edge0)
    return x >= edge0 ? 1.0f : 0.0f;
  const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

ImageOps::Image Gray(const std::vector<float> &values, uint32_t width, uint32_t height) {
  ImageOps::Image out = ImageOps::Image::Make(width, height);
  for (size_t i = 0; i < values.size(); ++i) {
    const uint8_t v = ToByte(values[i]);
    out.Pixels[i * 4 + 0] = out.Pixels[i * 4 + 1] = out.Pixels[i * 4 + 2] = v;
  }
  return out;
}

} // namespace

float ColorMatch(const glm::vec3 &color, const glm::vec3 &key, float tolerance, float softness) {
  const float distance = glm::length(color - key) / std::sqrt(3.0f); // 0..1
  return 1.0f - Smooth(tolerance, tolerance + std::max(softness, 1e-4f), distance);
}

Maps Generate(const ImageOps::Image &source, const Settings &s) {
  CE_PROFILE_FUNCTION();
  Maps maps;
  if (source.Empty())
    return maps;
  const uint32_t w = source.Width, h = source.Height;
  const size_t count = (size_t)w * h;
  const std::vector<float> brightness = ImageOps::Luminance(source);

  // Height: brightness, around its middle by the contrast, smoothed.
  std::vector<float> height(count);
  for (size_t i = 0; i < count; ++i) {
    const float b = s.InvertHeight ? 1.0f - brightness[i] : brightness[i];
    height[i] = std::clamp(0.5f + (b - 0.5f) * s.HeightContrast, 0.0f, 1.0f);
  }
  height = ImageOps::Blur(height, w, h, std::max(s.HeightBlur, 0), s.Tiles);
  maps.Height = Gray(height, w, h);

  if (s.Normal) {
    maps.Normal = ImageOps::Image::Make(w, h);
    ImageOps::HeightToNormal(height.data(), w, h, s.NormalStrength, s.Tiles, maps.Normal.Pixels.data());
    if (s.DirectX)
      for (size_t i = 0; i < count; ++i)
        maps.Normal.Pixels[i * 4 + 1] = 255 - maps.Normal.Pixels[i * 4 + 1];
  }

  if (s.Roughness || s.Metal != MetalMode::None) {
    maps.MetallicRoughness = ImageOps::Image::Make(w, h, {255, 255, 0, 255});
    for (size_t i = 0; i < count; ++i) {
      uint8_t *out = &maps.MetallicRoughness.Pixels[i * 4];
      const float b = brightness[i];
      float roughness = 1.0f;
      if (s.Roughness)
        roughness = std::clamp(s.RoughnessBase + s.RoughnessVariation * (s.BrightIsRough ? b - 0.5f : 0.5f - b) * 2.0f, 0.0f, 1.0f);
      float metallic = 0.0f;
      const glm::vec3 color(source.Pixels[i * 4] / 255.0f, source.Pixels[i * 4 + 1] / 255.0f, source.Pixels[i * 4 + 2] / 255.0f);
      switch (s.Metal) {
      case MetalMode::None: break;
      case MetalMode::Uniform: metallic = s.MetalValue; break;
      case MetalMode::Brightness:
        metallic = s.MetalValue * Smooth(s.MetalThreshold - s.MetalSoftness, s.MetalThreshold + s.MetalSoftness, b);
        break;
      case MetalMode::Color: metallic = s.MetalValue * ColorMatch(color, s.MetalColor, s.MetalTolerance); break;
      }
      out[1] = ToByte(roughness);
      out[2] = ToByte(metallic);
    }
  }

  if (s.Occlusion) {
    // A spot lower than the ground around it is in a crevice: darker the deeper it sits.
    const std::vector<float> around = ImageOps::Blur(height, w, h, std::max(s.OcclusionRadius, 1), s.Tiles);
    std::vector<float> occlusion(count);
    for (size_t i = 0; i < count; ++i)
      occlusion[i] = std::clamp(1.0f - std::max(around[i] - height[i], 0.0f) * 4.0f * s.OcclusionStrength, 0.0f, 1.0f);
    maps.Occlusion = Gray(occlusion, w, h);
  }

  if (s.Emission != EmissionMode::None) {
    maps.Emission = ImageOps::Image::Make(w, h);
    for (size_t i = 0; i < count; ++i) {
      const glm::vec3 color(source.Pixels[i * 4] / 255.0f, source.Pixels[i * 4 + 1] / 255.0f, source.Pixels[i * 4 + 2] / 255.0f);
      const float glow = s.Emission == EmissionMode::Brightness
                             ? Smooth(s.EmissionThreshold - s.EmissionSoftness, s.EmissionThreshold + s.EmissionSoftness, brightness[i])
                             : ColorMatch(color, s.EmissionColor, s.EmissionTolerance);
      const glm::vec3 emitted = (s.EmissionOwnColor ? color : s.EmissionTint) * glow;
      for (int c = 0; c < 3; ++c)
        maps.Emission.Pixels[i * 4 + c] = ToByte(emitted[c]);
    }
  }
  return maps;
}

} // namespace CatEngine::TextureMaps
