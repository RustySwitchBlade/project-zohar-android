# Pictures

Almost every picture the games draw can be replaced: the textures of places, characters and objects, the pictures of menus and 2D screens, the battle interface, effects and the font sheets. Each picture is one PNG or DDS file, and a replacement may be larger than the original for more detail.

[← Back to Modding](README.md)

## Where a picture goes

A picture lives in `textures/`, in the folder of the game path of the file it comes from, named by its number in that file:

```text
textures/data/char/pc/kosmos.xtx/03.png        picture 3 of data/char/pc/kosmos.xtx
```

The numbers have at least two digits: `00.png`, `01.png` ... `99.png`, then `100.png` (or `00.dds`, `01.dds` ... when using DDS). A mod holds only the pictures it changes, at the same place as in the extracted folder. If the same mod holds both `NN.dds` and `NN.png`, `.dds` is used; across two mods, the higher-priority mod wins regardless of extension.

### Folder names

Some pictures belong to a part of a file. The end of the folder name then says which part. You never need to build these names yourself: `zmod extract` and the texture dump write them.

| Folder | Pictures of |
| --- | --- |
| `data/char/pc/kosmos.xtx/` | A whole file |
| `data/scene/cf2030.a#8/` | Member 8 of a container, a file made of numbered parts (Episode I's scene archives and battle stages) |
| `data/map/MC_GUN08.lex#set/` | The set of textures kept inside a model file |
| `model/robo/pc_robo/pcr05.txy#0/` | The first set of textures of an Episode II texture file, which can hold several |
| `<file>@<number>/` | Pictures that sit further inside a file, that many bytes from its start (inside some effect files, for example) |

### index.txt

Each folder has an `index.txt` with one line per picture: its name, its size, and where the console (the PlayStation 2) kept it in memory. Only the size matters for a replacement. The file is never copied into a mod and the game does not read it.

## The rules

- **Format.** Either:
  - A **PNG** with 8 bits per channel and four channels: red, green, blue and alpha (RGBA). A PNG saved without an alpha channel, or with 16 bits per channel, is refused. In most editors this means exporting as PNG with transparency kept.
  - A **DDS** (2D texture, legacy or DX10 header) in a supported color format: GPU block-compressed **BC1 (DXT1)**, **BC2 (DXT3)**, **BC3 (DXT5)**, **BC7**, or uncompressed 8-bit **RGBA8**, **BGRA8**, **RGBX8/BGRX8**, **RGB8/BGR8** (`_UNORM` or `_UNORM_SRGB`). BC1/BC2/BC3/BC7 textures whose dimensions are multiples of 4 are uploaded directly to the GPU without CPU decompression, saving VRAM and load time. Pre-authored mipmap chains stored inside the DDS file are used directly when mipmaps are active; single-level DDS files have mipmaps generated automatically when needed. Cubemaps, 3D volumes, texture arrays, premultiplied DXT2/DXT4, floating-point formats and 1/2-channel formats (BC4/BC5/R8/RG8) are refused for colour pictures.
- **Size.** The original size, or that size times a whole number, the same number for width and height, up to 8192 pixels a side. For a 128 x 64 picture: 256 x 128, 384 x 192 and 512 x 256 work. 200 x 100 and 256 x 64 do not.
- **Unchanged pictures.** Saving a PNG again without touching its pixels changes nothing (`zmod diff` compares PNG pixels, not file bytes). Any `.dds` placed in an edited tree is copied into the mod by `zmod diff`.

A refused picture is left out with a warning in the game's log ([The log](troubleshooting.md#the-log)), and the game draws its original picture there. `zmod check` shows the same refusal before you play.

## Larger pictures

A larger picture is drawn in the place of the original. Its extra detail shows only when the game is drawn with more pixels than the console's: choose a higher internal resolution in the Graphics settings of the launcher (the setting `video.resolution`). A picture enlarged by repeating each pixel looks the same as the original, so an upscaler or careful painting decides what the extra pixels add.

### High-resolution font sheets

When replacing a game's font sheet (such as `textures/data/font0.tex/03.png`) with an upscaled picture (scale > 1×), the games automatically upgrade their built-in outline pass to a smooth 12-direction circular outline drawn beneath the anti-aliased glyph at sub-console-pixel offsets across all three games, so upscaled font sheets look smooth out of the box without any extra configuration.

If your high-resolution font PNG already bakes its own outline or shadow directly into the texture, you can configure two optional `mod.toml` fields across all three games:

- `font_shadow = false` disables the game's built-in shadow and outline passes.
- `font_margin = N` (integer `0` to `4`, default `0`) expands proportional glyph quads horizontally by up to `N` console pixels on each side (strictly clamped within each glyph's 20-pixel cell so neighboring cells never bleed) without changing character spacing, preventing baked outlines from being clipped by the game's proportional bounds table.

## PBR material maps

Beside any 3D texture (`NN.png`), a mod can supply optional linear PBR companion maps that add surface relief, per-pixel roughness, metallic response and parallax depth. You do **not** have to replace `NN.png` to use them: a mod can keep the game's original colour texture and provide only companion maps.

### Naming and channels

Put each companion PNG or DDS in the same folder as the base picture, with a suffix before `.png` or `.dds`:

```text
textures/data/char/pc/kosmos.xtx/03.png        base colour (or 03.dds; optional if keeping the original)
textures/data/char/pc/kosmos.xtx/03_n.png      tangent-space normal map (or 03_n.dds, e.g. BC5 / BC7)
textures/data/char/pc/kosmos.xtx/03_r.png      roughness map (or 03_r.dds, e.g. BC4 / R8)
textures/data/char/pc/kosmos.xtx/03_m.png      metallic map (or 03_m.dds, e.g. BC4 / R8)
textures/data/char/pc/kosmos.xtx/03_orm.png    packed ORM map (or 03_orm.dds; G = roughness, B = metallic)
textures/data/char/pc/kosmos.xtx/03_h.png      height / displacement map (or 03_h.dds, e.g. BC4 / R8)
```

| Suffix | Map | Channels & values (linear, 0–255) |
| --- | --- | --- |
| `_n.png` | Normal map | Tangent-space **OpenGL** convention (`+R = +U` right, `+G = -V` up, `+B = +N` outward). Neutral flat normal is `(128, 128, 255)`. DirectX normal maps need their green channel inverted. |
| `_r.png` | Roughness | Read from the red channel (greyscale works directly). `0` = mirror-smooth, `255` = fully matte. |
| `_m.png` | Metallic | Read from the red channel (greyscale works directly). `0` = dielectric (cloth, skin, painted plastic), `255` = bare metal. |
| `_orm.png` | Packed ORM | `G` = roughness, `B` = metallic (`R` is unused; ambient occlusion is computed dynamically by the renderer). If `_r.png` or `_m.png` is also present, the dedicated map wins for its channel. |
| `_h.png` | Height (POM) | Read from the red channel (greyscale works directly). `255` = highest surface, `0` = deepest recess. Drives 6-step Parallax Occlusion Mapping with automatic distance fade. |

### Companion map rules

- **Format.** Either an 8-bit **PNG** with **1, 2, 3 or 4 channels** (greyscale, greyscale+alpha, RGB or RGBA; 16-bit PNGs are refused) or a supported 2D UNORM **DDS** (**BC5 (ATI2)** for normal maps with automatic Z reconstruction on the GPU, **BC4 (ATI1)** for single-channel `_r`/`_m`/`_h`, **BC1/BC2/BC3/BC7**, or uncompressed **R8/RG8/L8A8/RGB8/RGBA8/BGRA8**). Unlike colour replacements, companion maps are always read as linear data with no console alpha scaling. You can freely mix `.png` and `.dds` across base and companion maps.
- **Size.** Same size rule as colour pictures: the original picture's width and height times one whole factor on both sides, up to 8192 pixels a side. Each companion map may use a different whole factor from the colour picture and from the other companion maps (for example, a 4× `_n.png` with a 2× `_r.png`).
- **Checking.** `zmod diff` copies companion maps into your mod automatically, and `zmod check` validates their format and dimensions the same way the game does. Invalid maps are refused with a warning in the log (`render.textures`) without breaking the base texture.

### Which settings use each map

- **Normal (`_n`) and Height/POM (`_h`)** apply whenever **Lighting** is set to **per pixel** (`video.lighting = pixel`), even with **Materials** set to `classic`. They affect per-pixel lighting, dynamic shadow shading, bounce light and screen-space reflections; height maps also offset UVs on painted scenery.
- **Roughness (`_r` / `_orm.G`)** controls GGX highlight spread when **Materials = PBR** (`video.materials = pbr`, requires `video.lighting = pixel`), and also controls reflection sharpness when **Reflections** (`video.reflections`) are enabled even in `classic` materials mode.
- **Metallic (`_m` / `_orm.B`)** applies when **Materials = PBR** (`video.materials = pbr`, requires `video.lighting = pixel`).

Because each suffix is a separate file, one mod can provide colour textures (`03.png`) while another mod provides PBR maps (`03_n.png`, `03_r.png`, `03_m.png`) for the same asset without conflicting.

## Transparency

In most pictures the alpha works as in any editor: 0 is fully transparent and 255 is fully opaque.

A few pictures use the console's scale, where 128 means opaque. Their line in `index.txt` ends with:

```text
alpha 0-255 as the console's, 128 opaque
```

In those pictures, values above 128 make the picture brighter than opaque where the game blends it, which the games use for glows and light. Keep the alpha of such a picture as you found it, or change it on the same scale. When replacing one of these pictures with a `.dds`, use a format with full alpha (`BC3`, `BC7` or `RGBA8`), not an opaque format such as `BC1` or `RGBX8`.

## Finding a picture

Opening the PNG files of `textures/` one by one works for a character or a place you know. To find the picture of something you see on screen, let the game write every picture it draws:

```text
zohar --game x1 --dump-textures my-dump
```

Play through the part you want to change and quit. `my-dump/textures/` holds every picture the game drew, at the place a mod needs it, each folder with its `index.txt`. The same picture can exist in more than one file, and the dump tells you which file the game took it from. When you run the game again with the same folder, it adds only the pictures that are not there yet. To dump on every run, set the folder in the setting `files.dump_textures`, in the Mods category of the launcher's settings.

The dump folder already has the layout of a mod: keep the pictures you want to change, edit them, delete the others, add a `mod.toml` ([Sharing a mod](sharing.md#modtoml)) and it is a mod.

## Pictures that are not in textures/

- The frames of movies. They change with the movie ([Movies](movies.md)).
- The pictures inside the pages of Episode I's terminal, its in-game computer. They are JPEG files inside each page file, so a mod replaces the page file below `files/` ([Getting the game's files](getting-the-files.md#raw-files)).
- Pictures the game decodes or computes while it runs, which change through the files they come from.

## Letters of the font

The font sheets are pictures like any other (`textures/data/font1.tex/00.png` in Episode I), so their letters can be repainted. To add letters the font lacks, a translation uses a glyph patch, a text file that draws new letters into the font ([Text](text.md#letters-the-font-lacks)).

## More detail

[Image replacement](../base/texture-replacement.md) describes how the program finds and loads a replacement, the exact alpha conversion and how larger pictures are sampled.
