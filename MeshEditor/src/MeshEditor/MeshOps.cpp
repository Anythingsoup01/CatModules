#include "cepch.h" // IWYU pragma: keep

#include "MeshEditor/MeshOps.h"

#include <set>

namespace CatEngine::MeshOps {

namespace {

bool FaceSelected(const PolyFace &face, const Selection &selection) {
  for (const PolyCorner &c : face.Corners)
    if (c.Vertex >= selection.size() || !selection[c.Vertex])
      return false;
  return !face.Corners.empty();
}

// Drops unused vertices, carrying the selection along.
void Compact(PolyMesh &mesh, Selection &selection) {
  const std::vector<int64_t> remap = mesh.RemoveUnused();
  Selection kept(mesh.Positions.size(), false);
  for (size_t i = 0; i < remap.size() && i < selection.size(); ++i)
    if (remap[i] >= 0 && selection[i])
      kept[(size_t)remap[i]] = true;
  selection = std::move(kept);
}

} // namespace

std::vector<uint32_t> SelectedFaces(const PolyMesh &mesh, const Selection &selection) {
  std::vector<uint32_t> out;
  for (uint32_t f = 0; f < mesh.Faces.size(); ++f)
    if (FaceSelected(mesh.Faces[f], selection))
      out.push_back(f);
  return out;
}

std::vector<std::pair<uint32_t, uint32_t>> Edges(const PolyMesh &mesh) {
  std::set<std::pair<uint32_t, uint32_t>> seen;
  for (const PolyFace &face : mesh.Faces)
    for (size_t i = 0; i < face.Corners.size(); ++i) {
      uint32_t a = face.Corners[i].Vertex, b = face.Corners[(i + 1) % face.Corners.size()].Vertex;
      if (a > b)
        std::swap(a, b);
      seen.insert({a, b});
    }
  return {seen.begin(), seen.end()};
}

glm::vec3 SelectionCenter(const PolyMesh &mesh, const Selection &selection) {
  glm::vec3 sum(0.0f);
  size_t count = 0;
  for (size_t v = 0; v < mesh.Positions.size() && v < selection.size(); ++v)
    if (selection[v]) {
      sum += mesh.Positions[v];
      ++count;
    }
  return count ? sum / (float)count : glm::vec3(0.0f);
}

size_t CountSelected(const Selection &selection) { return (size_t)std::count(selection.begin(), selection.end(), true); }

bool ExtrudeFaces(PolyMesh &mesh, Selection &selection, glm::vec3 &normal) {
  CE_PROFILE_FUNCTION();
  const std::vector<uint32_t> faces = SelectedFaces(mesh, selection);
  if (faces.empty())
    return false;
  normal = glm::vec3(0.0f);
  for (uint32_t f : faces)
    normal += mesh.FaceNormal(mesh.Faces[f]);
  normal = glm::length(normal) > 1e-6f ? glm::normalize(normal) : mesh.FaceNormal(mesh.Faces[faces[0]]);

  // The region's border: edges of selected faces whose other side isn't selected.
  std::set<std::pair<uint32_t, uint32_t>> directed;
  for (uint32_t f : faces) {
    const auto &c = mesh.Faces[f].Corners;
    for (size_t i = 0; i < c.size(); ++i)
      directed.insert({c[i].Vertex, c[(i + 1) % c.size()].Vertex});
  }

  // A copy of every vertex in the region.
  std::unordered_map<uint32_t, uint32_t> copyOf;
  for (uint32_t f : faces)
    for (const PolyCorner &c : mesh.Faces[f].Corners)
      if (!copyOf.contains(c.Vertex)) {
        copyOf[c.Vertex] = (uint32_t)mesh.Positions.size();
        mesh.Positions.push_back(mesh.Positions[c.Vertex]);
      }

  // Side faces along the border (old edge a->b to its copy b'->a', facing outward), then the
  // region moves onto the copies.
  std::vector<PolyFace> sides;
  for (uint32_t f : faces) {
    const PolyFace &face = mesh.Faces[f];
    const auto &c = face.Corners;
    for (size_t i = 0; i < c.size(); ++i) {
      const PolyCorner &a = c[i], &b = c[(i + 1) % c.size()];
      if (directed.contains({b.Vertex, a.Vertex}))
        continue; // inside the region
      PolyFace side;
      side.Material = face.Material;
      side.Corners = {a, b, {copyOf[b.Vertex], b.UV}, {copyOf[a.Vertex], a.UV}};
      sides.push_back(std::move(side));
    }
  }
  for (uint32_t f : faces)
    for (PolyCorner &c : mesh.Faces[f].Corners)
      c.Vertex = copyOf[c.Vertex];
  for (PolyFace &side : sides)
    mesh.Faces.push_back(std::move(side));

  selection.assign(mesh.Positions.size(), false);
  for (const auto &[original, copy] : copyOf)
    selection[copy] = true;
  Compact(mesh, selection); // (a closed region leaves its old vertices unused)
  return true;
}

bool InsetFaces(PolyMesh &mesh, Selection &selection, float amount) {
  CE_PROFILE_FUNCTION();
  const std::vector<uint32_t> faces = SelectedFaces(mesh, selection);
  if (faces.empty())
    return false;
  amount = std::clamp(amount, 0.0f, 0.999f);
  std::vector<uint32_t> inner;
  std::vector<PolyFace> rings;
  for (uint32_t f : faces) {
    PolyFace &face = mesh.Faces[f];
    const glm::vec3 center = mesh.FaceCenter(face);
    glm::vec2 uvCenter(0.0f);
    for (const PolyCorner &c : face.Corners)
      uvCenter += c.UV;
    uvCenter /= (float)face.Corners.size();

    std::vector<PolyCorner> shrunk;
    for (const PolyCorner &c : face.Corners) {
      const uint32_t v = (uint32_t)mesh.Positions.size();
      mesh.Positions.push_back(mesh.Positions[c.Vertex] + (center - mesh.Positions[c.Vertex]) * amount);
      shrunk.push_back({v, c.UV + (uvCenter - c.UV) * amount});
      inner.push_back(v);
    }
    const size_t n = face.Corners.size();
    for (size_t i = 0; i < n; ++i) {
      PolyFace ring;
      ring.Material = face.Material;
      ring.Corners = {face.Corners[i], face.Corners[(i + 1) % n], shrunk[(i + 1) % n], shrunk[i]};
      rings.push_back(std::move(ring));
    }
    face.Corners = std::move(shrunk);
  }
  for (PolyFace &ring : rings)
    mesh.Faces.push_back(std::move(ring));
  selection.assign(mesh.Positions.size(), false);
  for (uint32_t v : inner)
    selection[v] = true;
  return true;
}

void DeleteSelected(PolyMesh &mesh, Selection &selection, ElementMode mode) {
  CE_PROFILE_FUNCTION();
  auto selected = [&](uint32_t v) { return v < selection.size() && selection[v]; };
  std::erase_if(mesh.Faces, [&](const PolyFace &face) {
    const auto &c = face.Corners;
    switch (mode) {
    case ElementMode::Vertex:
      return std::any_of(c.begin(), c.end(), [&](const PolyCorner &k) { return selected(k.Vertex); });
    case ElementMode::Edge:
      for (size_t i = 0; i < c.size(); ++i)
        if (selected(c[i].Vertex) && selected(c[(i + 1) % c.size()].Vertex))
          return true;
      return false;
    default:
      return FaceSelected(face, selection);
    }
  });
  selection.assign(mesh.Positions.size(), false);
  Compact(mesh, selection);
}

bool MergeAtCenter(PolyMesh &mesh, Selection &selection) {
  CE_PROFILE_FUNCTION();
  if (CountSelected(selection) < 2)
    return false;
  const glm::vec3 center = SelectionCenter(mesh, selection);
  uint32_t target = 0;
  while (!selection[target])
    ++target;
  mesh.Positions[target] = center;
  for (PolyFace &face : mesh.Faces)
    for (PolyCorner &c : face.Corners)
      if (c.Vertex < selection.size() && selection[c.Vertex])
        c.Vertex = target;
  selection.assign(mesh.Positions.size(), false);
  selection[target] = true;
  Compact(mesh, selection);
  return true;
}

void FlipFaces(PolyMesh &mesh, const Selection &selection) {
  CE_PROFILE_FUNCTION();
  std::vector<uint32_t> faces = SelectedFaces(mesh, selection);
  if (faces.empty())
    for (uint32_t f = 0; f < mesh.Faces.size(); ++f)
      faces.push_back(f);
  for (uint32_t f : faces)
    std::reverse(mesh.Faces[f].Corners.begin(), mesh.Faces[f].Corners.end());
}

} // namespace CatEngine::MeshOps
