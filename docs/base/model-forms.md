# Models as glTF

> A step-by-step guide to editing models, in plain words and without the internals, is [Modding: models](../modding/models.md).

The editable form of a model of all three games is a glTF 2.0 file: the model as the game draws it, with its hierarchical skeleton, its paired animations (when available), its materials and the pictures of its textures, in a format that 3D programs open (Blender, Maya, 3ds Max and the glTF viewers). A modder extracts a model, changes it in such a program and puts the file in a mod at the same place; when the mods are mounted, the generated layer builds the model's twin from the file and the game draws it. An extracted model that nobody changed gives back the twin it came from, byte for byte.

The shared part is `engine/include/engine/zgc_model_gltf.h` (`engine/convert/zgc_model_gltf.cpp`), with the small JSON reader and writer of `engine/include/engine/zgc_json.h` and the shared Episode II/III hierarchy and XAC animation solver of `engine/include/engine/zgc_xhr.h` (`engine/convert/zgc_xhr.cpp`). Each game describes its models to it in its converter library: `games/x1/convert/x1_model_forms.cpp` (with `games/x1/convert/x1_motion.cpp` for `.jnt`/`.fpk`, [Episode I](../x1/conversion.md#models-as-gltf)), `games/x2/convert/x2_model_forms.cpp` ([Episode II](../x2/conversion.md#models-as-gltf)) and `games/x3/convert/x3_model_forms.cpp`, called by the games' `export_forms` and `import_forms` hooks ([the game module interface](game-module.md#the-modding-hooks), [mods](mods.md)).

[← Back to the index](README.md)

## The files

The model of a path is written into the folder `models/` of an extracted tree or a mod, below the path ([the layout of a mod](mods.md#the-layout-of-a-mod)); the pictures of its texture set are below `textures/`:

```text
models/data/char/pc/kosmos.lex/model.gltf       the model as glTF: the text
models/data/char/pc/kosmos.lex/model.bin        its buffer: vertices, triangles and matrices
textures/data/char/pc/kosmos.xtx/03.png         a picture the model's materials name
```

The keys of these files are `data\char\pc\kosmos.lex.edit\model.gltf` and `data\char\pc\kosmos.lex.edit\model.bin`.

The export writes a `.gltf` text with a separate `.bin` buffer, so that the text, which holds the materials' values, can also be read and changed in a text editor. The import also reads a `.glb` file (`model.glb`), the binary form many programs save by default, and a `.gltf` whose buffer is a `data:` URI. A path holds one model file of the two forms; both at once are refused.

A model that does not start the path's bytes is named by its place in them, in bytes: `model@<offset>.gltf` and `model@<offset>.bin`. Episode I's model chunks of effect files (`models/data/simajiri/esd/eve184.esd#3/model@64.gltf`, the model behind the chunk's header) and Episode II's second models of a file and models inside container files have such names.

## The layout of the file

| glTF | What it is |
| --- | --- |
| Node 0 | The model, named as the file names it. Its children are the root joints, then the blocks |
| A joint node | A joint of the game's skeleton, in the game's order, with a name of the game's numbering ("part 03", "joint 12"), placed at its real rest pose (inverted from the model's inverse bind matrix for skinned joints) and parented into its real bone hierarchy (`children`) reconstructed from the paired `.jnt` (Episode I) or `.xhr` (Episodes II and III) file, stored as local `translation`/`rotation`/`scale` |
| A block node and its mesh | Block n of the twin, named "NNN name" (`003 jimen_up`), with `extras.zohar_block` = n. A rigid block's node holds the matrix of the joint that places it; a skinned block uses the skin |
| A primitive | The triangles of one material of the block, in the order the block's strips first use the materials. Each strip of the twin gives its triangles with the strip's alternating winding turned, so that a front face is counter-clockwise as glTF has it |
| The skin `skeleton` | Every joint, with explicit `inverseBindMatrices` matching the game's bind matrices (inverted from rest so `world[j] * IBM[j] = I`) |
| `animations[]` | Optional glTF 2.0 animation clips baked at 30 fps from the model's paired motion packs (`.fpk`/FCV2 in Episode I, `.xap`/XAC in Episode II, `.sme` `xap` sections and `.xap`/XAC in Episode III), included read-only so modders can pose and test skin weights in 3D editors |
| A material | Material n of the twin, named "material NN", with the picture of its main window as the base colour texture, its colour as the base colour factor, and every value of the twin's record in `extras.zohar_material` (the texture windows, flags, colours, blend values, scroll and fade). `extras.zohar_reflection_image` names the picture of a second window |
| An image | A relative URI to the picture that the extraction writes for the texture set the model is drawn with (from `models/data/char/pc/kosmos.lex/` the URI `../../../../textures/data/char/pc/kosmos.xtx/03.png`, `#` written `%23`; `zgc::form_picture_uri`), so that a picture edited in a picture editor is the file the 3D program shows |
| `asset.extras.zohar` | The format (1), the game, the path, the offset and the counts of blocks, materials and joints |

The vertex attributes:

| Attribute | Values |
| --- | --- |
| `POSITION` | The twin's positions as stored: a rigid block in the space of its joint, a skinned block in the model's space at rest |
| `TEXCOORD_0` | The texture coordinates mapped into the picture of the material's window (the window's place and size in its texture taken out), so that they fit the PNG |
| `NORMAL` | The vertex normal, made unit length |
| `COLOR_0` | The vertex colour as the console has it, over 255: 128 (0.502) is full intensity, and values up to 255 brighten. Normalized bytes for a block with byte colours, floats for one with float colours |
| `JOINTS_0`, `WEIGHTS_0` | The joints of a skinned vertex as joints of the skin, with their weights. Unsigned bytes, or unsigned shorts for a model of more than 256 joints |
| `_FACE_NORMAL` | The face normal the game keeps per vertex: that of the triangle the vertex closes |
| `_NORMAL_INDEX` | Episode I's map blocks: the index into the table of 114 unit vectors that the point lights read |

Animations are exported read-only whenever the model has a paired skeleton hierarchy and motion pack (`.jnt` + `.fpk` in Episode I; `.xhr` + `.xap` in Episode II; embedded or loose `.xhr` + `.sme`/`.xap` in Episode III), evaluated with each game's own solver (including Episode I's analytical IK chains and Episode II/III's joint orient and parent-scale compensation). The import ignores `animations[]` and joint rest transforms: the games still drive the joints at runtime from their own motion files.

## The import

The import starts from the twin the game draws for the path (the render pack's, or that of the layer below when another mod changed it) and builds the new twin block by block:

- A block whose primitives, attributes and placement are exactly what the export writes for it stays the twin's block, its strips and values untouched. An unedited file therefore gives the twin back byte for byte, and the import writes nothing.
- Any other block is built from the file. Its triangles become strips again, a triangle joining the strip before it when it shares the strip's last edge in the strip's winding, at most 60 vertices to a strip, as the vertex programs' input buffers held. Each vertex takes its position, the texture coordinates mapped back into the window's texture, its normal (the face's when the file has none), its colour (128, 128, 128, 128 when the file has none), its normal index (none when the file has none), its face normal computed from its triangle with the sign of the block's stored ones, and up to the block's number of joints (one, two or four) by weight, the weights scaled to a sum of 1.
- A rigid block's object moved, turned or scaled in the 3D program moves its vertices: they are taken into the joint's space through the node's matrix. A skinned block's node matrix is ignored, as glTF says.
- A block that the file does not have is left without triangles, with a note.
- The bounds the twin keeps for a block and for the model grow to hold the new vertices, where they held the old ones.

The materials take their colour values from the extras: `color`, `specular`, `specular_exponent` and `alpha_scale`. Every other value must stay as exported.

The model file itself stays the game's, because the game code reads it: its header, its block or part records, its joint tables and its matrices. Only the bounds the game reads change: when an edited block's vertices leave the box or the sphere that held them, the file is written again with the bounds grown (Episode I: the box and sphere of each block, its entry of the block sphere table and the header's box and sphere; Episode II: the bounds of each part that draws the mesh, the mesh's sphere and the header's box and sphere), so that the game does not leave out a block that is on the screen. The rewritten file counts as the mod's file of the path, and its twin is the imported one.

## Edits the import takes and refuses

| Change | Taken |
| --- | --- |
| Move, add and delete vertices and triangles of a block | Yes |
| Texture coordinates, normals, vertex colours | Yes |
| Weights of a skinned vertex, among the joints of the block's list | Yes. A vertex weighted to another joint is refused, with the block's joints in the message: the game gives a block only the matrices of its own list |
| Triangles of a block drawn with another material of the same model | Yes |
| Move, turn or scale a rigid block's object | Yes, the vertices move with it |
| Delete a block's object | The block is drawn without triangles |
| A material's colour values in its extras | Yes |
| The picture of a material | Through its PNG, the file the URI names ([image replacement](texture-replacement.md)) |
| Add a block, or a mesh whose name starts with no block's number | Refused: the game addresses blocks by their index |
| Add, rename or reorder joints, or a skin with other joints | Refused: the game's motion files drive the joints by their place |
| A new material, or other values of a material (texture windows, flags, blend, program values) | Refused: a window names the texture memory of the paired set, and the flags choose the vertex programs |
| Joint transforms, rest pose and animations | Ignored: exported read-only for posing and testing skin weights; the game takes them from its own files |
| A block with shape targets (morph) | Refused when its geometry changed |
| Points and lines | Left out, with a note |

A 3D program may split vertices, merge them or reorder triangles; such a block is built from the file and draws the same triangles. The attributes `_FACE_NORMAL` and `_NORMAL_INDEX` may be dropped by a program; the import then computes or leaves them as above.

## The lookup of an edited twin

The import gives the generated layer the new twin and the entry that leads the game to it ([the generated layer](mods.md#the-generated-layer)). Episode I finds a model's twin by the path entry `twin:<path>` (`twin:effect:<key>#<offset>` for an effect chunk), so the new twin is stored under a key of its own bytes and the entry names it: only that path changes. Episode II finds a model's twin by the content key of the model's bytes, which the import keeps: the new twin replaces the twin of every model of the game with the same bytes.

## How it is checked

`tests/test_model_forms.cpp` runs on the user's converted data of both games:

- Every model of the packs is exported through the game's `export_forms` (model files, members of containers, effect chunks, Episode II's second models and the models inside container files) and imported again: Episode I 3862 models (947 MB of glTF), Episode II 3602 models in 3345 paths (841 MB). Each gives its twin back byte for byte and no entry.
- The same files are imported with every block built from the file (`rebuild_all` of `zgc::read_model_gltf`): every block draws the same triangles with the same material, positions, texture coordinates, unit normals, colours, normal indices and joints with their weights (Episode I 84530 blocks and 9.0 million triangles, Episode II 61371 blocks and 6.5 million triangles). Face normals are computed and not compared; blocks with shape targets are kept.
- An edited model (the largest primitive of a block moved away from its centre, sheared and given one more triangle between three of its vertices) imports to a twin with that triangle and grown bounds, and a mod with its forms gets the twin into the generated layer, where the game's lookup finds it. Episode I edits the ground of the town of `cf2130` (`data\map\MC_KUK13.lex`, block 3), Episode II the face of Chaos (`model\char\pc\chaos01.pxy`) in the first place's cut scene; the mods are left in the test's output folder, and the games started with them draw the change.
