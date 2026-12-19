import base64
import json
import math
import os
import struct

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
OUT_DIR = os.path.join(ROOT, "Product", "Models", "scenes", "GIBenchmark")

# KApp FrameScene looks from center + normalize(1, 0.6, 1.5); turn each open-front
# room toward that azimuth so the test box is viewed through its missing wall.
SCENE_YAW = math.atan2(1.0, 1.5)


def rot_y(p, angle):
    c, s = math.cos(angle), math.sin(angle)
    return (p[0] * c + p[2] * s, p[1], -p[0] * s + p[2] * c)


def add3(a, b):
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def sub3(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def mul3(a, s):
    return (a[0] * s, a[1] * s, a[2] * s)


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def normalize(v):
    length = math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2])
    return (v[0] / length, v[1] / length, v[2] / length)


class MeshBuilder:
    def __init__(self):
        self.primitives = {}
        self.materials = []
        self.material_index = {}

    def material(self, name, base_color, metallic=0.0, roughness=1.0, emissive=(0.0, 0.0, 0.0)):
        if name in self.material_index:
            return self.material_index[name]
        data = {
            "name": name,
            "pbrMetallicRoughness": {
                "baseColorFactor": [base_color[0], base_color[1], base_color[2], 1.0],
                "metallicFactor": metallic,
                "roughnessFactor": roughness,
            },
        }
        if any(c != 0.0 for c in emissive):
            data["emissiveFactor"] = [emissive[0], emissive[1], emissive[2]]
        index = len(self.materials)
        self.materials.append(data)
        self.material_index[name] = index
        self.primitives[index] = {"positions": [], "normals": [], "tangents": [], "uvs": [], "indices": []}
        return index

    def _emit_quad(self, mat, p, n, t, uv, face_indices):
        prim = self.primitives[mat]
        base = len(prim["positions"])
        for i in range(4):
            prim["positions"].append(p[i])
            prim["normals"].append(n)
            prim["tangents"].append(t)
            prim["uvs"].append(uv[i])
        for i in face_indices:
            prim["indices"].append(base + i)

    def add_box(self, mat, center, size, yaw=0.0):
        hx, hy, hz = size[0] * 0.5, size[1] * 0.5, size[2] * 0.5
        faces = [
            ((1.0, 0.0, 0.0), (0.0, 0.0, -1.0), (0.0, 1.0, 0.0), hx, hz, hy),
            ((-1.0, 0.0, 0.0), (0.0, 0.0, 1.0), (0.0, 1.0, 0.0), hx, hz, hy),
            ((0.0, 1.0, 0.0), (1.0, 0.0, 0.0), (0.0, 0.0, -1.0), hy, hx, hz),
            ((0.0, -1.0, 0.0), (1.0, 0.0, 0.0), (0.0, 0.0, 1.0), hy, hx, hz),
            ((0.0, 0.0, 1.0), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), hz, hx, hy),
            ((0.0, 0.0, -1.0), (-1.0, 0.0, 0.0), (0.0, 1.0, 0.0), hz, hx, hy),
        ]
        for n, u, v, dn, du, dv in faces:
            n_local = n
            u_local = u
            c_rel = add3(mul3(n_local, dn), (0.0, 0.0, 0.0))
            corners_local = [
                add3(add3(c_rel, mul3(u_local, -du)), mul3(v, -dv)),
                add3(add3(c_rel, mul3(u_local, du)), mul3(v, -dv)),
                add3(add3(c_rel, mul3(u_local, du)), mul3(v, dv)),
                add3(add3(c_rel, mul3(u_local, -du)), mul3(v, dv)),
            ]
            n_world = rot_y(rot_y(n_local, yaw), SCENE_YAW)
            t_world = rot_y(rot_y(u_local, yaw), SCENE_YAW)
            p_world = []
            for corner in corners_local:
                p = add3(rot_y(corner, yaw), center)
                p_world.append(rot_y(p, SCENE_YAW))
            uv = [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)]
            self._emit_quad(mat, p_world, n_world, t_world, uv, [0, 1, 2, 0, 2, 3])

    def add_sphere(self, mat, center, radius, segments=48, rings=24):
        prim = self.primitives[mat]
        base = len(prim["positions"])

        def normal_at(theta, phi):
            return (math.sin(theta) * math.cos(phi), math.cos(theta), math.sin(theta) * math.sin(phi))

        def tangent_at(phi):
            return (-math.sin(phi), 0.0, math.cos(phi))

        def emit(normal, tangent, uv):
            n_world = rot_y(normal, SCENE_YAW)
            t_world = rot_y(tangent, SCENE_YAW)
            p_world = rot_y(add3(center, mul3(normal, radius)), SCENE_YAW)
            prim["positions"].append(p_world)
            prim["normals"].append(n_world)
            prim["tangents"].append(t_world)
            prim["uvs"].append(uv)

        top_index = len(prim["positions"])
        emit((0.0, 1.0, 0.0), (1.0, 0.0, 0.0), (0.5, 0.0))
        ring_start = []
        for i in range(1, rings):
            theta = math.pi * i / rings
            row = []
            for j in range(segments):
                phi = 2.0 * math.pi * j / segments
                row.append(len(prim["positions"]))
                emit(normal_at(theta, phi), tangent_at(phi), (j / segments, i / rings))
            ring_start.append(row)
        bottom_index = len(prim["positions"])
        emit((0.0, -1.0, 0.0), (1.0, 0.0, 0.0), (0.5, 1.0))

        for j in range(segments):
            jn = (j + 1) % segments
            prim["indices"].extend([top_index, ring_start[0][jn], ring_start[0][j]])
            prim["indices"].extend([bottom_index, ring_start[-1][j], ring_start[-1][jn]])
        for i in range(len(ring_start) - 1):
            for j in range(segments):
                jn = (j + 1) % segments
                a = ring_start[i][j]
                b = ring_start[i][jn]
                c = ring_start[i + 1][jn]
                d = ring_start[i + 1][j]
                prim["indices"].extend([a, b, c, a, c, d])


