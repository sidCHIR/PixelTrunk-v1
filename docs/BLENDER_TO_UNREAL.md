# Blender files in Unreal Engine (PixelTrunk Pro)

Unreal Engine can't open `.blend` files. PixelTrunk converts them to FBX that Unreal imports correctly the first
time: right size, correct shading, collision, rigs, animations and textures. It does this with **your own Blender**,
in the background, so modifiers, materials and rigs come out exactly as Blender sees them.

## What you need

- **Blender 2.80 or newer** (free, [blender.org](https://www.blender.org/download/)). PixelTrunk finds it in the usual
  places: Program Files, Steam, the PATH, and on Linux also `/usr/bin`, Snap, Flatpak, `/opt` and your home folder.
  If yours is somewhere else, click **Locate…** once; PixelTrunk remembers it.
- PixelTrunk Pro.

## Three ways to convert

1. **Right-click** one or more `.blend` files → **Convert for Unreal Engine…**
2. **Send to Engine** with an Unreal project linked: `.blend` files in the selection are converted on the way in, and
   everything else is copied as usual. Dropping `.blend` files onto an Unreal project under *Engines* in the sidebar,
   or sending them from the mini browser, does the same.
3. **Command bar** (Ctrl+/) → *Convert .blend for Unreal…*

You choose where the FBX files go:

| Destination | What happens |
|---|---|
| **Into *your game* (Unreal) › Content/PixelTrunk** | Sent into the linked Unreal project, keeping your folder structure. Unreal shows its import window while the editor is open. Your rename rule and "if the file exists" setting for that project apply. |
| **Workspace › Unreal exports** | Kept in the PixelTrunk project, ready to drag into Unreal's Content Browser. |
| **Choose a folder…** | Anywhere you like. |

## What "Unreal-ready" means

Always applied:

- **Size.** Blender works in metres and Unreal in centimetres. A 1 m cube arrives as 100 units **with a scale of 1**
  (not 0.01, not 100). Scenes with a different unit scale or imperial units are converted too.
- **Smoothing groups** are written per face, so Unreal doesn't warn "No smoothing group information was found".
- **Collision.** Objects named `UCX_Crate`, `UCX_Crate_01` (also `UBX_`, `USP_`, `UCP_`) are exported with the mesh
  `Crate`, and Unreal uses them as its collision.
- **Rigs.** No leaf bones, Y-forward bones, deform bones only, and no extra root bone (the armature is exported
  under the name Unreal expects).
- Your `.blend` file is never changed or saved.

Options (remembered for next time):

| Option | Default | Notes |
|---|---|---|
| One mesh per object | on | Each object (with its children) becomes its own asset, pivot at the object's origin, so kit pieces snap together. Off: the whole file is one FBX, positions kept. Meshes deformed by an armature stay with their rig. |
| Unreal names | on | `SM_Crate` for static meshes, `SK_Hero` for skeletal meshes; spaces and dots become underscores. |
| Apply modifiers | on | Mirror, bevel, subdivision, arrays … are baked into the mesh. |
| Triangulate like Blender | on | Unreal gets exactly the shading you see in Blender, and tangents are exported. |
| Animations | on | For rigs, every action becomes its own animation in Unreal. |
| Embed textures | on | Image textures are packed into the FBX; Unreal creates the textures and materials on import. |

Objects hidden from rendering (the camera icon in Blender's outliner) are left out; cameras and lights are never
exported.

## The report

After converting, PixelTrunk lists every FBX (static or skeletal, triangle count, animations, collision) and anything
worth checking:

- **No UV map**: textures and lightmaps can't work. Unwrap the mesh in Blender.
- **Negative scale**: the object is mirrored; apply the scale in Blender (Ctrl+A → Scale) or faces may look inside-out.
- **Not a Principled BSDF**: complex node materials can't be translated; Unreal gets a basic material to rebuild.
- **Missing texture**: an image the material uses isn't next to the `.blend` anymore.
- **Very high triangle count**: consider enabling Nanite for that mesh in Unreal.

## In Unreal

- The defaults of Unreal's FBX import window are right. Keep **Convert Scene** on.
- For a **rig**, leave *Skeleton* empty to create a new one, or pick the skeleton the character should share.
- If Unreal doesn't notice new files, check *Editor Preferences › Loading & Saving › Auto Reimport*, or use
  *Import* in the Content Browser.

## Safety and privacy

Blender runs on your computer with no window, **factory settings (no add-ons)** and **auto-run Python scripts
disabled**, so scripts packed inside a downloaded `.blend` never run. Nothing is uploaded anywhere.

## If something goes wrong

- *Blender isn't installed / that program didn't answer like Blender*: install Blender or click **Locate…** and
  pick `blender.exe` (Windows) or the `blender` program (Linux).
- *Blender crashed / didn't finish*: open the file in Blender once to check it loads. Files from a much newer Blender
  need that newer Blender. **Copy details** in the report copies Blender's last messages for a bug report.
- Each file can take a few seconds (Blender starts once per file); large scenes can take longer. **Cancel** stops
  Blender right away; files already converted are kept.
