#pragma once

#include "CatEngine/Renderer/PolyMesh.h"

#include <vector>

// ---------------------------------------------------------------------------------------------
// The Mesh Editor's operations on a PolyMesh. The selection is per vertex (as in Blender): an
// edge is selected when both its ends are, a face when all its corners are.
// ---------------------------------------------------------------------------------------------
namespace CatEngine::MeshOps {

using Selection = std::vector<bool>; // one per vertex

enum class ElementMode { Vertex = 0, Edge, Face };

std::vector<uint32_t> SelectedFaces(const PolyMesh &mesh, const Selection &selection);
std::vector<std::pair<uint32_t, uint32_t>> Edges(const PolyMesh &mesh); // each once (a < b)
glm::vec3 SelectionCenter(const PolyMesh &mesh, const Selection &selection);
size_t CountSelected(const Selection &selection);

// The selected faces pulled off as a region: copies of their vertices, joined to the rest by
// side faces along the region's border. The copies end up selected; `normal` is the region's
// average facing (what the move after an extrude follows). False if no face is selected.
bool ExtrudeFaces(PolyMesh &mesh, Selection &selection, glm::vec3 &normal);
// Each selected face shrunk toward its centre by `amount` (0..1), with a ring of quads around it.
bool InsetFaces(PolyMesh &mesh, Selection &selection, float amount);
// Vertex mode: faces touching a selected vertex; Edge: faces along a selected edge; Face: the
// selected faces. Loose vertices go too.
void DeleteSelected(PolyMesh &mesh, Selection &selection, ElementMode mode);
// The selected vertices become one, at their centre.
bool MergeAtCenter(PolyMesh &mesh, Selection &selection);
// The selected faces turned to face the other way (all of them, if none is selected).
void FlipFaces(PolyMesh &mesh, const Selection &selection);

} // namespace CatEngine::MeshOps
