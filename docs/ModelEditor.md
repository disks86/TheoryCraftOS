# 3D Editor

3D Editor is the kernel-mode application for making simple 3D models in the manner of Blender: primitives are added to a
scene, picked in a shaded view, moved, rotated and scaled, and the result is saved as a 3D Editor project (`.tc3d`) or
as one of the open model formats: Wavefront OBJ (`.obj`), STL (`.stl`), PLY (`.ply`), glTF 2.0 (`.gltf`, `.glb`),
COLLADA (`.dae`), X3D (`.x3d`) or 3MF (`.3mf`). It is in the Start menu, opens all these files from the file explorer, and
saves models wherever the user saves them (by default in `/Desktop/Documents`).

## Folders

| Path | What is there |
| --- | --- |
| `src/Model3D/Mesh.hpp` | `Vec3`, `Face`, `Mesh`, the primitive shapes and their builders |
| `src/Model3D/Scene.hpp` | `Object3D` (mesh, name, position, rotation, scale, colour), `Scene`: objects, selection, undo and redo, file formats |
| `src/Model3D/Formats.cpp` | Chooses the format from the file extension and dispatches reading and writing |
| `src/Model3D/Stl.cpp`, `Ply.cpp`, `Gltf.cpp`, `Collada.cpp`, `X3d.cpp`, `ThreeMf.cpp` | The STL, PLY, glTF 2.0/GLB, COLLADA, X3D and 3MF readers and writers |
| `src/Gui/Controls/Viewport3D.hpp` | The 3D view: software renderer with z-buffer, camera, picking and the four drag tools |
| `src/Desktop/ModelEditor.hpp` | The application window: menus, tool strip, object list and selection panel, view, status bar and files |
| `tests/Model3DTest.cpp` | Host test of the primitives, transforms, scene edits, undo, file round trips and damaged files |
| `tests/GuiViewsTest.cpp` (`test_model_editor`) | Host test of the application |

The model does not depend on the GUI; the viewport depends only on the model.

## The model

A mesh is a list of vertices and a list of faces (triangles and quads, counter-clockwise seen from outside). The built-in
primitives are the plane, cube, UV sphere, cylinder, cone and torus; each is centered at its origin (the plane lies in
z = 0, the cylinder and cone are 2 units tall along z, the sphere and cylinder have radius 1, the torus major radius 1
with a tube of 0.35). The largest meshes the editor accepts are 200000 vertices and 400000 faces per object.

An object places a mesh in the scene: its position, its rotation around X, then Y, then Z in degrees, its scale and its
colour (`0xAARRGGBB`). `Object3D::to_world()` scales a local point, rotates it and moves it. A scene holds at most 512
objects, each with a name that is unique in the scene (new duplicates get `.001`, `.002` and so on). The selection is
one object or none.

Every change records an undo step first: a serialized snapshot of the whole scene (at most 64 of them, 16 MB in all;
larger snapshots are not kept and the change goes ahead without undo for that step). A drag calls `checkpoint()` when
the pointer first moves, so the whole drag is undone in one step. Deleting, duplicating, adding and resetting the
transform are one step each; undoing and redoing keep the selection that goes with the snapshot.

## Files

A `.tc3d` project is XML: a `<tc3d version="1" selected="...">` root with one `<object>` per object (its name escaped,
its position, rotation, scale, colour and visibility as attributes) holding `<v x= y= z=/>` vertices and
`<f a= b= c= [d=]/>` faces. Floats are written with four decimal places. A `.obj` file is exported with each object's
transform applied to its vertices, one `o` group per object, and read back with global vertex indices (positive and
negative), triangles, quads and larger polygons (fan-triangulated), and `o` groups; vertices, texture and normal indices
after `/` and other OBJ records are ignored. Imported OBJ objects have identity transforms and a colour from the
primitive palette.

The other open formats are read and written as well:

- STL (`.stl`): binary STL is written and both binary and ASCII STL are read; all objects are combined into one mesh in
  world space.
- PLY (`.ply`): ASCII PLY is written; ASCII, binary little-endian and binary big-endian PLY are read, with vertex
  positions, `red`/`green`/`blue` vertex colours and face index lists (polygons with more than four corners are
  fan-triangulated). All objects are combined into one mesh in world space, and a file with no faces is refused.
- glTF 2.0 (`.gltf`, `.glb`): objects keep their names, transforms, meshes and colours (from
  `pbrMetallicRoughness.baseColorFactor`). Read: JSON `.gltf` with embedded `data:` buffers or external buffers (loaded
  beside the model file), `.glb` binary containers, node hierarchies (matrix or translation/rotation/scale), triangle
  primitives (modes 4, 5 and 6), accessors (all component types, normalized integers, byte strides, sparse overrides)
  and materials. Write: `.gltf` with an embedded base64 buffer and `.glb`; quads are triangulated.
