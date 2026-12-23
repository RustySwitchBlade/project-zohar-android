/* What the model library needs from the port: memory for the records of a frame, a check
 * for pointers to game data, and the twins that the scene renderer draws.
 *
 * The original copied the settings, the matrices and the clip bytes of every entered model
 * into the upper end of the frame's packet buffer, and the flush read them from there. Here
 * they go into frame memory of the library's own. It lives in two generations: the records
 * of the frame that was just flushed stay valid until the flush after it, so whatever the
 * flush handed on by pointer can still be read while the next frame is entered.
 *
 * The original accepted a model or a texture set by its address: inside the console's
 * memory above the program and aligned to 16 bytes. The port accepts a pointer into the
 * game range with the same alignment.
 *
 * The game knows a model as the file in memory. The scene renderer draws its twin. Whoever
 * loads a model or a texture set registers the twin for the address of the game data, and
 * the entry looks it up. */
#ifndef X1_NML_H
#define X1_NML_H

#include <stddef.h>
#include <stdint.h>

/* A block of the current frame's memory, aligned to 16 bytes. The contents are not
 * cleared. Null when the game range is full. */
void *x1_nml_frame_alloc(size_t size);
/* The same with a copy of the given bytes. */
void *x1_nml_frame_copy(const void *data, size_t size);
/* Ends the frame: the older generation is emptied and takes the next frame's records. */
void x1_nml_frame_flip(void);
/* Bytes handed out for the current frame. */
size_t x1_nml_frame_used(void);

/* Nonzero when the pointer may be game data: not null, inside the game range and aligned
 * to 16 bytes. */
int x1_nml_data_pointer_ok(const void *data);

/* Registers the twin of a model file or of a texture set in memory, by the address of the
 * game data. A null twin removes the registration, as does x1_nml_twin_remove. Returns 0,
 * or -1 when the table is full. */
int x1_nml_twin_set(const void *game_data, void *twin);
void x1_nml_twin_remove(const void *game_data);
/* The registered twin, or null. */
void *x1_nml_twin_get(const void *game_data);

/* The twins of the files that the game reads. After a model file (.lex) or a texture set
 * (.xtx) was read to data under its game path, this opens the twin of that path from the
 * render pack ("twin:<path>", and "twin:<path>#set" for the set embedded in a model) and
 * registers it for the address of the data. Other files, and a session without a render
 * context, register nothing. The registration belongs to the memory block that holds the
 * data. */
void x1_nml_twin_register_file(const char *game_path, const void *data);
/* The same for data that lives for the whole session, such as the resident models of the
 * map objects: x1_nml_twin_release_all keeps its registration, the functions that release
 * a block or the data itself remove it. */
void x1_nml_twin_register_resident(const char *game_path, const void *data);
/* The same for member `member` (from 0) of the scene archive at archive_path, which the
 * resource loader copied to data in place of the file at game_path. The twin is the one of
 * "twin:<archive path>#<member>". game_path only tells the kind of the file by its suffix
 * (.lex or .xtx), so a bare suffix will do. */
void x1_nml_twin_register_member(const char *archive_path, int member, const char *game_path, const void *data);
/* Notes that the size bytes at data hold member `member` of the archive at archive_path, by its
 * game path <archive>#<member>, for the code that meets them later by address (engine/zgs_loaded.h). */
void x1_nml_note_member(const char *archive_path, int member, const void *data, size_t size);
/* Registers for to the twin of the file whose twin is registered for from, for data the
 * game copied from one place to the other. Nothing when from has no registration made by
 * the two functions above. */
void x1_nml_twin_register_copy(const void *from, const void *to);
/* The same for a model chunk (is_model set) or a texture set chunk of the effect file at
 * file, whose header lies chunk_offset bytes into it and whose data is at data. The twin
 * is the one of "twin:effect:<lookup key of the file>#<chunk_offset>" (x1_effect_file_key).
 * The _keyed variant takes a precomputed file_key so callers avoid rehashing the file. */
void x1_nml_twin_register_effect_chunk(const void *file, size_t chunk_offset, int is_model, const void *data);
void x1_nml_twin_register_effect_chunk_keyed(const void *file, uint64_t file_key, size_t chunk_offset, int is_model,
                                             const void *data);
/* Removes the registration made by the functions above for data, and that of the set
 * embedded in it. The twin is closed as in x1_nml_twin_release_block. */
void x1_nml_twin_release_data(const void *data);
/* Removes the registrations of the twins whose data lies in this memory block, before
 * the block is freed. The twins are closed after the next flush of the model library,
 * which may still draw models entered before. */
void x1_nml_twin_release_block(const void *block);
/* The same for the registrations whose data lies from start to start + size: memory whose
 * use ends, such as a block a screen borrowed. */
void x1_nml_twin_release_range(const void *start, size_t size);
/* The same for every registration of x1_nml_twin_register_file, except the resident ones. */
void x1_nml_twin_release_all(void);
/* Registrations made by x1_nml_twin_register_file that are alive. */
int x1_nml_twin_file_count(void);
/* The pack path of registration index (0 to x1_nml_twin_file_count() - 1) and in *data the
 * game data it is registered for, null past the end (for tests and debug panels). */
const char *x1_nml_twin_file_path(int index, const void **data);

/* The pack path of the texture set twin with this content key among the files the game read, or
 * null. For the pick tool. */
const char *x1_nml_twin_set_path(const unsigned char key[16]);

#endif
