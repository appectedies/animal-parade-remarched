"""Export a loaded .cmp model (apmod.model.load) as a binary glTF 2.0 file (.glb).

Unlike OBJ, glTF keeps vertex colors, transparency and two-sided materials, and embeds the textures,
so one file opens in Blender (File > Import > glTF 2.0) looking close to the game.

Material settings used (FMAT commands, see apmod/model.py):
  01 byte 2 == 2   additive blending (light glows); exported unlit, with vertex color turned into
                   color + alpha so black is see-through, which is what adding light looks like
  04 byte 2 == 0   drawn from both sides (plants, pots, lamp)
Texture alpha decides the alpha mode: none -> opaque, mostly 0/255 -> cutout (MASK), else BLEND.
"""
import io
import json
import re
import struct

import numpy as np


SEASONS = ["spring", "summer", "fall", "winter"]


def material_tags(name):
    """Visibility tags the game reads from a material name (main.dol 0x800F9E40): _SSabcd (shown in
    spring/summer/fall/winter unless the digit is 0) and _FDeesscd (shown from hour ss through hour ee
    when c is non-zero; d adds a condition we don't model)."""
    tags = {}
    m = re.search(r"_SS(\d{4})", name)
    if m:
        tags["seasons"] = [SEASONS[i] for i, c in enumerate(m.group(1)) if c != "0"]
    m = re.search(r"_FD(\d\d)(\d\d)(\d)(\d)", name)
    if m and m.group(3) != "0":
        tags["hours"] = (int(m.group(2)), int(m.group(1)))
    return tags


def visible(tags, season, hour):
    if "seasons" in tags and season not in tags["seasons"]:
        return False
    if "hours" in tags:
        first, last = tags["hours"]
        if last < first:
            last += 24
        if hour < first:
            hour += 24
        return first <= hour <= last
    return True


def _group_label(tags):
    parts = []
    if "seasons" in tags:
        parts.append("seasons: " + ", ".join(tags["seasons"]))
    if "hours" in tags:
        first, last = tags["hours"]
        parts.append(f"lit {first:02d}:00-{last:02d}:59")
    return " / ".join(parts)


def _flag(mat, cmd, byte=2):
    for c in mat["commands"]:
        if c.startswith(cmd):
            return int(c[byte * 2:byte * 2 + 2], 16)
    return 0


def _alpha_mode(img):
    a = img[..., 3]
    if a.min() == 255:
        return "OPAQUE"
    soft = np.count_nonzero((a > 16) & (a < 239)) / a.size
    return "BLEND" if soft > 0.05 else "MASK"


class _Bin:
    def __init__(self):
        self.data = bytearray()
        self.views = []
        self.accessors = []

    def view(self, raw, target=None):
        while len(self.data) % 4:
            self.data.append(0)
        v = {"buffer": 0, "byteOffset": len(self.data), "byteLength": len(raw)}
        if target:
            v["target"] = target
        self.data += raw
        self.views.append(v)
        return len(self.views) - 1

    def accessor(self, arr, ctype, kind, target, normalized=False, minmax=False):
        a = {"bufferView": self.view(arr.tobytes(), target), "componentType": ctype,
             "count": len(arr), "type": kind}
        if normalized:
            a["normalized"] = True
        if minmax:
            a["min"] = arr.min(0).tolist()
            a["max"] = arr.max(0).tolist()
        self.accessors.append(a)
        return len(self.accessors) - 1


def _quat(rot):
    """(x, y, z, w) of a rotation given as X, Y, Z angles applied in that order (model.node_matrix)."""
    import math
    rx, ry, rz = rot
    def q(axis, a):
        v = [0.0, 0.0, 0.0]
        v[axis] = math.sin(a / 2)
        return np.array(v + [math.cos(a / 2)])
    def mul(p, r):
        x1, y1, z1, w1 = p
        x2, y2, z2, w2 = r
        return np.array([w1 * x2 + x1 * w2 + y1 * z2 - z1 * y2, w1 * y2 - x1 * z2 + y1 * w2 + z1 * x2,
                         w1 * z2 + x1 * y2 - y1 * x2 + z1 * w2, w1 * w2 - x1 * x2 - y1 * y2 - z1 * z2])
    return mul(mul(q(2, rz), q(1, ry)), q(0, rx))


