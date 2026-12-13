"""Import a Studio OBJ in Blender while preserving linear PNG data.

Run in Blender with --python import_studio_obj.py -- path/to/mesh.obj.
The native importer creates the materials and links the textures.
"""

from pathlib import Path
import sys

import bpy


def import_studio_obj(filename):
    mesh = Path(filename).resolve(strict=True)
    textures = (mesh.parent / "textures").resolve()
    mtl = mesh.with_suffix(".mtl")
    # The native OBJ importer reuses existing images. MTL has no portable
    # color-space flag, so load data textures before it assigns sRGB.
    for line in mtl.read_text(encoding="utf-8").splitlines():
        key, _, value = line.partition(" ")
        if key not in {"map_Bump", "map_Pr", "map_Pm"}:
            continue
        path = (mesh.parent / value).resolve(strict=True)
        if not path.is_relative_to(textures):
            raise ValueError(f"Expected an image under {textures}")
        bpy.data.images.load(str(path), check_existing=True).colorspace_settings.name = "Non-Color"

    existing = set(bpy.data.materials)
    result = bpy.ops.wm.obj_import(filepath=str(mesh))
    if "FINISHED" not in result:
        raise RuntimeError(f"Could not import {mesh}")

    # Studio's map_Ks stores sRGB F0. Blender interprets this socket as a
    # multiplier with 0.5 neutral at IOR 1.5 (F0 = 0.04).
    for mat in set(bpy.data.materials) - existing:
        tree = mat.node_tree
        if not tree:
            continue
        for node in list(tree.nodes):
            if node.type != "BSDF_PRINCIPLED":
                continue
            level = node.inputs["Specular IOR Level"]
            if not level.links or level.links[0].from_node.type != "TEX_IMAGE":
                continue
            source = level.links[0].from_socket
            scale = tree.nodes.new("ShaderNodeMath")
            scale.operation = "MULTIPLY"
            scale.inputs[1].default_value = 0.5 / 0.04
            scale.use_clamp = True
            scale.location = (node.location.x - 210, source.node.location.y)
            tree.links.new(source, scale.inputs[0])
            tree.links.new(scale.outputs[0], level)


if __name__ == "__main__":
    import_studio_obj(sys.argv[sys.argv.index("--") + 1])