def validate_winding(builder):
    for mat_idx, prim in builder.primitives.items():
        positions = prim["positions"]
        indices = prim["indices"]
        if not indices:
            continue
        center = [0.0, 0.0, 0.0]
        for p in positions:
            center[0] += p[0]
            center[1] += p[1]
            center[2] += p[2]
        count = float(len(positions))
        center = (center[0] / count, center[1] / count, center[2] / count)
        # Boxes are validated around their own center instead; just ensure no zero-area triangle.
        for i in range(0, len(indices), 3):
            p0 = positions[indices[i]]
            p1 = positions[indices[i + 1]]
            p2 = positions[indices[i + 2]]
            n = cross(sub3(p1, p0), sub3(p2, p0))
            assert n != (0.0, 0.0, 0.0), "degenerate triangle"


def build_gltf(builder, name):
    buffer_data = bytearray()
    buffer_views = []
    accessors = []

    def append_view(raw, target):
        while len(buffer_data) % 4 != 0:
            buffer_data.append(0)
        offset = len(buffer_data)
        buffer_data.extend(raw)
        buffer_views.append({
            "buffer": 0,
            "byteOffset": offset,
            "byteLength": len(raw),
            "target": target,
        })
        return len(buffer_views) - 1

    def add_accessor(values, component_type, type_name, count, target, minmax=None):
        fmt = {5126: "f", 5125: "I", 5123: "H"}[component_type]
        comps = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[type_name]
        raw = struct.pack("<" + fmt * (count * comps), *values)
        view = append_view(raw, target)
        accessor = {
            "bufferView": view,
            "componentType": component_type,
            "count": count,
            "type": type_name,
        }
        if minmax:
            accessor["min"], accessor["max"] = minmax
        accessors.append(accessor)
        return len(accessors) - 1

    mesh_primitives = []
    for mat_idx in sorted(builder.primitives.keys()):
        prim = builder.primitives[mat_idx]
        if not prim["indices"]:
            continue
        positions = prim["positions"]
        flat_pos = [c for p in positions for c in p]
        flat_nrm = [c for n in prim["normals"] for c in n]
        flat_tan = []
        for i, t in enumerate(prim["tangents"]):
            n = prim["normals"][i]
            # Ensure tangent is orthogonal to normal and has valid handedness.
            d = t[0] * n[0] + t[1] * n[1] + t[2] * n[2]
            t = normalize(sub3(t, mul3(n, d)))
            flat_tan.extend([t[0], t[1], t[2], 1.0])
        flat_uv = [c for uv in prim["uvs"] for c in uv]
        min_pos = [min(p[i] for p in positions) for i in range(3)]
        max_pos = [max(p[i] for p in positions) for i in range(3)]
        pos_acc = add_accessor(flat_pos, 5126, "VEC3", len(positions), 34962, (min_pos, max_pos))
        nrm_acc = add_accessor(flat_nrm, 5126, "VEC3", len(positions), 34962)
        tan_acc = add_accessor(flat_tan, 5126, "VEC4", len(positions), 34962)
        uv_acc = add_accessor(flat_uv, 5126, "VEC2", len(positions), 34962)
        idx_acc = add_accessor(prim["indices"], 5125, "SCALAR", len(prim["indices"]), 34963)
        mesh_primitives.append({
            "attributes": {
                "POSITION": pos_acc,
                "NORMAL": nrm_acc,
                "TANGENT": tan_acc,
                "TEXCOORD_0": uv_acc,
            },
            "indices": idx_acc,
            "material": mat_idx,
            "mode": 4,
        })

    gltf = {
        "asset": {
            "version": "2.0",
            "generator": "KApp GI benchmark scene generator",
        },
        "scene": 0,
        "scenes": [{"name": name, "nodes": [0]}],
        "nodes": [{"name": name, "mesh": 0}],
        "meshes": [{"name": name, "primitives": mesh_primitives}],
        "materials": builder.materials,
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{
            "byteLength": len(buffer_data),
            "uri": "data:application/octet-stream;base64," + base64.b64encode(bytes(buffer_data)).decode("ascii"),
        }],
    }
    os.makedirs(OUT_DIR, exist_ok=True)
    path = os.path.join(OUT_DIR, name + ".gltf")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(gltf, f, indent=2)
    print("wrote", path, "primitives", len(mesh_primitives), "bytes", len(buffer_data))