def _primitive(b, me, grp, mx, additive):
    s = me["slots"]
    keys, remap, idx = [], {}, []
    for tri in grp["tris"]:
        for v in reversed(tri):                # the game winds triangles clockwise
            key = tuple(v)
            if key not in remap:
                remap[key] = len(keys)
                keys.append(key)
            idx.append(remap[key])

    def column(name, default):
        i = s.get(name)
        if i is None or not me[name] or all(key[i] is None for key in keys):
            return None
        return np.array([me[name][key[i]] if key[i] is not None else default for key in keys], dtype=np.float64)

    pos = column("pos", (0, 0, 0)) @ mx[:3, :3].T + mx[:3, 3]
    attrs = {"POSITION": b.accessor(pos.astype(np.float32), 5126, "VEC3", 34962, minmax=True)}
    nrm = column("nrm", (0, 1, 0))
    if nrm is not None:
        nrm = nrm @ mx[:3, :3].T
        nrm /= np.maximum(np.linalg.norm(nrm, axis=1, keepdims=True), 1e-9)
        attrs["NORMAL"] = b.accessor(nrm.astype(np.float32), 5126, "VEC3", 34962)
    uv = column("uv", (0, 0))
    if uv is not None:
        attrs["TEXCOORD_0"] = b.accessor(uv.astype(np.float32), 5126, "VEC2", 34962)
    col = column("col", (255, 255, 255, 255))
    if col is not None:
        col = col / 255.0
        if additive:
            # added light: brightness becomes opacity, so black edges fade out
            peak = col[:, :3].max(1, keepdims=True)
            col = np.hstack([col[:, :3] / np.maximum(peak, 1e-6), peak * col[:, 3:]])
        attrs["COLOR_0"] = b.accessor((col * 255 + 0.5).astype(np.uint8), 5121, "VEC4", 34962, normalized=True)
    if me.get("skin") is not None:
        # up to 8 bones a vertex (the game uses at most 7): JOINTS_0/WEIGHTS_0, and _1 when needed
        infl = [sorted(me["skin"][key[s["pos"]]], key=lambda nw: -nw[1]) for key in keys]
        slots = 4 if max(len(x) for x in infl) <= 4 else 8
        joints = np.zeros((len(keys), slots), dtype=np.uint16)
        weights = np.zeros((len(keys), slots), dtype=np.float32)
        for i, x in enumerate(infl):
            for j, (node, w) in enumerate(x[:slots]):
                joints[i, j], weights[i, j] = node, w
        weights /= np.maximum(weights.sum(1, keepdims=True), 1e-9)
        for k in range(slots // 4):
            attrs[f"JOINTS_{k}"] = b.accessor(np.ascontiguousarray(joints[:, 4 * k:4 * k + 4]), 5123, "VEC4", 34962)
            attrs[f"WEIGHTS_{k}"] = b.accessor(np.ascontiguousarray(weights[:, 4 * k:4 * k + 4]), 5126, "VEC4", 34962)
    big = len(keys) > 65535
    ind = b.accessor(np.array(idx, dtype=np.uint32 if big else np.uint16), 5125 if big else 5123, "SCALAR", 34963)
    return {"attributes": attrs, "indices": ind}


FPS = 30.0   # motion frames a second: the game's logic rate, and the rate the motions were made at
             # (61% of them end on a whole second at 30: 29, 59, 89 frames...; README Animations)


def _animation(b, model, motion_doc, name):
    """One glTF animation from a motion (apmod.motion.load), sampled every frame. Bones are matched to
    the model's joints by name; channels a motion leaves out keep the joint's rest value."""
    from . import motion as MO
    by_name = {n: i for i, n in model.get("node_names", {}).items()}
    frames = max(1, int(round(motion_doc["length"])))
    times = np.arange(frames + 1, dtype=np.float32) / FPS
    t_acc = b.accessor(times, 5126, "SCALAR", None)
    b.accessors[t_acc]["min"], b.accessors[t_acc]["max"] = [0.0], [float(times[-1])]
    samplers, channels = [], []
    for bone in motion_doc["bones"]:
        j = by_name.get(bone["name"])
        if j is None or j >= len(model["nodes"]):
            continue
        rest = model["nodes"][j]
        ch = bone["channels"]

        def track(base, rest_values):
            cols = []
            for axis in range(3):
                c = ch.get(base + axis)
                cols.append([MO.sample(c, f) for f in range(frames + 1)] if c else [rest_values[axis]] * (frames + 1))
            return np.array(cols, dtype=np.float64).T
        if any(k in ch for k in (0, 1, 2)):
            eul = track(0, rest["rotate"])
            quats = np.array([_quat(e) for e in eul], dtype=np.float64)
            for i in range(1, len(quats)):           # keep neighbours on the same side (no long-way spins)
                if np.dot(quats[i], quats[i - 1]) < 0:
                    quats[i] = -quats[i]
            quats = quats.astype(np.float32)
            samplers.append({"input": t_acc, "output": b.accessor(quats, 5126, "VEC4", None), "interpolation": "LINEAR"})
            channels.append({"sampler": len(samplers) - 1, "target": {"node": j, "path": "rotation"}})
        if any(k in ch for k in (3, 4, 5)):
            samplers.append({"input": t_acc, "output": b.accessor(track(3, rest["translate"]).astype(np.float32), 5126, "VEC3", None),
                             "interpolation": "LINEAR"})
            channels.append({"sampler": len(samplers) - 1, "target": {"node": j, "path": "translation"}})
        if any(k in ch for k in (6, 7, 8)):
            samplers.append({"input": t_acc, "output": b.accessor(track(6, rest["scale"]).astype(np.float32), 5126, "VEC3", None),
                             "interpolation": "LINEAR"})
            channels.append({"sampler": len(samplers) - 1, "target": {"node": j, "path": "scale"}})
    return {"name": name, "samplers": samplers, "channels": channels} if channels else None


def export_glb(model, path, name, season="spring", hour=12, everything=False, animations=()):
    """Write a .glb. By default only the meshes the game shows at that season and hour are included;
    with everything=True all meshes are written, the time- and season-dependent ones grouped under
    named empty nodes so they can be hidden in Blender. animations: [(name, motion)]
    (apmod.motion.load), written as glTF animations on the skeleton (characters only)."""
    from PIL import Image
    b = _Bin()
    images, textures, tex_index = [], [], {}
    for i, img in enumerate(model["textures"]):
        if img is None:
            continue
        png = io.BytesIO()
        Image.fromarray(img, "RGBA").save(png, "PNG")
        images.append({"bufferView": b.view(png.getvalue()), "mimeType": "image/png", "name": f"{name}_tex{i}"})
        textures.append({"sampler": 0, "source": len(images) - 1})
        tex_index[i] = len(textures) - 1

    materials, additive, unlit_used = [], set(), False
    for m, mat in enumerate(model["materials"]):
        g = {"name": mat.get("name", f"mat{m}"),
             "pbrMetallicRoughness": {"metallicFactor": 0.0, "roughnessFactor": 1.0}}
        tex = next((t for t in mat["textures"] if t is not None), None)
        if tex in tex_index:
            g["pbrMetallicRoughness"]["baseColorTexture"] = {"index": tex_index[tex]}
            mode = _alpha_mode(model["textures"][tex])
            if mode != "OPAQUE":
                g["alphaMode"] = mode
        if _flag(mat, "04") == 0:
            g["doubleSided"] = True
        if _flag(mat, "01") == 2:
            additive.add(m)
            unlit_used = True
            g["alphaMode"] = "BLEND"
            g["extensions"] = {"KHR_materials_unlit": {}}
            g["extras"] = {"blend": "additive"}
        materials.append(g)

    meshes, nodes, roots, groups = [], [], [], {}
    # characters: the node tree becomes a skeleton (one joint per node, glTF node k = node k), skinned
    # meshes are bound to it, and meshes hanging off a single node become that joint's children
    skinned = bool(model.get("nodes")) and any(me.get("skin") is not None for me in model["meshes"])
    attached = {}
    if skinned:
        from . import model as M
        names = model.get("node_names", {})
        for i, n in enumerate(model["nodes"]):
            node = {"name": names.get(i, f"node{i}")}
            if any(n["translate"]):
                node["translation"] = list(map(float, n["translate"]))
            if any(n["rotate"]):
                node["rotation"] = _quat(n["rotate"]).tolist()
            if tuple(n["scale"]) != (1.0, 1.0, 1.0):
                node["scale"] = list(map(float, n["scale"]))
            nodes.append(node)
            if n["mesh"] is not None:
                attached[n["mesh"]] = i
        for i, n in enumerate(model["nodes"]):
            p = n["parent"]
            if p is None or p == i or p >= len(nodes):
                roots.append(i)
            else:
                nodes[p].setdefault("children", []).append(i)
        # rest pose for the inverse bind matrices; locators (attachment points such as LOC_R_item, and a
        # held item's node) sit at scale 0 until used, so they count as scale 1 here (no vertex uses them)
        rest = [dict(n, scale=tuple(s if abs(s) > 1e-6 else 1.0 for s in n["scale"])) for n in model["nodes"]]
        worlds = M.world_matrices(rest)
        ibm = np.array([np.linalg.inv(np.array(w, dtype=np.float64)).T.reshape(-1) for w in worlds], dtype=np.float32)
        skin_doc = {"joints": list(range(len(model["nodes"]))),
                    "inverseBindMatrices": b.accessor(ibm, 5126, "MAT4", None), "skeleton": roots[0]}
    for k, me in enumerate(model["meshes"]):
        mx = np.array(me.get("matrix", np.eye(4)), dtype=np.float64)
        is_skinned = skinned and me.get("skin") is not None
        on_joint = skinned and not is_skinned and k in attached
        if is_skinned or on_joint:
            mx = np.eye(4)       # (skinned: stored in model space; on a joint: in the joint's space)
        by_label = {}                       # one glTF mesh per visibility label, one primitive per group
        for grp in me["groups"]:
            if not grp["tris"]:
                continue
            mat = model["materials"][grp["material"]] if grp["material"] < len(model["materials"]) else {}
            tags = material_tags(mat.get("name", ""))
            if not everything and not visible(tags, season, hour):
                continue
            prim = _primitive(b, me, grp, mx, grp["material"] in additive)
            if grp["material"] < len(materials):
                prim["material"] = grp["material"]
            by_label.setdefault(_group_label(tags) if everything else "", []).append(prim)
        for g, prims in by_label.items():
            label = f"{k:02d}_{me.get('name', 'mesh')}"
            meshes.append({"name": label, "primitives": prims})
            nodes.append({"name": label, "mesh": len(meshes) - 1})
            node = len(nodes) - 1
            if is_skinned:
                nodes[node]["skin"] = 0
            if on_joint:
                nodes[attached[k]].setdefault("children", []).append(node)
                continue
            if g:
                if g not in groups:
                    nodes.append({"name": g, "children": []})
                    groups[g] = len(nodes) - 1
                    roots.append(groups[g])
                nodes[groups[g]]["children"].append(node)
            else:
                roots.append(node)

    doc = {"asset": {"version": "2.0", "generator": "apmod (Animal Parade modding tools)"},
           "scene": 0, "scenes": [{"name": name, "nodes": roots}],
           "nodes": nodes, "meshes": meshes, "materials": materials,
           "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
           "buffers": [{"byteLength": 0}], "bufferViews": b.views, "accessors": b.accessors}
    if skinned:
        doc["skins"] = [skin_doc]
        anims = [a for a in (_animation(b, model, m, n) for n, m in animations if m) if a]
        if anims:
            doc["animations"] = anims
    if images:
        doc["images"], doc["textures"] = images, textures
    if unlit_used:
        doc["extensionsUsed"] = ["KHR_materials_unlit"]
    while len(b.data) % 4:
        b.data.append(0)
    doc["buffers"][0]["byteLength"] = len(b.data)
    js = json.dumps(doc, separators=(",", ":")).encode()
    js += b" " * (-len(js) % 4)
    with open(path, "wb") as f:
        f.write(struct.pack("<3I", 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(b.data)))
        f.write(struct.pack("<2I", len(js), 0x4E4F534A) + js)
        f.write(struct.pack("<2I", len(b.data), 0x004E4942) + bytes(b.data))
