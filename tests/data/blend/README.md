# .blend test fixtures

Made with the official Blender Python module (`pip install bpy`) by `tests/data/blend/make_fixtures.py`:

* `b42_gz.blend` — Blender 4.2 LTS (attribute layers in CustomData), gzip-compressed like Blender 2.x/3.x
  "Compress": Suzanne with a red and a blue material (by face side) and a cube parented to an empty at z = 10.
* `b53z.blend` — the same scene saved by Blender 5.3 with zstd compression (AttributeStorage, large-file header).
* `curve_thumb42_gz.blend` — Blender 4.2, a Bezier circle only (no mesh) plus a hand-made 8×4 "TEST" preview block
  (bottom two rows green, top two red) to check the embedded-thumbnail fallback.