- COLLADA 1.4/1.5 (`.dae`): geometries (triangles, polylists, polygons, triangle strips and fans), nested nodes and
  `instance_node`, translate/rotate/scale/matrix transforms, diffuse colours, `Z_UP`/`Y_UP` conversion and units.
- X3D (`.x3d`): `IndexedFaceSet` with `Coordinate`, `Color` and `colorIndex` (per-vertex and per-face, with
  `colorPerVertex`; an object with several colours becomes one object per colour), `Transform`/`Group` nesting,
  `rotation` (axis-angle), `DEF`/`USE`, `Material` diffuse colour, and the primitive nodes Box, Sphere, Cylinder and
  Cone. The writer adds a `Color`/`colorIndex` pair to each `IndexedFaceSet`.
- 3MF (`.3mf`): an Open Packaging ZIP with `3D/3dmodel.model`; meshes, build-item and component transforms, units and
  colours from `colorgroup` (materials extension) and `basematerials` (core). The writer emits a `colorgroup`. Quads
  are triangulated on export.

Formats with proprietary or undocumented specifications (FBX, 3DS, MAX and the like) are not implemented because they
cannot be implemented from a public specification. Textures and animations are not part of the editor's model and are
not imported.

All readers treat the file as untrusted: they check every number (finite, within +-99999, no trailing text), every face
index against the mesh's vertices, every count against the limits, and that the structural document reaches its end;
anything else is refused with a message and the scene stays as it was. Files are at most 64 MB.

## The view

`Viewport3D` renders the scene in software into its own pixel cache (shown with `Painter::image`), with a z-buffer and
flat Lambert shading from an upper front light, two-sided so both sides of a face show. The background, grid, axes
(X red, Y blue, Z yellow) and selected object's edges use the theme's colours; each object uses its own colour with
darker edges. Wireframe mode draws all edges and no faces. The camera orbits around a target with yaw, pitch and
distance; the presets are Perspective (45 degree field of view, 35/25 degrees), Front, Top and Side (orthographic).
Faces and lines are clipped against the near plane before projection. The rendered buffer is capped at 4096 pixels a
side; if an allocation fails the view stays blank.

Picking casts a ray through the pixel (perspective) or along the view direction (orthographic) and returns the nearest
face's object, ignoring hidden objects. With the Select tool a click picks an object or clears the selection. With the
Move, Rotate and Scale tools, dragging with the left button changes the selected object: Move moves it in the plane
facing the camera (the world units per pixel follow the camera distance and field of view), Rotate turns it around Z
with the horizontal drag and around X with the vertical drag (0.5 degrees per pixel), Scale scales it evenly from
`dx - dy` (0.5 percent per pixel, clamped to 5 to 5000 percent). Dragging with the middle button orbits, Shift+middle
pans, the wheel zooms; the arrow keys orbit, Home frames all objects, + and - zoom.

## The application

The window has the menu bar (File: New, Open, Save, Save As, Exit; Edit: Undo, Redo, Duplicate, Delete, Deselect; View:
Perspective, Front, Top, Side, Wireframe, Frame All; Add: Plane, Cube, UV Sphere, Cylinder, Cone, Torus; Object: Reset
Transform; Tools: Select, Move, Rotate, Scale; Help: About 3D Editor), the tool strip at the left mirroring the Tools
menu, the view in the middle, a side panel with the object list (a ListView) and the selected object's position, rotation
and scale, and a status bar with the last command and the selection's vertex and face counts. A new model starts with
one cube, like Blender. The view's context menu offers Wireframe, Duplicate, Delete, Reset Transform, the four view
presets and Frame All; a menu item that cannot work right now is disabled and shows a check mark when it is in effect.

The shortcuts are Ctrl+N, Ctrl+O, Ctrl+S, Ctrl+Shift+S, Ctrl+Z (Ctrl+Shift+Z is Redo too), Ctrl+Y, Ctrl+D, Del, Esc and
Home; G, R and S pick Move, Rotate and Scale while the view has the focus. The title is "Model name - 3D Editor"; New,
Open, a file dropped on the window and closing ask Save / Don't Save / Cancel first when the model has unsaved changes.
Open and Save As use the shared FileDialog with filters for 3D models, `.tc3d`, `.obj`, `.stl`, `.ply`, `.gltf`/`.glb`,
`.dae`, `.x3d` and `.3mf`; Save writes to the file the model came from, or asks like Save As when there is none. A name
without an extension is saved as `.tc3d`. Warnings,
information and errors go to the shared NoticeDialog.
