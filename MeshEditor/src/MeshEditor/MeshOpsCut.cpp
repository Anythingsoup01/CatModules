#include "cepch.h" // IWYU pragma: keep

#include "MeshEditor/MeshOpsCut.h"

#include <map>
#include <set>

namespace CatEngine::MeshOps {

namespace {

using Key = std::pair<uint32_t, uint32_t>;

// Each directed edge (a -> b, as a face runs) and where: (face, the corner a is at).
std::map<Key, std::pair<uint32_t, uint32_t>> DirectedEdges(const PolyMesh &mesh) {
  std::map<Key, std::pair<uint32_t, uint32_t>> out;
  for (uint32_t f = 0; f < mesh.Faces.size(); ++f) {
    const auto &c = mesh.Faces[f].Corners;
    for (uint32_t i = 0; i < c.size(); ++i)
      out[{c[i].Vertex, c[(i + 1) % c.size()].Vertex}] = {f, i};
  }
  return out;
}

// Drops vertices no face uses (the selection follows).
void Compact(PolyMesh &mesh, Selection &selection) {
  const std::vector<int64_t> remap = mesh.RemoveUnused();
  Selection kept(mesh.Positions.size(), false);
  for (size_t i = 0; i < remap.size() && i < selection.size(); ++i)
    if (remap[i] >= 0 && selection[i])
      kept[(size_t)remap[i]] = true;
  selection = std::move(kept);
}

struct Ring {
  std::vector<RingEdge> Edges;
  bool Closed = false;
};

Ring FindRing(const PolyMesh &mesh, uint32_t a, uint32_t b) {
  const auto directed = DirectedEdges(mesh);
  std::set<uint32_t> visited;
  Ring ring;
  // From an edge across quad after quad. `along`: the next face runs First -> Second (else the
  // other way); which it is stays the same along the walk.
  auto walk = [&](uint32_t first, uint32_t second, bool along, std::vector<RingEdge> &out) {
    for (;;) {
      const auto it = along ? directed.find({first, second}) : directed.find({second, first});
      if (it == directed.end())
        return;
      const auto [f, i] = it->second;
      const auto &c = mesh.Faces[f].Corners;
      if (c.size() != 4 || !visited.insert(f).second)
        return;
      // along: [first, second, x, y] -> (y, x); else [second, first, x, y] -> (x, y).
      const uint32_t nextFirst = along ? c[(i + 3) % 4].Vertex : c[(i + 2) % 4].Vertex;
      const uint32_t nextSecond = along ? c[(i + 2) % 4].Vertex : c[(i + 3) % 4].Vertex;
      if (PolyMesh::EdgeKey(nextFirst, nextSecond) == PolyMesh::EdgeKey(a, b)) {
        ring.Closed = true;
        return;
      }
      out.push_back({nextFirst, nextSecond});
      first = nextFirst;
      second = nextSecond;
    }
  };
  std::vector<RingEdge> forward, backward;
  walk(a, b, true, forward);
  walk(a, b, false, backward);
  ring.Edges.assign(backward.rbegin(), backward.rend());
  ring.Edges.push_back({a, b});
  ring.Edges.insert(ring.Edges.end(), forward.begin(), forward.end());
  return ring;
}

} // namespace

std::vector<RingEdge> EdgeRing(const PolyMesh &mesh, uint32_t a, uint32_t b) { return FindRing(mesh, a, b).Edges; }

std::vector<std::pair<glm::vec3, glm::vec3>> LoopCutPreview(const PolyMesh &mesh, uint32_t a, uint32_t b, float t) {
  const Ring ring = FindRing(mesh, a, b);
  auto at = [&](const RingEdge &e) { return glm::mix(mesh.Positions[e.First], mesh.Positions[e.Second], t); };
  std::vector<std::pair<glm::vec3, glm::vec3>> out;
  for (size_t k = 0; k + 1 < ring.Edges.size(); ++k)
    out.push_back({at(ring.Edges[k]), at(ring.Edges[k + 1])});
  if (ring.Closed && ring.Edges.size() > 2)
    out.push_back({at(ring.Edges.back()), at(ring.Edges.front())});
  return out;
}

bool LoopCut(PolyMesh &mesh, Selection &selection, uint32_t a, uint32_t b, float t) {
  CE_PROFILE_FUNCTION();
  const Ring ring = FindRing(mesh, a, b);
  if (ring.Edges.size() < 2 && !ring.Closed) {
    // A single edge: no quad on either side, so there's nothing to cut across.
    const auto directed = DirectedEdges(mesh);
    auto quad = [&](Key k) { auto it = directed.find(k); return it != directed.end() && mesh.Faces[it->second.first].Corners.size() == 4; };
    if (!quad({a, b}) && !quad({b, a}))
      return false;
  }
  struct Cut {
    uint32_t Vertex;
    uint32_t First; // the end t is measured from
  };
  std::map<Key, Cut> cuts;
  for (const RingEdge &e : ring.Edges) {
    const uint32_t v = (uint32_t)mesh.Positions.size();
    mesh.Positions.push_back(glm::mix(mesh.Positions[e.First], mesh.Positions[e.Second], t));
    cuts[PolyMesh::EdgeKey(e.First, e.Second)] = {v, e.First};
    const Key key = PolyMesh::EdgeKey(e.First, e.Second);
    if (mesh.Seams.erase(key)) {
      mesh.Seams.insert(PolyMesh::EdgeKey(e.First, v));
      mesh.Seams.insert(PolyMesh::EdgeKey(v, e.Second));
    }
  }
  // The new vertex on edge c[i] -> c[i+1] of a face, with its UV there.
  auto cornerOn = [&](const std::vector<PolyCorner> &c, size_t i, PolyCorner &out) {
    const PolyCorner &x = c[i], &y = c[(i + 1) % c.size()];
    const auto it = cuts.find(PolyMesh::EdgeKey(x.Vertex, y.Vertex));
    if (it == cuts.end())
      return false;
    const float param = x.Vertex == it->second.First ? t : 1.0f - t;
    out = {it->second.Vertex, glm::mix(x.UV, y.UV, param)};
    return true;
  };

  std::vector<PolyFace> faces;
  faces.reserve(mesh.Faces.size() + ring.Edges.size());
  for (const PolyFace &face : mesh.Faces) {
    const auto &c = face.Corners;
    bool split = false;
    if (c.size() == 4)
      for (size_t i = 0; i < 2 && !split; ++i) {
        PolyCorner n1, n2;
        if (cornerOn(c, i, n1) && cornerOn(c, i + 2, n2)) {
          faces.push_back({{c[i], n1, n2, c[(i + 3) % 4]}, face.Material});
          faces.push_back({{n1, c[i + 1], c[i + 2], n2}, face.Material});
          split = true;
        }
      }
    if (split)
      continue;
    PolyFace out{{}, face.Material};
    for (size_t i = 0; i < c.size(); ++i) {
      out.Corners.push_back(c[i]);
      PolyCorner n;
      if (cornerOn(c, i, n))
        out.Corners.push_back(n);
    }
    faces.push_back(std::move(out));
  }
  mesh.Faces = std::move(faces);
  selection.assign(mesh.Positions.size(), false);
  for (const auto &[key, cut] : cuts)
    selection[cut.Vertex] = true;
  return true;
}

// ---- Bevel ---------------------------------------------------------------------------------------

namespace {

std::set<Key> BevelledEdges(const PolyMesh &mesh, const Selection &selection,
                            const std::map<Key, std::pair<uint32_t, uint32_t>> &directed) {
  std::set<Key> out;
  for (const auto &[a, b] : Edges(mesh))
    if (a < selection.size() && b < selection.size() && selection[a] && selection[b] && directed.contains({a, b}) &&
        directed.contains({b, a}))
      out.insert({a, b});
  return out;
}

} // namespace

float MaxBevelWidth(const PolyMesh &mesh, const Selection &selection) {
  const auto directed = DirectedEdges(mesh);
  const std::set<Key> bevel = BevelledEdges(mesh, selection, directed);
  if (bevel.empty())
    return 0.0f;
  std::vector<bool> touched(mesh.Positions.size(), false);
  for (const auto &[a, b] : bevel)
    touched[a] = touched[b] = true;
  // The new vertices slide along the other edges at those vertices (from both ends, maybe).
  float shortest = std::numeric_limits<float>::max();
  for (const auto &[a, b] : Edges(mesh))
    if ((touched[a] || touched[b]) && !bevel.contains({a, b}))
      shortest = std::min(shortest, glm::length(mesh.Positions[a] - mesh.Positions[b]) * (touched[a] && touched[b] ? 0.48f : 0.95f));
  if (shortest == std::numeric_limits<float>::max()) // (every edge bevelled)
    for (const auto &[a, b] : bevel)
      shortest = std::min(shortest, glm::length(mesh.Positions[a] - mesh.Positions[b]) * 0.48f);
  return shortest;
}

bool BevelEdges(PolyMesh &mesh, Selection &selection, float width) {
  CE_PROFILE_FUNCTION();
  const auto directed = DirectedEdges(mesh);
  const std::set<Key> bevel = BevelledEdges(mesh, selection, directed);
  if (bevel.empty() || width <= 0.0f)
    return false;
  const uint32_t originalCount = (uint32_t)mesh.Positions.size();
  std::vector<int> degree(originalCount, 0);
  for (const auto &[a, b] : bevel)
    ++degree[a], ++degree[b];
  auto bevelled = [&](uint32_t a, uint32_t b) { return bevel.contains(PolyMesh::EdgeKey(a, b)); };

  std::vector<uint32_t> owner;  // new vertex - originalCount -> the vertex it replaces
  std::vector<glm::vec2> newUV; // (for caps)
  auto addVertex = [&](const glm::vec3 &p, const glm::vec2 &uv, uint32_t from) {
    mesh.Positions.push_back(p);
    owner.push_back(from);
    newUV.push_back(uv);
    return (uint32_t)mesh.Positions.size() - 1;
  };
  std::map<Key, uint32_t> onEdge; // (v, other): the new vertex on that edge, `width` from v
  // Per face, per corner: what the corner becomes (empty: unchanged).
  std::vector<std::vector<std::vector<PolyCorner>>> replace(mesh.Faces.size());

  // 1) Corners at a bevelled edge.
  for (uint32_t f = 0; f < mesh.Faces.size(); ++f) {
    const auto &c = mesh.Faces[f].Corners;
    const size_t n = c.size();
    replace[f].resize(n);
    for (size_t k = 0; k < n; ++k) {
      const uint32_t v = c[k].Vertex;
      if (degree[v] == 0)
        continue;
      const PolyCorner &prev = c[(k + n - 1) % n], &next = c[(k + 1) % n];
      const bool bp = bevelled(prev.Vertex, v), bn = bevelled(v, next.Vertex);
      const glm::vec3 p = mesh.Positions[v];
      const glm::vec3 toPrev = mesh.Positions[prev.Vertex] - p, toNext = mesh.Positions[next.Vertex] - p;
      const float lp = std::max(glm::length(toPrev), 1e-6f), ln = std::max(glm::length(toNext), 1e-6f);
      if (bp && bn) {
        // Both sides bevelled: inside the corner, `width` from each of its edges.
        // Inward is to the left walking the face's edges (they run counter-clockwise).
        const glm::vec3 dp = toPrev / lp, dn = toNext / ln;
        const glm::vec3 inward = glm::cross(mesh.FaceNormal(mesh.Faces[f]), dn);
        glm::vec3 sum = dp + dn;
        float sumLength = glm::length(sum);
        const float sinHalf = std::sqrt(std::max((1.0f - glm::dot(dp, dn)) * 0.5f, 0.0f));
        glm::vec3 offset;
        glm::vec2 uv;
        if (sumLength < 0.05f) {
          // A straight corner (a vertex in the middle of an edge): straight in.
          offset = inward * width;
          uv = c[k].UV;
        } else {
          if (glm::dot(sum, inward) < 0.0f) // a concave corner: the bisector points out of the face
            sum = -sum;
          offset = sum / sumLength * (width / std::max(sinHalf, 0.15f));
          const float along = width / std::max(sinHalf, 0.15f) / sumLength;
          const float sign = glm::dot(dp + dn, sum) < 0.0f ? -1.0f : 1.0f;
          uv = c[k].UV + sign * (along / lp) * (prev.UV - c[k].UV) + sign * (along / ln) * (next.UV - c[k].UV);
        }
        replace[f][k] = {{addVertex(p + offset, uv, v), uv}};
      } else if (bp != bn) {
        // One side bevelled: slides along the other edge (shared with the face across it).
        const PolyCorner &other = bn ? prev : next;
        const float length = bn ? lp : ln;
        const float s = std::min(width / length, 0.95f);
        const glm::vec2 uv = glm::mix(c[k].UV, other.UV, s);
        auto it = onEdge.find({v, other.Vertex});
        if (it == onEdge.end())
          it = onEdge.emplace(Key{v, other.Vertex}, addVertex(glm::mix(p, mesh.Positions[other.Vertex], s), uv, v)).first;
        replace[f][k] = {{it->second, uv}};
      }
    }
  }
  // 2) Corners at a bevelled vertex but on no bevelled edge (the faces capping a bevel's end):
  // the vertex gives way to the new vertices on its two edges there.
  for (uint32_t f = 0; f < mesh.Faces.size(); ++f) {
    const auto &c = mesh.Faces[f].Corners;
    const size_t n = c.size();
    for (size_t k = 0; k < n; ++k) {
      const uint32_t v = c[k].Vertex;
      if (degree[v] == 0 || !replace[f][k].empty())
        continue;
      const PolyCorner &prev = c[(k + n - 1) % n], &next = c[(k + 1) % n];
      std::vector<PolyCorner> corners;
      for (const PolyCorner *other : {&prev, &next})
        if (const auto it = onEdge.find({v, other->Vertex}); it != onEdge.end()) {
          const float length = std::max(glm::length(mesh.Positions[other->Vertex] - mesh.Positions[v]), 1e-6f);
          corners.push_back({it->second, glm::mix(c[k].UV, other->UV, std::min(width / length, 0.95f))});
        }
      if (!corners.empty())
        replace[f][k] = std::move(corners);
    }
  }

  // The faces, with their corners replaced.
  std::vector<PolyFace> faces;
  for (uint32_t f = 0; f < mesh.Faces.size(); ++f) {
    PolyFace out{{}, mesh.Faces[f].Material};
    for (size_t k = 0; k < mesh.Faces[f].Corners.size(); ++k)
      if (replace[f][k].empty())
        out.Corners.push_back(mesh.Faces[f].Corners[k]);
      else
        out.Corners.insert(out.Corners.end(), replace[f][k].begin(), replace[f][k].end());
    faces.push_back(std::move(out));
  }
  // A face along each bevelled edge, between the two faces that met there.
  for (const auto &[a, b] : bevel) {
    const auto [f1, i1] = directed.at({a, b}); // f1 runs a -> b
    const auto [f2, i2] = directed.at({b, a}); // f2 runs b -> a
    const size_t n1 = mesh.Faces[f1].Corners.size(), n2 = mesh.Faces[f2].Corners.size();
    if (replace[f1][i1].size() != 1 || replace[f1][(i1 + 1) % n1].size() != 1 || replace[f2][i2].size() != 1 ||
        replace[f2][(i2 + 1) % n2].size() != 1)
      continue;
    const PolyCorner A1 = replace[f1][i1][0], B1 = replace[f1][(i1 + 1) % n1][0];
    const PolyCorner B2 = replace[f2][i2][0], A2 = replace[f2][(i2 + 1) % n2][0];
    faces.push_back({{B1, A1, A2, B2}, mesh.Faces[f1].Material});
  }
  // Where three or more bevels meet a hole is left around the vertex: a face closes it.
  std::set<Key> present;
  for (const PolyFace &face : faces)
    for (size_t i = 0; i < face.Corners.size(); ++i)
      present.insert({face.Corners[i].Vertex, face.Corners[(i + 1) % face.Corners.size()].Vertex});
  std::map<uint32_t, std::map<uint32_t, uint32_t>> holes; // vertex -> (edge start -> end), reversed
  for (const auto &[x, y] : present)
    if (x >= originalCount && y >= originalCount && !present.contains({y, x}) && owner[x - originalCount] == owner[y - originalCount] &&
        degree[owner[x - originalCount]] >= 2)
      holes[owner[x - originalCount]][y] = x;
  for (const auto &[v, next] : holes) {
    PolyFace cap{{}, 0};
    uint32_t at = next.begin()->first;
    for (size_t guard = 0; guard <= next.size(); ++guard) {
      cap.Corners.push_back({at, newUV[at - originalCount]});
      const auto it = next.find(at);
      if (it == next.end())
        break;
      at = it->second;
      if (at == cap.Corners.front().Vertex) {
        if (cap.Corners.size() >= 3)
          faces.push_back(cap);
        break;
      }
    }
  }

  mesh.Faces = std::move(faces);
  selection.assign(mesh.Positions.size(), false);
  for (uint32_t v = originalCount; v < mesh.Positions.size(); ++v)
    selection[v] = true;
  Compact(mesh, selection);
  return true;
}

// ---- Knife ---------------------------------------------------------------------------------------

int KnifeCut(PolyMesh &mesh, Selection &selection, const glm::vec3 &point, const glm::vec3 &normal,
             const std::function<bool(const glm::vec3 &)> &allowed) {
  CE_PROFILE_FUNCTION();
  if (glm::length(normal) < 1e-8f)
    return 0;
  const glm::vec3 n = glm::normalize(normal);
  glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
  for (const glm::vec3 &p : mesh.Positions)
    lo = glm::min(lo, p), hi = glm::max(hi, p);
  const float eps = std::max(glm::length(hi - lo), 1e-3f) * 1e-5f;
  std::vector<float> side(mesh.Positions.size());
  for (size_t v = 0; v < side.size(); ++v)
    side[v] = glm::dot(mesh.Positions[v] - point, n);

  struct CutPoint {
    bool OnVertex;
    size_t Corner; // the vertex's corner, or the edge's start corner
  };
  std::map<uint32_t, std::array<CutPoint, 2>> accepted; // face -> its two cut points
  std::map<Key, std::pair<uint32_t, uint32_t>> edgeVertex; // edge -> (new vertex, the end at 0)
  std::vector<bool> cutVertex(mesh.Positions.size(), false);
  for (uint32_t f = 0; f < mesh.Faces.size(); ++f) {
    const auto &c = mesh.Faces[f].Corners;
    std::vector<CutPoint> points;
    std::vector<glm::vec3> where;
    for (size_t i = 0; i < c.size(); ++i) {
      const float d0 = side[c[i].Vertex], d1 = side[c[(i + 1) % c.size()].Vertex];
      if (std::abs(d0) < eps) {
        points.push_back({true, i});
        where.push_back(mesh.Positions[c[i].Vertex]);
      } else if (std::abs(d1) >= eps && (d0 < 0.0f) != (d1 < 0.0f)) {
        points.push_back({false, i});
        where.push_back(glm::mix(mesh.Positions[c[i].Vertex], mesh.Positions[c[(i + 1) % c.size()].Vertex], d0 / (d0 - d1)));
      }
    }
    if (points.size() != 2 || !allowed(where[0]) || !allowed(where[1]))
      continue;
    // Two corners already joined by an edge: nothing to cut.
    if (points[0].OnVertex && points[1].OnVertex) {
      const size_t gap = (points[1].Corner + c.size() - points[0].Corner) % c.size();
      if (gap == 1 || gap == c.size() - 1)
        continue;
    }
    accepted[f] = {points[0], points[1]};
    for (const CutPoint &p : points) {
      if (p.OnVertex) {
        cutVertex[c[p.Corner].Vertex] = true;
        continue;
      }
      const uint32_t x = c[p.Corner].Vertex, y = c[(p.Corner + 1) % c.size()].Vertex;
      const Key key = PolyMesh::EdgeKey(x, y);
      if (edgeVertex.contains(key))
        continue;
      const float s = side[key.first] / (side[key.first] - side[key.second]);
      edgeVertex[key] = {(uint32_t)mesh.Positions.size(), key.first};
      mesh.Positions.push_back(glm::mix(mesh.Positions[key.first], mesh.Positions[key.second], s));
    }
  }
  if (accepted.empty())
    return 0;

  std::vector<PolyFace> faces;
  for (uint32_t f = 0; f < mesh.Faces.size(); ++f) {
    const PolyFace &face = mesh.Faces[f];
    const auto &c = face.Corners;
    // The corners with the new edge vertices in, noting where this face's cut points landed.
    std::vector<PolyCorner> expanded;
    std::vector<size_t> vertexAt(c.size()), edgeAt(c.size(), SIZE_MAX);
    for (size_t i = 0; i < c.size(); ++i) {
      vertexAt[i] = expanded.size();
      expanded.push_back(c[i]);
      const PolyCorner &next = c[(i + 1) % c.size()];
      const auto it = edgeVertex.find(PolyMesh::EdgeKey(c[i].Vertex, next.Vertex));
      if (it != edgeVertex.end()) {
        const auto [v, zeroEnd] = it->second;
        const Key key = it->first;
        const float s = side[key.first] / (side[key.first] - side[key.second]);
        const float param = c[i].Vertex == zeroEnd ? s : 1.0f - s;
        edgeAt[i] = expanded.size();
        expanded.push_back({v, glm::mix(c[i].UV, next.UV, param)});
      }
    }
    const auto found = accepted.find(f);
    if (found == accepted.end()) {
      faces.push_back({std::move(expanded), face.Material});
      continue;
    }
    size_t p = found->second[0].OnVertex ? vertexAt[found->second[0].Corner] : edgeAt[found->second[0].Corner];
    size_t q = found->second[1].OnVertex ? vertexAt[found->second[1].Corner] : edgeAt[found->second[1].Corner];
    if (p == SIZE_MAX || q == SIZE_MAX) {
      faces.push_back({std::move(expanded), face.Material});
      continue;
    }
    const size_t m = expanded.size();
    PolyFace first{{}, face.Material}, second{{}, face.Material};
    for (size_t i = p;; i = (i + 1) % m) {
      first.Corners.push_back(expanded[i]);
      if (i == q)
        break;
    }
    for (size_t i = q;; i = (i + 1) % m) {
      second.Corners.push_back(expanded[i]);
      if (i == p)
        break;
    }
    if (first.Corners.size() >= 3 && second.Corners.size() >= 3) {
      faces.push_back(std::move(first));
      faces.push_back(std::move(second));
    } else {
      faces.push_back({std::move(expanded), face.Material});
    }
  }
  mesh.Faces = std::move(faces);
  selection.assign(mesh.Positions.size(), false);
  for (const auto &[key, made] : edgeVertex)
    selection[made.first] = true;
  for (size_t v = 0; v < cutVertex.size(); ++v)
    if (cutVertex[v])
      selection[v] = true;
  return (int)accepted.size();
}

} // namespace CatEngine::MeshOps
