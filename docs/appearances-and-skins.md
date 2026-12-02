# Materials, textures, decals and body skins

**Modify → Appearance** (`A`) paints bodies or individual faces. Surface Finish
adds Polished Steel, Brushed Metal, Matte Plastic and Carbon Fiber presets,
roughness and metallic values, image textures, tile size in millimetres, and
texture rotation. Low roughness gives a sharp reflection; high roughness gives
a broad, dull reflection. The viewport uses a studio-light reflection model.

PNG, JPEG and BMP textures loaded in the panel are embedded in the design.
Transparent PNG pixels expose the underlying body color. Texture, finish and
color changes use normal undo/redo. A physical material retains its density
independently of its visual finish. Physical Material includes Carbon Fiber and
Steel, Polished; **Use selected body's finish** copies an Appearance finish into
a new or redefined custom material. This includes its tile image and scale.
Body skins are specific to their geometry and cannot be reusable materials.

## Images as stickers

**Insert → Decal** accepts an image and a face. Use a transparent PNG for a
label, logo or sticker with text. Width controls its physical size and the image
aspect ratio controls its height. X/Y, rotation, opacity and horizontal flip
remain editable from the timeline.

**Wrap Surface** follows the face's surface coordinates. On cylinders, horizontal
distance is arc length, so the label wraps around the motor instead of also
appearing on its opposite side. On general curved faces, the surface's UV chart
is scaled at its center; doubly curved surfaces can stretch a rectangular image.
**Planar Projection** retains the previous tangent-plane projection behavior.
Old saved decals keep that behavior until edited. Decals are clipped by the
trimmed face and the image border, and remain depth-tested against the model.
A decal targets one face; separate faces need separate decals. Later decals
cover earlier ones. Body attachments follow occurrence transforms and visibility.
Linked parts and nested assemblies retain embedded decals when saved, reopened,
and updated. Edit an inherited sticker in its source part, save, then update the
assembly references. Geometry simplification drops inherited face stickers where
it replaces their original faces.

## Export, paint and reimport a whole body

1. Select one body and open Appearance.
2. Choose **Export Skin Template…**. The panel exports a 2048-pixel template;
   Python supports 64–8192 pixels.
3. Open `name.png` in Photoshop or another image editor. Add `name.wire.png`
   above it as a guide layer. The guide shows the triangulation and face numbers.
4. Paint the body. Hide the guide layer before saving the painted PNG, preserving
   the image dimensions and orientation.
5. Choose **Import Painted Skin…**. The matching `name.skin.json` is found beside
   the image; if the image was renamed, choose the original atlas when prompted.

The export also writes `name.obj` with UV coordinates for a 3D painting program.
The PNG origin is top-left; the OBJ uses the usual bottom-left V origin. Every
B-rep face gets its own padded island, preserving its parameter-space aspect
ratio. This works for solids and surface bodies, including trimmed faces and
holes. It is a **UV painting template**, not a sheet-metal manufacturing pattern.
Seams separate faces; spheres, fillets and freeform surfaces can have distortion.
Mesh bodies without B-rep surfaces currently need conversion before skin export.

Import replaces body and face paint in one undoable operation. Both the mapping
and image are embedded; the source image, OBJ and atlas files are not needed to
reopen the design. The atlas has a geometry signature. Import refuses a mismatched
body, and the viewport reports a stale skin after geometry changes instead of
silently painting other faces. Export a new template after such changes. Assembly
occurrence movement preserves the mapping. Templates support up to 4096 faces;
increase the resolution if islands would have fewer than 12 pixels per cell.

## Python and agents

```python
d.appearance("Body1", preset="carbon_fiber")
d.appearance("Shaft", preset="polished_steel")
d.appearance("Housing", "#ffffff", texture="woven.png",
             roughness=0.25, metallic=0.2, texture_scale=(8, 8), rotation=45)
d.appearance(d.faces("Housing").normal("+Z").first,
             "#225599", roughness=0.8, metallic=0)
d.appearance("Housing", None)  # remove its explicit appearance

d.define_material("Carbon laminate", density=1.6, color="#ffffff",
                  texture="woven.png", roughness=0.25, metallic=0.2,
                  texture_scale=8)
d.material("Housing", "Carbon laminate")

d.decal("Motor label", image="label.png",
        face=d.faces("Motor").type("cylinder").first,
        width=35, center=(10, 0), rotation=0, mapping="surface")
d.edit("Motor label", width=40, opacity=0.9, mapping="surface")

files = d.export_skin("Housing", "housing.png", resolution=2048)
# Paint files['image'], using files['wire'] as a separate guide layer.
d.import_skin("Housing", "housing-painted.png", atlas=files["atlas"],
              roughness=0.45, metallic=0)

print(d.appearances)             # body and persistent face overrides
print(d.bodies[0]["surface"])    # effective body finish
print(d.materials)               # includes each material's surface properties
```

API images use PNG or JPEG. Finish values are finite numbers in `[0, 1]`; texture
tile sizes are positive millimetres. Image limits are 8192 pixels per dimension
and 48 MB of encoded file data. Unknown finish properties are refused. The same
native operations validate UI and agent changes.

The native viewport and screenshots show these appearances. STEP/IGES/STL export
does not carry CleanCAD's texture/finish metadata; save a native design or portable
copy to retain it. Neutral-format offline renders retain their existing shading.
Reflection is a studio approximation, without scene ray tracing or a physical
light transport calculation. Roughness/metallic textures and normal maps are not
part of this version.

Skin and decal triangles remain on the GPU across camera and rigid occurrence
movement. Close-up tessellation refreshes UV attachments against the same mesh
as the body. Canvas images continue to use their unlit colors.

Validation entry points: `test_surface_appearance`, `test_materials`,
`test_pictures_parts`, `surface_appearance_ui`, `appearance_ui`,
`appearance_paint_ui`, `picture_ui`, and the native `[appearance]` regression.

See [release validation](validation.md) for the public snapshot test scope and results.
