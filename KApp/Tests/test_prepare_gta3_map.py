"""Regression checks for alpha metadata lost by the GTA3 community export."""

import contextlib
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Tools"))
from PrepareGTA3Map import prepare, read_glb


def fixture(alpha, material_values=None):
    binary = bytearray()
    views, accessors = [], []

    def view(data):
        binary.extend(b"\x00" * (-len(binary) % 4))
        views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data)})
        binary.extend(data)
        return len(views) - 1

    def attribute(values, width, kind):
        buffer_view = view(struct.pack("<{}f".format(len(values)), *values))
        accessors.append({"bufferView": buffer_view, "componentType": 5126,
                          "count": len(values) // width, "type": kind})
        return len(accessors) - 1

    attributes = {
        "POSITION": attribute([-1, -1, 0, 1, -1, 0, 0, 1, 0], 3, "VEC3"),
        "NORMAL": attribute([0, 0, 1] * 3, 3, "VEC3"),
        "TEXCOORD_0": attribute([0, 1, 1, 1, 0.5, 0], 2, "VEC2"),
        "TANGENT": attribute([1, 0, 0, 1] * 3, 4, "VEC4"),
    }
    accessors[0].update(min=[-1, -1, 0], max=[1, 1, 0])
    index_view = view(struct.pack("<3H", 0, 1, 2))
    accessors.append({"bufferView": index_view, "componentType": 5123,
                      "count": 3, "type": "SCALAR"})
    side = int(len(alpha) ** 0.5)
    if side * side != len(alpha):
        raise ValueError("Alpha fixture must contain a square number of pixels")
    image = Image.new("RGBA", (side, side))
    image.putdata([(40, 120, 30, value) for value in alpha])
    png = io.BytesIO()
    image.save(png, format="PNG")
    image_view = view(png.getvalue())
    material = {"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}
    material.update(material_values or {})
    model = {
        "asset": {"version": "2.0"}, "scene": 0,
        "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
        "meshes": [{"primitives": [{"attributes": attributes, "indices": 4, "material": 0}]}],
        "buffers": [{"byteLength": len(binary)}], "bufferViews": views, "accessors": accessors,
        "images": [{"bufferView": image_view, "mimeType": "image/png"}],
        "textures": [{"source": 0}], "materials": [material],
    }
    encoded = json.dumps(model).encode("utf-8")
    encoded += b" " * (-len(encoded) % 4)
    binary.extend(b"\x00" * (-len(binary) % 4))
    return (struct.pack("<4sII", b"glTF", 2, 28 + len(encoded) + len(binary))
            + struct.pack("<I4s", len(encoded), b"JSON") + encoded
            + struct.pack("<I4s", len(binary), b"BIN\x00") + binary)


class PrepareGTA3AlphaTests(unittest.TestCase):
    def converted(self, alpha, material=None):
        with tempfile.TemporaryDirectory(prefix="kapp-map-alpha-") as directory:
            source, output = Path(directory) / "source.glb", Path(directory) / "result.glb"
            source.write_bytes(fixture(alpha, material))
            before, old_binary, _ = read_glb(source)
            with contextlib.redirect_stdout(io.StringIO()):
                prepare(source, output)
            after, new_binary, _ = read_glb(output)
            self.assertEqual(old_binary, new_binary, "Alpha repair must preserve geometry and texture bytes")
            return before["materials"][0], after["materials"][0]

    def test_foliage_with_transparent_holes_enables_alpha_test(self):
        _, material = self.converted([0, 0, 255, 255])
        self.assertEqual(material.get("alphaMode", "OPAQUE"), "MASK")
        self.assertEqual(material["alphaCutoff"], 0.5)

    def test_antialiased_cutout_with_no_exact_255_uses_mask(self):
        _, material = self.converted([0, 2, 248, 254])
        self.assertEqual(material.get("alphaMode", "OPAQUE"), "MASK")

    def test_foliage_cutout_allows_antialiased_edge_pixels(self):
        _, material = self.converted([0] * 10 + [255] * 11 + [32, 128, 200, 240])
        self.assertEqual(material.get("alphaMode", "OPAQUE"), "MASK")

    def test_smooth_transparency_uses_blending(self):
        _, material = self.converted([0, 32, 96, 190])
        self.assertEqual(material.get("alphaMode", "OPAQUE"), "BLEND")

    def test_opaque_textures_remain_opaque(self):
        before, after = self.converted([255, 255, 255, 255])
        self.assertEqual(before, after)

    def test_explicit_material_alpha_modes_and_cutoffs_are_preserved(self):
        for mode in ("OPAQUE", "MASK", "BLEND"):
            with self.subTest(mode=mode):
                before, after = self.converted([0, 0, 255, 255],
                                               {"alphaMode": mode, "alphaCutoff": 0.27})
                self.assertEqual(before, after)

    def test_material_opacity_uses_blending(self):
        _, material = self.converted([255] * 4, {"pbrMetallicRoughness": {
            "baseColorTexture": {"index": 0}, "baseColorFactor": [1, 1, 1, 0.5]}})
        self.assertEqual(material.get("alphaMode", "OPAQUE"), "BLEND")


if __name__ == "__main__":
    unittest.main()
