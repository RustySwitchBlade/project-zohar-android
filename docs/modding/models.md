# Models

Every 3D model of all three games is extracted as a glTF 2.0 file, the common format that Blender and most 3D programs open: the characters, the places, the objects and the models used in effects. You can reshape a model, move its vertices, add or delete triangles and repaint its vertex colours. Skinned models include their real hierarchical skeleton and, where paired motion packs exist, their animations so you can pose the character and test skin weights in Blender; on import, the skeleton and the animations stay the game's.

[← Back to Modding](README.md)

## Where a model goes

A model lives in `models/`, in the folder of the game path of its file, as `model.gltf` with its data file `model.bin`:

```text
models/data/char/pc/kosmos.lex/model.gltf      KOS-MOS's model
models/data/char/pc/kosmos.lex/model.bin
```

A model that sits inside a larger file, such as an effect file, is named by where it starts in that file: `model@64.gltf` starts 64 bytes after the start of the file. Keep the name the extraction gave.

The model shows its textures from the extracted pictures in `textures/`, so extract its texture file together with it to see them in your 3D program:

```text
zmod extract --game x1 my-tree data/char/pc/kosmos.lex data/char/pc/kosmos.xtx
```

A picture you repaint in `textures/` then shows on the model too. The pictures go into a mod as PNG files ([Pictures](pictures.md)), never inside the model.

## How a model is organised

A model is made of numbered parts called blocks. Each block is one object in the 3D program, and its name starts with its number: `000 kosmos_kubi`, `001 kosmos_body` and so on. The file also keeps each number in the object's custom properties, under `zohar_block`. The game finds a block by that property, or by the number its name starts with when the property is missing. The joints of the skeleton are named by their number too (`part 00`, `part 01` and so on), and the materials are `material 00`, `material 01` and so on.

## What you can change

| Change | Allowed |
| --- | --- |
| Move, add and delete vertices and triangles of a block | Yes |
| Texture coordinates (UVs), normals, vertex colours | Yes |
| Move, turn or scale the object of a block that is not bound to the skeleton (in Blender, one without vertex groups) | Yes, its vertices move with it |
| Weights of a vertex, among the joints its block already uses | Yes |
| Give triangles another material of the same model | Yes |
| The colour values of a material: `color`, `specular`, `specular_exponent`, `alpha_scale` | Yes, in the material's custom properties |
| Delete a block's object | The block is drawn empty |
| Add a new object, a block the model does not have | No: the game addresses the blocks by their numbers |
| Add, rename or reorder joints | No: the game's animations drive the joints by their place |
| Add a material, or change any other value of a material | No |
| Animations, poses | Ignored on import: exported read-only for previewing and testing skin weights in Blender; the game uses its own animation data |

A vertex colour of 0.5 (128 of 255) is full brightness on the console, the PlayStation 2. Higher values brighten the texture, lower ones darken it.

## Saving

Save the model into the same folder under the same name, either as `model.gltf` with its `model.bin`, or as one binary file `model.glb`. When you switch to `.glb`, delete `model.gltf` and `model.bin`, because a folder may hold only one of the two forms.

Then run `zmod diff` and `zmod check` as for any change ([Making your first mod](first-mod.md)). `check` builds the model as the game will and names anything it refuses. For example, a vertex of a block may only be weighted to the joints that block already uses, and `check` lists those joints when a vertex breaks the rule.

## Notes for Blender

- Open the model with File > Import > glTF 2.0 and choose `model.gltf`.
- New geometry has to belong to an existing block: model it inside that object, or join it into the object.
- Keep the names of the objects and of the materials, and their custom properties.
- Leave the armature (the skeleton) as it is.
- Export with File > Export > glTF 2.0 into the same folder, as glTF Separate (`model.gltf` with `model.bin`) or glTF Binary (`model.glb`). Tick Custom Properties under Include, so that the block numbers and the material values are written with the model.
- If the exporter writes picture files beside the model, delete them. Pictures belong in `textures/`, and `zmod check` reports a picture below `models/` as an error.

## More detail

[Models as glTF](../base/model-forms.md) describes every part of the file, what the import keeps and how the game finds an edited model.
