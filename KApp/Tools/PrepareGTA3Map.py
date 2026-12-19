"""Prepare the community GTA III map GLB for KApp (Python 3 + NumPy).

Usage: python PrepareGTA3Map.py path/to/LCG3.zip
The source archive is available from the author; see the map's README.md.
"""

import argparse
from io import BytesIO
import hashlib
import json
from pathlib import Path
import struct
import zipfile

import numpy as np
from PIL import Image


_MASK_ALPHA_EDGE_LIMIT = 8
_MASK_ALPHA_OPAQUE_LIMIT = 248
_MASK_ALPHA_INTERMEDIATE_FRACTION = 0.20


def read_glb(path):
    if zipfile.is_zipfile(str(path)):
        with zipfile.ZipFile(str(path)) as archive:
            models = [n for n in archive.namelist() if n.lower().endswith(".glb")]
            if len(models) != 1:
                raise ValueError("Expected exactly one GLB in the archive")
            data = archive.read(models[0])
    else:
        data = path.read_bytes()
    if len(data) < 20 or struct.unpack_from("<4sII", data) != (b"glTF", 2, len(data)):
        raise ValueError("Invalid GLB 2.0 header")
    chunks = {}
    offset = 12
    while offset < len(data):
        length, kind = struct.unpack_from("<I4s", data, offset)
        offset += 8
        if length % 4 or offset + length > len(data) or kind in chunks:
            raise ValueError("Invalid or duplicate GLB chunk")
        chunks[kind] = data[offset:offset + length]
        offset += length
    model = json.loads(chunks[b"JSON"].decode("utf-8"))
    if len(model["buffers"]) != 1 or "uri" in model["buffers"][0]:
        raise ValueError("Expected one embedded buffer")
    return model, chunks[b"BIN\x00"][:model["buffers"][0]["byteLength"]], data


def accessor(model, binary, index):
    entry = model["accessors"][index]
    if entry.get("sparse") or entry.get("normalized"):
        raise ValueError("Sparse and normalized accessors are not supported")
    view = model["bufferViews"][entry["bufferView"]]
    if view["buffer"] != 0:
        raise ValueError("Unexpected buffer index")
    dtype = np.dtype({5121: "u1", 5123: "<u2", 5125: "<u4", 5126: "<f4"}[entry["componentType"]])
    width = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[entry["type"]]
    stride = view.get("byteStride", width * dtype.itemsize)
    offset = view.get("byteOffset", 0) + entry.get("byteOffset", 0)
    result = np.ndarray((entry["count"], width), dtype, binary, offset,
                        (stride, dtype.itemsize))
    if not np.isfinite(result).all():
        raise ValueError("Source contains nonfinite vertex data")
    return result


def make_tangents(positions, normals, uvs, indices):
    positions = positions.astype(np.float64)
    normals = normals.astype(np.float64)
    uvs = uvs.astype(np.float64)
    normal_lengths = np.linalg.norm(normals, axis=1)
    if np.any(normal_lengths < 1e-12):
        raise ValueError("Source contains zero normals")
    normals /= normal_lengths[:, None]
    triangles = indices.reshape(-1, 3)
    if triangles.max() >= len(positions):
        raise ValueError("Index exceeds vertex count")
    corners = positions[triangles]
    coordinates = uvs[triangles]
    e1, e2 = corners[:, 1] - corners[:, 0], corners[:, 2] - corners[:, 0]
    uv1, uv2 = coordinates[:, 1] - coordinates[:, 0], coordinates[:, 2] - coordinates[:, 0]
    determinant = uv1[:, 0] * uv2[:, 1] - uv1[:, 1] * uv2[:, 0]
    area = np.linalg.norm(np.cross(e1, e2), axis=1)
    valid = (np.abs(determinant) > 1e-12) & (area > 1e-12)
    factor = np.zeros(len(triangles))
    factor[valid] = area[valid] / determinant[valid]
    face_tangent = (e1 * uv2[:, 1, None] - e2 * uv1[:, 1, None]) * factor[:, None]
    face_bitangent = (e2 * uv1[:, 0, None] - e1 * uv2[:, 0, None]) * factor[:, None]
    tangent = np.zeros_like(positions)
    bitangent = np.zeros_like(positions)
    for corner in range(3):
        np.add.at(tangent, triangles[:, corner], face_tangent)
        np.add.at(bitangent, triangles[:, corner], face_bitangent)
    tangent -= normals * np.sum(normals * tangent, axis=1)[:, None]
    lengths = np.linalg.norm(tangent, axis=1)
    fallback = lengths < 1e-12
    # Degenerate UVs and unused vertices still need a finite, orthogonal basis.
    axes = np.eye(3)[np.argmin(np.abs(normals[fallback]), axis=1)]
    tangent[fallback] = np.cross(axes, normals[fallback])
    tangent /= np.linalg.norm(tangent, axis=1)[:, None]
    handedness = np.where(np.sum(np.cross(normals, tangent) * bitangent, axis=1) < 0, -1, 1)
    result = np.column_stack((tangent, handedness)).astype("<f4")
    if not np.isfinite(result).all():
        raise ValueError("Tangent generation produced nonfinite data")
    return result


