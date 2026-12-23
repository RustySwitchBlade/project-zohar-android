#include "common.h"
#include "main/XenoActorEvent.h"

#include "main/sound_driver.h"
typedef int s32;

s32 x3_xglCdGetFileSize(const char *path);
s32 x3_soundSlotSetVolume(s32 index, s32 level, s32 extra);
void x3_soundSlotStartNumbered(s32 soundSlotNumber, const char *fileNumber);
s32 x3_soundSlotStatus(s32 index);
void x3_xglSleep(void);

void x3_xenoActorPlayAdxSound(const char *fileName);

/*
 * Plays the ADX sound named by fileName (the first dot and what follows it are dropped) when
 * snd/adx/<name>.adx exists on the disc. Blocks until sound slot 1 reports done.
 */
void x3_xenoActorPlayAdxSound(const char *fileName) {
    char soundName[64];
    char adxPath[80];
    char *cursor;
    /* kept: the second pointer to adxPath is needed to match the call order */
    char *adxText = adxPath;

    if (fileName == 0) {
        return;
    }
    snprintf(soundName, sizeof(soundName), "%s", fileName);
    for (cursor = soundName; *cursor != '\0' && *cursor != '.'; cursor++) {
    }
    *cursor = '\0';
    snprintf(adxText, sizeof(adxPath), "snd/adx/%s.adx", soundName);
    if (x3_xglCdGetFileSize(adxText) > 0) {
        /* Bit 2 of the event descriptor's mode word (+0x3F4C): an ADX sound plays from the disc. The port reaches it
         * through the member, the original through a view of the descriptor. */
        x3_gXevDesc.mode |= 4;
        x3_soundSlotSetPause(1, 1);
        x3_soundSlotSetVolume(1, -1, 0);
        x3_soundSlotStartNumbered(1, soundName);
        /* A loop of logic frames that draws nothing of its own: it waits for slot 1 to finish priming.
         * PORT: wait only while priming (DECINFO=1 / PREP=2) so a refused ADX stream or unopened slot
         * (ERROR=6 / STOP=0 / -1) cannot deadlock the event, and disarm audio sync (mode bit 2) if
         * priming did not reach PLAYING (3). */
        {
            s32 status;

            while ((status = x3_soundSlotStatus(1)) == 1 || status == 2) {
                x3_xglSleep();
            }
            if (status != 3) {
                x3_gXevDesc.mode &= ~4;
            }
        }
        x3_soundSlotSetPause(1, 0);
    }
}

/* Plays the ADX track named by buffer A of the event descriptor, the path of the event file (it builds no event
 * table). */
void x3_xenoActorPlayBufferedAdx(void) {
    x3_xenoActorPlayAdxSound(x3_gXevDesc.pathXev);
}


/* Silences sound slot 1 for the event viewer: unpauses it, sets its volume to 0 and stops it. */
void x3_eventViewerSilenceSound(void) {
    x3_soundSlotSetPause(1, 0);
    x3_soundSlotSetVolume(1, 0, 0);
    x3_soundSlotStop(1);
}

/* Empty completion callback: the CD ring reads pass it as their notify function and it does nothing. */
void x3_xglCdRingReadNoNotify(int event, int eventValue, int tag) {
    (void)event;
    (void)eventValue;
    (void)tag;
}