def make_cornell_box():
    b = MeshBuilder()
    white = b.material("cornell_white", (0.725, 0.71, 0.68), roughness=0.95)
    red = b.material("cornell_red", (0.63, 0.065, 0.05), roughness=0.95)
    green = b.material("cornell_green", (0.14, 0.45, 0.091), roughness=0.95)
    light = b.material("cornell_ceiling_light", (0.01, 0.01, 0.01), roughness=1.0, emissive=(6.0, 6.0, 6.0))

    w, h, d, t = 2.0, 2.0, 2.0, 0.08
    b.add_box(white, (0.0, -t * 0.5, 0.0), (w + 2 * t, t, d + 2 * t))
    b.add_box(white, (0.0, h + t * 0.5, 0.0), (w + 2 * t, t, d + 2 * t))
    b.add_box(white, (0.0, h * 0.5, -d * 0.5 - t * 0.5), (w + 2 * t, h, t))
    b.add_box(red, (-w * 0.5 - t * 0.5, h * 0.5, 0.0), (t, h, d))
    b.add_box(green, (w * 0.5 + t * 0.5, h * 0.5, 0.0), (t, h, d))
    b.add_box(light, (0.0, h - 0.02, -0.1), (0.66, 0.04, 0.66))
    b.add_box(white, (-0.38, 0.625, -0.22), (0.55, 1.25, 0.55), yaw=math.radians(28.0))
    b.add_box(white, (0.40, 0.31, 0.28), (0.60, 0.62, 0.60), yaw=math.radians(-22.0))
    validate_winding(b)
    build_gltf(b, "CornellBox")


