"""Read an edited glTF (.glb or .gltf, e.g. exported from Blender) back into a .cmp model.

Objects are matched to the game's meshes by the number at the start of their name, as written by
`export-model` ("11_obj_lampShape" -> mesh 11; Blender suffixes like ".001" are ignored). Meshes
that aren't in the file are left as they are. Each primitive's material is matched by name
("M_lamp"), so faces can be moved between the model's existing materials. Material groups of a
mesh that the file doesn't contain (e.g. night lights left out of a daytime export) are kept from
the original.
"""
import base64
import json
import re
import struct
from pathlib import Path

import numpy as np

from . import model as M, model_write as W
from .gltf import _flag

_CTYPES = {5120: np.int8, 5121: np.uint8, 5122: np.int16, 5123: np.uint16, 5125: np.uint32, 5126: np.float32}
_NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def read_gltf(path):
    path = Path(path)
    data = path.read_bytes()
    if data[:4] == b"glTF":
        jl = struct.unpack_from("<I", data, 12)[0]
        doc = json.loads(data[20:20 + jl])
        rest = data[20 + jl:]
        bins = [rest[8:8 + struct.unpack_from("<I", rest, 0)[0]]] if len(rest) >= 8 else [b""]
    else:
        doc = json.loads(data)
        bins = []
        for b in doc.get("buffers", []):
            uri = b.get("uri", "")
            if uri.startswith("data:"):
                bins.append(base64.b64decode(uri.split(",", 1)[1]))
            else:
                bins.append((path.parent / uri).read_bytes())
    return doc, bins


def _accessor(doc, bins, i):
    a = doc["accessors"][i]
    if "sparse" in a:
        raise ValueError("sparse glTF accessors aren't supported; re-export without them")
    v = doc["bufferViews"][a["bufferView"]]
    dt = np.dtype(_CTYPES[a["componentType"]]).newbyteorder("<")
    n = _NCOMP[a["type"]]
    start = v.get("byteOffset", 0) + a.get("byteOffset", 0)
    stride = v.get("byteStride") or dt.itemsize * n
    raw = bins[v.get("buffer", 0)]
    arr = np.ndarray((a["count"], n), dtype=dt, buffer=raw, offset=start, strides=(stride, dt.itemsize)).copy()
    if a.get("normalized") and dt.kind in "iu":
        arr = arr.astype(np.float64) / np.iinfo(dt).max
    return arr.astype(np.float64) if a["componentType"] == 5126 or a.get("normalized") else arr


