#pragma once

#include "MeshEditor/MeshOps.h"

#include <functional>

// ---------------------------------------------------------------------------------------------
// Cutting tools (as in Blender): loop cut, bevel, knife.
// ---------------------------------------------------------------------------------------------
namespace CatEngine::MeshOps {

// The ring of quads across edge (a, b): each edge the cut crosses, oriented so `First` is on
// the same side as a. Stops at a face that isn't a quad, at an open border, or when it closes.
struct RingEdge {
  uint32_t First, Second;
};
std::vector<RingEdge> EdgeRing(const PolyMesh &mesh, uint32_t a, uint32_t b);
// Where a loop cut at `t` (0 at a's side, 1 at b's) would go: a segment per quad it crosses.
std::vector<std::pair<glm::vec3, glm::vec3>> LoopCutPreview(const PolyMesh &mesh, uint32_t a, uint32_t b, float t);
// Cuts the ring across edge (a, b) at `t`: a new loop of vertices (selected, the rest not).
// Faces beyond the ring's ends that share a cut edge get the new vertex too (no cracks).
bool LoopCut(PolyMesh &mesh, Selection &selection, uint32_t a, uint32_t b, float t);

// The selected edges (both ends selected, two faces each) chamfered: each becomes a face
// `width` wide, with caps where bevelled edges meet. The new vertices end up selected.
bool BevelEdges(PolyMesh &mesh, Selection &selection, float width);
// The widest a bevel of the selected edges can be (before its sides would cross).
float MaxBevelWidth(const PolyMesh &mesh, const Selection &selection);

// Splits every face the plane (through `point`, facing `normal`) crosses exactly twice, where
// `allowed` accepts both crossing points (the knife's on-screen extent, visibility). Returns
// how many faces were cut; the new vertices end up selected.
int KnifeCut(PolyMesh &mesh, Selection &selection, const glm::vec3 &point, const glm::vec3 &normal,
             const std::function<bool(const glm::vec3 &)> &allowed);

} // namespace CatEngine::MeshOps
