#pragma once

#include "CatEngine/Renderer/ImageOps.h"

#include <glm/glm.hpp>

// ---------------------------------------------------------------------------------------------
// TextureMaps: the maps a PBR material needs, made from one texture (its colour).
//
//   Height     brightness (inverted, sharpened or blurred as asked): what the rest start from
//   Normal     the height's slopes (OpenGL style, green up; DirectX flips green)
//   Metallic / Roughness  roughness from brightness around a base value; metallic uniform, by
//              brightness or by a picked colour. Packed glTF's way (G roughness, B metallic).
//   Occlusion  crevices: where the height sits below its surroundings
//   Emission   what glows: the brightest parts, or a picked colour, in their own colour or a tint
//
// Images are RGBA8, rows going up (as engine textures load).
// ---------------------------------------------------------------------------------------------
namespace CatEngine::TextureMaps {

enum class MetalMode : int { None = 0, Uniform, Brightness, Color };
enum class EmissionMode : int { None = 0, Brightness, Color };

struct Settings {
  bool Tiles = true; // the texture repeats: edges read across to the other side

  // Height
  bool InvertHeight = false; // dark is high (e.g. a photo of grooves lit from the front)
  int HeightBlur = 1;        // pixels: smooths noise out of the bumps
  float HeightContrast = 1.0f;

  // Normal
  bool Normal = true;
  float NormalStrength = 2.0f;
  bool DirectX = false; // green down (Unreal, 3ds Max); the engine and Blender use green up

  // Roughness
  bool Roughness = true;
  float RoughnessBase = 0.6f;
  float RoughnessVariation = 0.3f; // how far brightness moves it (bright: smoother)
  bool BrightIsRough = false;

  // Metallic
  MetalMode Metal = MetalMode::None;
  float MetalValue = 1.0f;
  float MetalThreshold = 0.7f, MetalSoftness = 0.1f; // (by brightness)
  glm::vec3 MetalColor{0.8f, 0.6f, 0.2f};
  float MetalTolerance = 0.2f; // (by colour)

  // Occlusion
  bool Occlusion = true;
  float OcclusionStrength = 1.0f;
  int OcclusionRadius = 8; // pixels: how wide a crevice counts

  // Emission
  EmissionMode Emission = EmissionMode::None;
  float EmissionThreshold = 0.85f, EmissionSoftness = 0.05f;
  glm::vec3 EmissionColor{1.0f, 0.5f, 0.1f};
  float EmissionTolerance = 0.2f;
  bool EmissionOwnColor = true; // glow in the texture's colour (else EmissionTint)
  glm::vec3 EmissionTint{1.0f};
};

struct Maps {
  ImageOps::Image Height, Normal, MetallicRoughness, Occlusion, Emission;
};

Maps Generate(const ImageOps::Image &source, const Settings &settings);

// 0..1: how much a colour is `key` (1 within the tolerance, fading over `softness` past it).
float ColorMatch(const glm::vec3 &color, const glm::vec3 &key, float tolerance, float softness = 0.08f);

} // namespace CatEngine::TextureMaps