def _node_matrix(node):
    if "matrix" in node:
        return np.array(node["matrix"], dtype=np.float64).reshape(4, 4).T
    t = node.get("translation", [0, 0, 0])
    x, y, z, w = node.get("rotation", [0, 0, 0, 1])
    s = node.get("scale", [1, 1, 1])
    r = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                  [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                  [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
    m = np.eye(4)
    m[:3, :3] = r * np.array(s)
    m[:3, 3] = t
    return m


def _world_matrices(doc):
    parent = {}
    for i, n in enumerate(doc.get("nodes", [])):
        for c in n.get("children", []):
            parent[c] = i
    cache = {}

    def get(i):
        if i not in cache:
            local = _node_matrix(doc["nodes"][i])
            cache[i] = get(parent[i]) @ local if i in parent else local
        return cache[i]
    return {i: get(i) for i in range(len(doc.get("nodes", [])))}


def import_meshes(cmp_buf, gltf_path, log=print):
    """Return (new .cmp bytes, list of replaced mesh indices)."""
    model = M.load(cmp_buf)
    doc, bins = read_gltf(gltf_path)
    worlds = _world_matrices(doc)
    mat_by_name = {m.get("name"): i for i, m in enumerate(model["materials"])}
    additive = {i for i, m in enumerate(model["materials"]) if _flag(m, "01") == 2}

    found = {}
    for i, node in enumerate(doc.get("nodes", [])):
        if "mesh" not in node:
            continue
        m = re.match(r"(\d+)_", node.get("name", ""))
        if not m:
            log(f"  skipped object {node.get('name')!r}: its name doesn't start with a mesh number")
            continue
        k = int(m.group(1))
        if k >= len(model["meshes"]):
            log(f"  skipped object {node.get('name')!r}: the model has no mesh {k}")
            continue
        found.setdefault(k, []).append(i)

    new_meshes = {}
    for k, node_ids in sorted(found.items()):
        orig = model["meshes"][k]
        if orig["bones"]:
            log(f"  skipped mesh {k} ({orig.get('name')}): skinned (character) meshes can't be imported yet")
            continue
        game_world = np.array(orig.get("matrix", np.eye(4)), dtype=np.float64)
        to_local = np.linalg.inv(game_world)
        values = {"pos": {}, "nrm": {}, "col": {}, "uv": {}}

        def index(kind, value):
            d = values[kind]
            if value not in d:
                d[value] = len(d)
            return d[value]

        groups = {}
        for ni in node_ids:
            mesh = doc["meshes"][doc["nodes"][ni]["mesh"]]
            xf = to_local @ worlds[ni]
            nxf = np.linalg.inv(xf[:3, :3]).T
            for prim in mesh["primitives"]:
                if prim.get("mode", 4) != 4:
                    raise ValueError(f"mesh {k}: only triangle meshes can be imported")
                attrs = prim["attributes"]
                pos = _accessor(doc, bins, attrs["POSITION"])
                pos = pos @ xf[:3, :3].T + xf[:3, 3]
                nrm = _accessor(doc, bins, attrs["NORMAL"]) @ nxf.T if "NORMAL" in attrs else None
                if nrm is not None:
                    nrm /= np.maximum(np.linalg.norm(nrm, axis=1, keepdims=True), 1e-9)
                uv = _accessor(doc, bins, attrs["TEXCOORD_0"]) if "TEXCOORD_0" in attrs else None
                col = _accessor(doc, bins, attrs["COLOR_0"]) if "COLOR_0" in attrs else None
                idx = (_accessor(doc, bins, prim["indices"]).ravel() if "indices" in prim
                       else np.arange(len(pos)))
                mname = doc["materials"][prim["material"]].get("name") if "material" in prim else None
                mat = mat_by_name.get(mname, orig["groups"][0]["material"] if orig["groups"] else 0)
                if col is not None:
                    if col.shape[1] == 3:
                        col = np.hstack([col, np.ones((len(col), 1))])
                    if mat in additive:          # undo the export's light -> opacity conversion
                        col = np.hstack([col[:, :3] * col[:, 3:], np.ones((len(col), 1))])
                verts = []
                for vi in idx:
                    p = index("pos", tuple(float(x) for x in np.float32(pos[vi])))
                    n = index("nrm", tuple(float(x) for x in np.float32(nrm[vi]))) if nrm is not None else 0
                    c = index("col", tuple(int(round(x * 255)) for x in np.clip(col[vi], 0, 1))) if col is not None else 0
                    t = index("uv", tuple(float(x) for x in np.float32(uv[vi]))) if uv is not None else 0
                    verts.append((p, n, c, t))
                tris = [[verts[i + 2], verts[i + 1], verts[i]] for i in range(0, len(verts) - 2, 3)]  # game winds clockwise
                groups.setdefault(mat, []).extend(tris)

        kept = [g for g in orig["groups"] if g["material"] not in groups and g["tris"]]
        if kept:
            s = orig["slots"]
            for g in kept:
                tris = []
                for tri in g["tris"]:
                    tv = []
                    for v in tri:
                        get = lambda name, d: tuple(orig[name][v[s[name]]]) if name in s and v[s[name]] is not None else d
                        tv.append((index("pos", get("pos", (0, 0, 0))), index("nrm", get("nrm", (0, 1, 0))),
                                   index("col", get("col", (255, 255, 255, 255))), index("uv", get("uv", (0, 0)))))
                    tris.append(tv)
                groups[g["material"]] = tris
            names = ", ".join(model["materials"][g["material"]].get("name", str(g["material"])) for g in kept)
            log(f"  mesh {k}: kept the original faces for materials not in the file ({names})")

        arrays = {kind: list(d) for kind, d in values.items()}
        for kind, src in (("nrm", "nrm"), ("col", "col"), ("uv", "uv")):
            if not orig[src] and kind != "nrm":
                arrays[kind] = []
        if not arrays["col"] and orig["col"]:
            arrays["col"] = [(255, 255, 255, 255)]
        new_meshes[k] = {**arrays, "groups": [{"material": m, "tris": t} for m, t in groups.items()]}
        tri_count = sum(len(t) for t in groups.values())
        log(f"  mesh {k} ({orig.get('name', '?')}): {tri_count} triangles, {len(arrays['pos'])} positions")
    return W.replace_meshes(cmp_buf, new_meshes, model["materials"]), sorted(new_meshes)