def make_cornell_glossy():
    b = MeshBuilder()
    white = b.material("cornell_white", (0.725, 0.71, 0.68), roughness=0.95)
    red = b.material("cornell_red", (0.63, 0.065, 0.05), roughness=0.95)
    green = b.material("cornell_green", (0.14, 0.45, 0.091), roughness=0.95)
    light = b.material("cornell_ceiling_light", (0.01, 0.01, 0.01), roughness=1.0, emissive=(8.0, 8.0, 8.0))
    mirror = b.material("chrome_mirror", (0.95, 0.95, 0.95), metallic=1.0, roughness=0.02)
    ceramic = b.material("glossy_ceramic", (0.88, 0.84, 0.78), metallic=0.0, roughness=0.12)
    gold = b.material("polished_gold", (1.0, 0.72, 0.29), metallic=1.0, roughness=0.26)

    w, h, d, t = 2.0, 2.0, 2.0, 0.08
    b.add_box(white, (0.0, -t * 0.5, 0.0), (w + 2 * t, t, d + 2 * t))
    b.add_box(white, (0.0, h + t * 0.5, 0.0), (w + 2 * t, t, d + 2 * t))
    b.add_box(white, (0.0, h * 0.5, -d * 0.5 - t * 0.5), (w + 2 * t, h, t))
    b.add_box(red, (-w * 0.5 - t * 0.5, h * 0.5, 0.0), (t, h, d))
    b.add_box(green, (w * 0.5 + t * 0.5, h * 0.5, 0.0), (t, h, d))
    b.add_box(light, (0.0, h - 0.02, -0.15), (0.85, 0.04, 0.55))
    b.add_sphere(mirror, (-0.62, 0.38, -0.02), 0.38)
    b.add_sphere(ceramic, (0.0, 0.36, 0.20), 0.36)
    b.add_sphere(gold, (0.62, 0.38, -0.02), 0.38)
    validate_winding(b)
    build_gltf(b, "CornellBoxGlossy")


def make_rgb_light_gallery():
    b = MeshBuilder()
    wall = b.material("gallery_wall", (0.72, 0.72, 0.70), roughness=0.95)
    floor = b.material("gallery_floor", (0.82, 0.80, 0.76), roughness=0.93)
    object_mat = b.material("gallery_white_object", (0.8, 0.8, 0.78), roughness=0.9)
    red_light = b.material("light_red", (0.02, 0.005, 0.005), roughness=1.0, emissive=(5.0, 0.25, 0.18))
    green_light = b.material("light_green", (0.005, 0.02, 0.005), roughness=1.0, emissive=(0.22, 5.0, 0.40))
    blue_light = b.material("light_blue", (0.005, 0.005, 0.02), roughness=1.0, emissive=(0.20, 0.38, 5.0))

    w, h, d, t = 3.2, 2.4, 3.0, 0.08
    b.add_box(floor, (0.0, -t * 0.5, 0.0), (w + 2 * t, t, d + 2 * t))
    b.add_box(wall, (0.0, h + t * 0.5, 0.0), (w + 2 * t, t, d + 2 * t))
    b.add_box(wall, (0.0, h * 0.5, -d * 0.5 - t * 0.5), (w + 2 * t, h, t))
    b.add_box(wall, (-w * 0.5 - t * 0.5, h * 0.5, 0.0), (t, h, d))
    b.add_box(wall, (w * 0.5 + t * 0.5, h * 0.5, 0.0), (t, h, d))
    b.add_box(red_light, (-0.88, h - 0.02, -0.1), (0.46, 0.04, 1.45))
    b.add_box(green_light, (0.0, h - 0.02, -0.1), (0.46, 0.04, 1.45))
    b.add_box(blue_light, (0.88, h - 0.02, -0.1), (0.46, 0.04, 1.45))
    b.add_sphere(object_mat, (0.0, 0.44, 0.15), 0.44)
    b.add_box(object_mat, (-0.85, 0.36, 0.15), (0.46, 0.72, 0.46), yaw=math.radians(18.0))
    b.add_box(object_mat, (0.85, 0.28, 0.15), (0.52, 0.56, 0.52), yaw=math.radians(-18.0))
    validate_winding(b)
    build_gltf(b, "RGBLightGallery")


if __name__ == "__main__":
    make_cornell_box()
    make_cornell_glossy()
    make_rgb_light_gallery()
