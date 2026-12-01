#pragma once

#include "MeshEditor/MeshOps.h"

#include <glm/glm.hpp>

// ---------------------------------------------------------------------------------------------
// UV mapping: seams, unwrapping and packing, on a PolyMesh's face-corner UVs. Each acts on the
// selected faces (all of them when none is), and lays its result out in the 0..1 square.
//
//   Unwrap          each piece cut by seams flattened with least-squares conformal maps (LSCM):
//                   angles kept as well as they can be. A closed piece (no seam opens it) is
//                   smart-projected instead.
//   Smart Project   faces grouped by facing (within an angle), each group projected flat
//   Cube Project    each face projected along the axis it faces most
//   From View       projected as the camera sees them
//   Pack            the islands (pieces connected in UV space) scaled to the same texel
//                   density and arranged without overlapping
// ---------------------------------------------------------------------------------------------
namespace CatEngine::MeshUV {

using MeshOps::Selection;

std::vector<uint32_t> TargetFaces(const PolyMesh &mesh, const Selection &selection);

// Edges with both ends selected become seams (or stop being them).
void MarkSeams(PolyMesh &mesh, const Selection &selection, bool seam);

void Unwrap(PolyMesh &mesh, const std::vector<uint32_t> &faces);
void SmartProject(PolyMesh &mesh, const std::vector<uint32_t> &faces, float angleDegrees = 66.0f);
void CubeProject(PolyMesh &mesh, const std::vector<uint32_t> &faces);
void ProjectFromView(PolyMesh &mesh, const std::vector<uint32_t> &faces, const glm::mat4 &viewProjection);
void Pack(PolyMesh &mesh, const std::vector<uint32_t> &faces, float margin = 0.01f);

// Faces joined in UV space (a shared edge with the same UVs on both sides).
std::vector<std::vector<uint32_t>> UVIslands(const PolyMesh &mesh, const std::vector<uint32_t> &faces);

} // namespace CatEngine::MeshUV
