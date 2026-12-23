/* The release of the game whose data the session runs. One game code plays the releases whose
 * programs it follows: the North American program SLUS-20469 and the Japanese program SLPS-29002.
 * Where the Japanese program does something else (its font, the measure and layout of its text,
 * its menus and windows), the code asks x1_release_is_japanese() and takes that path. The North
 * American program's cutscene caption loader (.cap) stays active for both releases, though neither
 * retail disc ships .cap files. The release is set once, when the session starts, from the program
 * the data were converted from (ZGameRunArgs.program), and does not change while the session runs. */
#ifndef X1_RELEASE_H
#define X1_RELEASE_H

#ifdef __cplusplus
extern "C" {
#endif

/* The label of the program whose behaviour the code takes: "SLUS-20469" or "SLPS-29002". */
#define X1_PROGRAM_NORTH_AMERICA "SLUS-20469"
#define X1_PROGRAM_JAPAN "SLPS-29002"

/* Sets the release from the label of the program of the data. Null, "" and any other label give
 * the North American behaviour. */
void x1_release_set(const char *program);
/* True when the data are those of the Japanese program SLPS-29002. */
int x1_release_is_japanese(void);

#ifdef __cplusplus
}
#endif

#endif
