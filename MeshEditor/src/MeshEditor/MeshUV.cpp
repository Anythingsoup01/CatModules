#include "cepch.h" // IWYU pragma: keep

#include "MeshEditor/MeshUV.h"

#include <map>
#include <numeric>

namespace CatEngine::MeshUV {

namespace {

// Union-find over face indices.
struct Groups {
  std::vector<uint32_t> Parent;
  explicit Groups(size_t n) : Parent(n) { std::iota(Parent.begin(), Parent.end(), 0u); }
  uint32_t Find(uint32_t x) {
    while (Parent[x] != x)
      x = Parent[x] = Parent[Parent[x]];
    return x;
  }
  void Join(uint32_t a, uint32_t b) { Parent[Find(a)] = Find(b); }
};

// The faces (by position in `faces`) grouped by `connected(edge, faceA, cornerA, faceB, cornerB)`
// across shared edges.
template <typename Connected>
std::vector<std::vector<uint32_t>> Connect(const PolyMesh &mesh, const std::vector<uint32_t> &faces, Connected connected) {
  // Each directed edge -> (face slot, corner index)
  std::map<std::pair<uint32_t, uint32_t>, std::pair<uint32_t, uint32_t>> directed;
  for (uint32_t s = 0; s < faces.size(); ++s) {
    const auto &c = mesh.Faces[faces[s]].Corners;
    for (uint32_t i = 0; i < c.size(); ++i)
      directed[{c[i].Vertex, c[(i + 1) % c.size()].Vertex}] = {s, i};
  }
  Groups groups(faces.size());
  for (const auto &[edge, at] : directed) {
    auto other = directed.find({edge.second, edge.first});
    if (other != directed.end() && connected(edge, at, other->second))
      groups.Join(at.first, other->second.first);
  }
  std::map<uint32_t, std::vector<uint32_t>> byRoot;
  for (uint32_t s = 0; s < faces.size(); ++s)
    byRoot[groups.Find(s)].push_back(faces[s]);
  std::vector<std::vector<uint32_t>> out;
  for (auto &[root, list] : byRoot)
    out.push_back(std::move(list));
  return out;
}

float Area3D(const PolyMesh &mesh, const std::vector<uint32_t> &faces) {
  float area = 0.0f;
  for (uint32_t f : faces) {
    const auto &c = mesh.Faces[f].Corners;
    for (size_t i = 1; i + 1 < c.size(); ++i)
      area += glm::length(glm::cross(mesh.Positions[c[i].Vertex] - mesh.Positions[c[0].Vertex],
                                     mesh.Positions[c[i + 1].Vertex] - mesh.Positions[c[0].Vertex])) * 0.5f;
  }
  return area;
}

float AreaUV(const PolyMesh &mesh, const std::vector<uint32_t> &faces) {
  float area = 0.0f;
  for (uint32_t f : faces) {
    const auto &c = mesh.Faces[f].Corners;
    for (size_t i = 1; i + 1 < c.size(); ++i) {
      const glm::vec2 a = c[i].UV - c[0].UV, b = c[i + 1].UV - c[0].UV;
      area += std::abs(a.x * b.y - a.y * b.x) * 0.5f;
    }
  }
  return area;
}

// Faces projected flat along `normal` (their own plane's U and V axes).
void ProjectPlanar(PolyMesh &mesh, const std::vector<uint32_t> &faces, const glm::vec3 &normal) {
  const glm::vec3 n = glm::length(normal) > 1e-6f ? glm::normalize(normal) : glm::vec3(0, 1, 0);
  const glm::vec3 helper = std::abs(n.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(0, 0, -1);
  const glm::vec3 u = glm::normalize(glm::cross(helper, n));
  const glm::vec3 v = glm::cross(n, u);
  for (uint32_t f : faces)
    for (PolyCorner &c : mesh.Faces[f].Corners)
      c.UV = {glm::dot(mesh.Positions[c.Vertex], u), glm::dot(mesh.Positions[c.Vertex], v)};
}

// LSCM on one piece. One UV per "wedge": the face corners at a vertex that are joined across
// edges that aren't seams (a seam splits its vertices, one wedge per side: that's what opens
// the cut). False if it can't be solved (degenerate).
bool Conformal(PolyMesh &mesh, const std::vector<uint32_t> &faces) {
  CE_PROFILE_FUNCTION();
  // Every corner of the piece, and which corners are the same wedge.
  std::vector<std::pair<uint32_t, uint32_t>> corners; // (face, corner)
  std::unordered_map<uint64_t, uint32_t> cornerIndex; // face << 32 | corner -> corners[]
  for (uint32_t f : faces)
    for (uint32_t i = 0; i < mesh.Faces[f].Corners.size(); ++i) {
      cornerIndex[((uint64_t)f << 32) | i] = (uint32_t)corners.size();
      corners.push_back({f, i});
    }
  Groups wedges(corners.size());
  std::map<std::pair<uint32_t, uint32_t>, std::pair<uint32_t, uint32_t>> directed; // edge -> (face, start corner)
  for (uint32_t f : faces) {
    const auto &c = mesh.Faces[f].Corners;
    for (uint32_t i = 0; i < c.size(); ++i)
      directed[{c[i].Vertex, c[(i + 1) % c.size()].Vertex}] = {f, i};
  }
  for (const auto &[edge, at] : directed) {
    if (mesh.Seams.contains(PolyMesh::EdgeKey(edge.first, edge.second)))
      continue;
    auto other = directed.find({edge.second, edge.first});
    if (other == directed.end())
      continue;
    const auto [f, i] = at;
    const auto [g, j] = other->second;
    const uint32_t nf = (uint32_t)mesh.Faces[f].Corners.size(), ng = (uint32_t)mesh.Faces[g].Corners.size();
    // f runs a -> b from corner i; g runs b -> a from corner j.
    wedges.Join(cornerIndex[((uint64_t)f << 32) | i], cornerIndex[((uint64_t)g << 32) | ((j + 1) % ng)]);
    wedges.Join(cornerIndex[((uint64_t)f << 32) | ((i + 1) % nf)], cornerIndex[((uint64_t)g << 32) | j]);
  }
  std::unordered_map<uint32_t, uint32_t> unknownOf; // wedge root -> unknown
  std::vector<uint32_t> cornerUnknown(corners.size());
  std::vector<uint32_t> vertices; // the mesh vertex of each unknown
  for (uint32_t k = 0; k < corners.size(); ++k) {
    auto [it, added] = unknownOf.try_emplace(wedges.Find(k), (uint32_t)vertices.size());
    if (added)
      vertices.push_back(mesh.Faces[corners[k].first].Corners[corners[k].second].Vertex);
    cornerUnknown[k] = it->second;
  }
  auto unknown = [&](uint32_t f, uint32_t i) { return cornerUnknown[cornerIndex[((uint64_t)f << 32) | i]]; };
  const uint32_t n = (uint32_t)vertices.size();
  if (n < 3)
    return false;

  // Two pins far apart (the island's ends along its longest axis), at (0,0) and (1,0).
  glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
  for (uint32_t v : vertices) {
    lo = glm::min(lo, mesh.Positions[v]);
    hi = glm::max(hi, mesh.Positions[v]);
  }
  const glm::vec3 extent = hi - lo;
  const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0 : extent.y >= extent.z ? 1 : 2;
  uint32_t pinA = 0, pinB = 0;
  for (uint32_t i = 0; i < n; ++i) {
    if (mesh.Positions[vertices[i]][axis] < mesh.Positions[vertices[pinA]][axis])
      pinA = i;
    if (mesh.Positions[vertices[i]][axis] > mesh.Positions[vertices[pinB]][axis])
      pinB = i;
  }
  if (pinA == pinB)
    return false;

  // Two rows per triangle (real and imaginary parts of the conformality condition), each with
  // up to six terms: x = (u_0..u_n-1, v_0..v_n-1).
  struct Term {
    uint32_t Column;
    double Value;
  };
  std::vector<std::array<Term, 6>> rows;
  for (uint32_t f : faces) {
    const auto &c = mesh.Faces[f].Corners;
    for (size_t t = 1; t + 1 < c.size(); ++t) {
      const uint32_t idx[3] = {unknown(f, 0), unknown(f, (uint32_t)t), unknown(f, (uint32_t)t + 1)};
      const glm::dvec3 p0 = mesh.Positions[c[0].Vertex], p1 = mesh.Positions[c[t].Vertex], p2 = mesh.Positions[c[t + 1].Vertex];
      const glm::dvec3 e1 = p1 - p0, e2 = p2 - p0;
      const double len = glm::length(e1);
      const glm::dvec3 normal = glm::cross(e1, e2);
      if (len < 1e-12 || glm::length(normal) < 1e-18)
        continue;
      const glm::dvec3 x = e1 / len, y = glm::cross(glm::normalize(normal), x);
      const glm::dvec2 z[3] = {{0.0, 0.0}, {len, 0.0}, {glm::dot(e2, x), glm::dot(e2, y)}};
      const double twiceArea = len * z[2].y;
      if (twiceArea < 1e-18)
        continue;
      const double s = 1.0 / std::sqrt(twiceArea);
      const glm::dvec2 w[3] = {z[2] - z[1], z[0] - z[2], z[1] - z[0]};
      std::array<Term, 6> re, im;
      for (int k = 0; k < 3; ++k) {
        re[k] = {idx[k], w[k].x * s};
        re[k + 3] = {idx[k] + n, -w[k].y * s};
        im[k] = {idx[k], w[k].y * s};
        im[k + 3] = {idx[k] + n, w[k].x * s};
      }
      rows.push_back(re);
      rows.push_back(im);
    }
  }
  if (rows.empty())
    return false;

  // A start from the island's planar projection, turned and scaled so the pins land on theirs.
  std::vector<double> x(2 * n, 0.0);
  {
    glm::vec3 avg(0.0f);
    for (uint32_t f : faces)
      avg += mesh.FaceNormal(mesh.Faces[f]) * std::max(Area3D(mesh, {f}), 1e-12f);
    const glm::vec3 nn = glm::length(avg) > 1e-12f ? glm::normalize(avg) : glm::vec3(0, 1, 0);
    const glm::vec3 helper = std::abs(nn.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(0, 0, -1);
    const glm::vec3 u = glm::normalize(glm::cross(helper, nn)), v = glm::cross(nn, u);
    std::vector<glm::dvec2> plane(n);
    for (uint32_t i = 0; i < n; ++i)
      plane[i] = {glm::dot(mesh.Positions[vertices[i]], u), glm::dot(mesh.Positions[vertices[i]], v)};
    const glm::dvec2 d = plane[pinB] - plane[pinA];
    const double len2 = glm::dot(d, d);
    for (uint32_t i = 0; i < n; ++i) {
      const glm::dvec2 p = plane[i] - plane[pinA];
      // (similarity taking d to (1,0): multiply by conj(d)/|d|^2)
      x[i] = len2 > 0 ? (p.x * d.x + p.y * d.y) / len2 : 0.0;
      x[i + n] = len2 > 0 ? (p.y * d.x - p.x * d.y) / len2 : 0.0;
    }
  }
  auto pinned = [&](uint32_t col) { return col == pinA || col == pinB || col == pinA + n || col == pinB + n; };
  x[pinA] = 0.0;
  x[pinA + n] = 0.0;
  x[pinB] = 1.0;
  x[pinB + n] = 0.0;

  // Conjugate gradient on AtA x = 0 over the free unknowns (the pins stay put).
  auto applyNormal = [&](const std::vector<double> &in, std::vector<double> &out) {
    std::fill(out.begin(), out.end(), 0.0);
    for (const auto &row : rows) {
      double dot = 0.0;
      for (const Term &t : row)
        dot += t.Value * in[t.Column];
      for (const Term &t : row)
        out[t.Column] += t.Value * dot;
    }
  };
  const size_t m = 2 * (size_t)n;
  std::vector<double> r(m), p(m), Ap(m), diag(m, 0.0);
  for (const auto &row : rows)
    for (const Term &t : row)
      diag[t.Column] += t.Value * t.Value;
  applyNormal(x, r);
  for (size_t i = 0; i < m; ++i)
    r[i] = pinned((uint32_t)i) ? 0.0 : -r[i];
  std::vector<double> z(m);
  auto precondition = [&]() {
    for (size_t i = 0; i < m; ++i)
      z[i] = pinned((uint32_t)i) || diag[i] <= 0.0 ? 0.0 : r[i] / diag[i];
  };
  precondition();
  p = z;
  double rz = std::inner_product(r.begin(), r.end(), z.begin(), 0.0);
  const double start = rz;
  for (int iter = 0; iter < 4000 && rz > 1e-24 && rz > start * 1e-20; ++iter) {
    applyNormal(p, Ap);
    for (size_t i = 0; i < m; ++i)
      if (pinned((uint32_t)i))
        Ap[i] = 0.0;
    const double pAp = std::inner_product(p.begin(), p.end(), Ap.begin(), 0.0);
    if (std::abs(pAp) < 1e-300)
      break;
    const double alpha = rz / pAp;
    for (size_t i = 0; i < m; ++i) {
      x[i] += alpha * p[i];
      r[i] -= alpha * Ap[i];
    }
    precondition();
    const double rzNext = std::inner_product(r.begin(), r.end(), z.begin(), 0.0);
    const double beta = rzNext / rz;
    rz = rzNext;
    for (size_t i = 0; i < m; ++i)
      p[i] = z[i] + beta * p[i];
  }
  for (uint32_t f : faces)
    for (uint32_t k = 0; k < mesh.Faces[f].Corners.size(); ++k) {
      const uint32_t i = unknown(f, k);
      PolyCorner &c = mesh.Faces[f].Corners[k];
      c.UV = {(float)x[i], (float)x[i + n]};
      if (!std::isfinite(c.UV.x) || !std::isfinite(c.UV.y))
        return false;
    }
  return true;
}

// Whether a piece has an open border (an edge only one of its faces uses, or a seam).
bool IsOpen(const PolyMesh &mesh, const std::vector<uint32_t> &faces) {
  std::set<std::pair<uint32_t, uint32_t>> directed;
  for (uint32_t f : faces) {
    const auto &c = mesh.Faces[f].Corners;
    for (size_t i = 0; i < c.size(); ++i)
      directed.insert({c[i].Vertex, c[(i + 1) % c.size()].Vertex});
  }
  for (const auto &[a, b] : directed)
    if (!directed.contains({b, a}) || mesh.Seams.contains(PolyMesh::EdgeKey(a, b)))
      return true;
  return false;
}

} // namespace

std::vector<uint32_t> TargetFaces(const PolyMesh &mesh, const Selection &selection) {
  std::vector<uint32_t> faces = MeshOps::SelectedFaces(mesh, selection);
  if (faces.empty()) {
    faces.resize(mesh.Faces.size());
    std::iota(faces.begin(), faces.end(), 0u);
  }
  return faces;
}

void MarkSeams(PolyMesh &mesh, const Selection &selection, bool seam) {
  for (const auto &[a, b] : MeshOps::Edges(mesh))
    if (a < selection.size() && b < selection.size() && selection[a] && selection[b]) {
      if (seam)
        mesh.Seams.insert({a, b});
      else
        mesh.Seams.erase({a, b});
    }
}

std::vector<std::vector<uint32_t>> UVIslands(const PolyMesh &mesh, const std::vector<uint32_t> &faces) {
  return Connect(mesh, faces, [&](const std::pair<uint32_t, uint32_t> &, std::pair<uint32_t, uint32_t> a,
                                  std::pair<uint32_t, uint32_t> b) {
    // The same edge in both faces, with the same UVs at each end.
    const auto &ca = mesh.Faces[faces[a.first]].Corners, &cb = mesh.Faces[faces[b.first]].Corners;
    const PolyCorner &a0 = ca[a.second], &a1 = ca[(a.second + 1) % ca.size()];
    const PolyCorner &b0 = cb[b.second], &b1 = cb[(b.second + 1) % cb.size()];
    return glm::length(a0.UV - b1.UV) < 1e-5f && glm::length(a1.UV - b0.UV) < 1e-5f;
  });
}

void Unwrap(PolyMesh &mesh, const std::vector<uint32_t> &faces) {
  CE_PROFILE_FUNCTION();
  // The pieces the seams cut it into.
  auto pieces = Connect(mesh, faces, [&](const std::pair<uint32_t, uint32_t> &edge, auto, auto) {
    return !mesh.Seams.contains(PolyMesh::EdgeKey(edge.first, edge.second));
  });
  int closed = 0;
  for (const auto &piece : pieces) {
    if (!IsOpen(mesh, piece) || !Conformal(mesh, piece)) {
      ++closed;
      SmartProject(mesh, piece); // (packs that piece's own islands; everything is packed below)
    }
  }
  if (closed)
    CE_API_WARN("Unwrap: {} piece(s) had no seam to open them (or couldn't be flattened) and were smart-projected. "
                "Mark seams (edge mode, Mark Seam) where the mesh should be cut.",
                closed);
  Pack(mesh, faces);
}

void SmartProject(PolyMesh &mesh, const std::vector<uint32_t> &faces, float angleDegrees) {
  CE_PROFILE_FUNCTION();
  const float limit = std::cos(glm::radians(angleDegrees));
  std::vector<bool> done(mesh.Faces.size(), true);
  for (uint32_t f : faces)
    done[f] = false;
  // Neighbours across edges.
  std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> edgeFaces;
  for (uint32_t f : faces) {
    const auto &c = mesh.Faces[f].Corners;
    for (size_t i = 0; i < c.size(); ++i)
      edgeFaces[PolyMesh::EdgeKey(c[i].Vertex, c[(i + 1) % c.size()].Vertex)].push_back(f);
  }
  // Grow groups from the largest faces: neighbours facing within the angle of the seed.
  std::vector<uint32_t> order = faces;
  std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return Area3D(mesh, {a}) > Area3D(mesh, {b}); });
  for (uint32_t seed : order) {
    if (done[seed])
      continue;
    const glm::vec3 normal = mesh.FaceNormal(mesh.Faces[seed]);
    std::vector<uint32_t> group{seed}, stack{seed};
    done[seed] = true;
    while (!stack.empty()) {
      const uint32_t f = stack.back();
      stack.pop_back();
      const auto &c = mesh.Faces[f].Corners;
      for (size_t i = 0; i < c.size(); ++i)
        for (uint32_t g : edgeFaces[PolyMesh::EdgeKey(c[i].Vertex, c[(i + 1) % c.size()].Vertex)])
          if (!done[g] && glm::dot(mesh.FaceNormal(mesh.Faces[g]), normal) >= limit) {
            done[g] = true;
            group.push_back(g);
            stack.push_back(g);
          }
    }
    ProjectPlanar(mesh, group, normal);
  }
  Pack(mesh, faces);
}

void CubeProject(PolyMesh &mesh, const std::vector<uint32_t> &faces) {
  CE_PROFILE_FUNCTION();
  for (uint32_t f : faces) {
    const glm::vec3 n = mesh.FaceNormal(mesh.Faces[f]);
    const glm::vec3 a = glm::abs(n);
    glm::vec3 axis(0.0f);
    if (a.x >= a.y && a.x >= a.z)
      axis.x = n.x > 0 ? 1.0f : -1.0f;
    else if (a.y >= a.z)
      axis.y = n.y > 0 ? 1.0f : -1.0f;
    else
      axis.z = n.z > 0 ? 1.0f : -1.0f;
    ProjectPlanar(mesh, {f}, axis);
  }
  Pack(mesh, faces);
}

void ProjectFromView(PolyMesh &mesh, const std::vector<uint32_t> &faces, const glm::mat4 &viewProjection) {
  CE_PROFILE_FUNCTION();
  glm::vec2 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
  for (uint32_t f : faces)
    for (PolyCorner &c : mesh.Faces[f].Corners) {
      const glm::vec4 clip = viewProjection * glm::vec4(mesh.Positions[c.Vertex], 1.0f);
      c.UV = clip.w != 0.0f ? glm::vec2(clip) / clip.w : glm::vec2(0.0f);
      lo = glm::min(lo, c.UV);
      hi = glm::max(hi, c.UV);
    }
  // Into the 0..1 square, keeping its shape.
  const float size = std::max(std::max(hi.x - lo.x, hi.y - lo.y), 1e-6f);
  for (uint32_t f : faces)
    for (PolyCorner &c : mesh.Faces[f].Corners)
      c.UV = (c.UV - lo) / size;
}

void Pack(PolyMesh &mesh, const std::vector<uint32_t> &faces, float margin) {
  CE_PROFILE_FUNCTION();
  struct Island {
    std::vector<uint32_t> Faces;
    glm::vec2 Min, Max;
  };
  std::vector<Island> islands;
  for (auto &list : UVIslands(mesh, faces)) {
    Island island{std::move(list), {}, {}};
    // Turned so its long side lies along U (its UVs' principal axis), and scaled so every
    // island has the same texel density (its UV area matching its 3D area).
    glm::vec2 mean(0.0f);
    size_t count = 0;
    for (uint32_t f : island.Faces)
      for (const PolyCorner &c : mesh.Faces[f].Corners) {
        mean += c.UV;
        ++count;
      }
    mean /= (float)std::max<size_t>(count, 1);
    float sxx = 0, syy = 0, sxy = 0;
    for (uint32_t f : island.Faces)
      for (const PolyCorner &c : mesh.Faces[f].Corners) {
        const glm::vec2 d = c.UV - mean;
        sxx += d.x * d.x;
        syy += d.y * d.y;
        sxy += d.x * d.y;
      }
    const float angle = -0.5f * std::atan2(2.0f * sxy, sxx - syy);
    const float ca = std::cos(angle), sa = std::sin(angle);
    const float uvArea = AreaUV(mesh, island.Faces), area3D = Area3D(mesh, island.Faces);
    const float scale = uvArea > 1e-20f ? std::sqrt(area3D / uvArea) : 1.0f;
    island.Min = glm::vec2(std::numeric_limits<float>::max());
    island.Max = glm::vec2(-std::numeric_limits<float>::max());
    for (uint32_t f : island.Faces)
      for (PolyCorner &c : mesh.Faces[f].Corners) {
        const glm::vec2 d = c.UV - mean;
        c.UV = glm::vec2(d.x * ca - d.y * sa, d.x * sa + d.y * ca) * scale;
        island.Min = glm::min(island.Min, c.UV);
        island.Max = glm::max(island.Max, c.UV);
      }
    islands.push_back(std::move(island));
  }
  if (islands.empty())
    return;

  // Shelves: tallest first, rows as wide as a square of their total area.
  std::sort(islands.begin(), islands.end(), [](const Island &a, const Island &b) {
    return (a.Max.y - a.Min.y) > (b.Max.y - b.Min.y);
  });
  float total = 0.0f, widest = 0.0f;
  for (const Island &i : islands) {
    const glm::vec2 size = i.Max - i.Min;
    total += size.x * size.y;
    widest = std::max(widest, size.x);
  }
  const float gap = std::sqrt(std::max(total, 1e-12f)) * margin * 2.0f;
  const float rowWidth = std::max(std::sqrt(total) * 1.15f, widest);
  glm::vec2 cursor(0.0f);
  float rowHeight = 0.0f, usedW = 0.0f, usedH = 0.0f;
  std::vector<glm::vec2> placed(islands.size());
  for (size_t k = 0; k < islands.size(); ++k) {
    const glm::vec2 size = islands[k].Max - islands[k].Min;
    if (cursor.x > 0.0f && cursor.x + size.x > rowWidth) {
      cursor = {0.0f, cursor.y + rowHeight + gap};
      rowHeight = 0.0f;
    }
    placed[k] = cursor;
    cursor.x += size.x + gap;
    rowHeight = std::max(rowHeight, size.y);
    usedW = std::max(usedW, placed[k].x + size.x);
    usedH = std::max(usedH, placed[k].y + size.y);
  }
  // Fitted into the square, inside the margin.
  const float fit = (1.0f - 2.0f * margin) / std::max(std::max(usedW, usedH), 1e-12f);
  for (size_t k = 0; k < islands.size(); ++k)
    for (uint32_t f : islands[k].Faces)
      for (PolyCorner &c : mesh.Faces[f].Corners)
        c.UV = glm::vec2(margin) + (c.UV - islands[k].Min + placed[k]) * fit;
}

} // namespace CatEngine::MeshUV
