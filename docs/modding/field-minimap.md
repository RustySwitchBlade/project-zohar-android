# Field minimap for Episodes I, II and III

The minimap shows nearby walkable floors and character markers in the top-right corner during exploration. The white arrow shows the party leader's position and facing. The map follows the leader as they move.

In Episode I the minimap replaces the radar. Turn on **Radar Display** in the game settings to see it.

| Episode | Manifest game ID | Marker file in the mod folder |
| --- | --- | --- |
| I | `x1` | `files/zohar/x1/field-minimap.txt` |
| II | `x2` | `files/zohar/x2/field-minimap.txt` |
| III | `x3` | `files/zohar/x3/field-minimap.txt` |

To make a minimap mod, create a mod folder with a `mod.toml` such as this one for Episode II.

```toml
id = "field-minimap"
name = "Field Minimap"
version = "1.0"
game = "x2"
```

In that folder, create `files/zohar/x2/field-minimap.txt`. The file can contain any text. For another episode, change both the path and the manifest to match the table.

Enable the mod through the [launcher's Mods screen](installing-mods.md). You can also pack the folder with `zmod pack`. The minimap needs a build of Project Zohar that includes field minimap support for that episode.
