#ifndef GE2RB_AUDIO_H
#define GE2RB_AUDIO_H
#include "bgm.h"
#include <stdbool.h>

/* Extract the embedded RIFF/AT9 payload from an external nus3bank (or .at9)
 * file and play it through sceAtrac + sceAudioOut. Pump while active. */
bool audio_begin(const RbBgm *bgm, char *message, unsigned capacity);
int audio_pump(unsigned *position_frames, unsigned *total_frames);
void audio_end(void);
int audio_active(void);

#endif