def _base_color_image_index(model, material):
    pbr = material.get("pbrMetallicRoughness", {})
    base_color = pbr.get("baseColorTexture")
    if not base_color:
        return None
    texture_index = base_color["index"]
    texture = model["textures"][texture_index]
    image_index = texture.get("source")
    if image_index is None:
        image_index = texture.get("extensions", {}).get("KHR_texture_basisu", {}).get("source")
    return image_index


def _has_cutout_alpha(model, binary, image_index, cache):
    if image_index is None:
        return False, False
    if image_index in cache:
        return cache[image_index]

    image = model["images"][image_index]
    if "bufferView" not in image:
        cache[image_index] = (False, False)
        return cache[image_index]
    view = model["bufferViews"][image["bufferView"]]
    if view["buffer"] != 0:
        raise ValueError("Unexpected image buffer index")
    start = view.get("byteOffset", 0)
    encoded = binary[start:start + view["byteLength"]]
    with Image.open(BytesIO(encoded)) as decoded:
        alpha = np.asarray(decoded.convert("RGBA").getchannel("A"))

    histogram = np.bincount(alpha.reshape(-1), minlength=256)
    total = int(alpha.size)
    if int(histogram[:255].sum()) == 0:
        result = (False, False)
    else:
        transparent = int(histogram[:_MASK_ALPHA_EDGE_LIMIT].sum())
        opaque = int(histogram[_MASK_ALPHA_OPAQUE_LIMIT:].sum())
        intermediate = int(histogram[_MASK_ALPHA_EDGE_LIMIT:_MASK_ALPHA_OPAQUE_LIMIT].sum())
        # Narrow antialiased edges can occupy a noticeable fraction of small foliage maps.
        cutout = (transparent > 0 and opaque > 0 and
                  intermediate <= total * _MASK_ALPHA_INTERMEDIATE_FRACTION)
        result = (True, cutout)
    cache[image_index] = result
    return result


def infer_missing_alpha_modes(model, binary):
    """Restore alpha modes omitted by the GTA III community export."""
    inferred = {"MASK": 0, "BLEND": 0}
    image_cache = {}
    for material in model.get("materials", []):
        if "alphaMode" in material:
            continue

        pbr = material.get("pbrMetallicRoughness", {})
        factor = pbr.get("baseColorFactor", [1.0, 1.0, 1.0, 1.0])
        if len(factor) >= 4 and factor[3] < 1.0:
            mode = "BLEND"
        else:
            image_index = _base_color_image_index(model, material)
            has_alpha, is_cutout = _has_cutout_alpha(model, binary, image_index, image_cache)
            if not has_alpha:
                continue
            mode = "MASK" if is_cutout else "BLEND"

        material["alphaMode"] = mode
        if mode == "MASK":
            material.setdefault("alphaCutoff", 0.5)
        inferred[mode] += 1
    return inferred


def prepare(source, destination):
    if source.resolve() == destination.resolve():
        raise ValueError("Keep the source file separate from the output")
    model, binary, original = read_glb(source)
    inferred_alpha_modes = infer_missing_alpha_modes(model, binary)
    output = bytearray(binary)
    primitives = [p for mesh in model["meshes"] for p in mesh["primitives"]]
    for primitive in primitives:
        if primitive.get("mode", 4) != 4:
            raise ValueError("Expected triangle primitives")
        attributes = primitive["attributes"]
        if "TANGENT" in attributes:
            continue
        tangents = make_tangents(
            accessor(model, binary, attributes["POSITION"]),
            accessor(model, binary, attributes["NORMAL"]),
            accessor(model, binary, attributes["TEXCOORD_0"]),
            accessor(model, binary, primitive["indices"]))
        output.extend(b"\x00" * (-len(output) % 4))
        view = {"buffer": 0, "byteOffset": len(output),
                "byteLength": tangents.nbytes, "target": 34962}
        output.extend(tangents.tobytes())
        attributes["TANGENT"] = len(model["accessors"])
        model["accessors"].append({"bufferView": len(model["bufferViews"]),
                                   "componentType": 5126, "count": len(tangents), "type": "VEC4"})
        model["bufferViews"].append(view)
    model["buffers"][0]["byteLength"] = len(output)
    model["asset"]["copyright"] = "Community conversion by Father Of The Poor; original GTA III assets by Rockstar Games / DMA Design. See README.md."
    encoded = json.dumps(model, ensure_ascii=True, separators=(",", ":")).encode("utf-8")
    encoded += b" " * (-len(encoded) % 4)
    output.extend(b"\x00" * (-len(output) % 4))
    result = (struct.pack("<4sII", b"glTF", 2, 28 + len(encoded) + len(output))
              + struct.pack("<I4s", len(encoded), b"JSON") + encoded
              + struct.pack("<I4s", len(output), b"BIN\x00") + output)
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(result)
    print("Prepared {} ({} bytes, {} primitives)".format(destination, len(result), len(primitives)))
    print("Inferred alpha modes: MASK {}, BLEND {}".format(
        inferred_alpha_modes["MASK"], inferred_alpha_modes["BLEND"]))
    print("Source GLB SHA256:", hashlib.sha256(original).hexdigest())
    print("Output GLB SHA256:", hashlib.sha256(result).hexdigest())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Author's LCG3.zip or its extracted GLB")
    parser.add_argument("--output", type=Path, default=Path(__file__).resolve().parents[2]
                        / "Product/Models/scenes/GTA3/LibertyCity.glb")
    args = parser.parse_args()
    prepare(args.source, args.output)
