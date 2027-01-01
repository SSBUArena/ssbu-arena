/* The sound under a picture that hides the game (gpu_set.c, between two games of a set): out within FADE_OUT, silent, and in again
 * within FADE_IN once the game is shown; within FADE_SONG where the stage page's own song begins (set_song.h). One gain a sample frame, two channels. tests/test_audio_fade.py builds it alone. */
#pragma once
enum { FADE_OUT = 48000 * 60 / 1000, FADE_IN = 48000 * 250 / 1000, FADE_SONG = 48000 * 20 / 1000 };   /* (sample frames) */
static inline void audio_fade(short *s, int frames, int hidden, int in, float *gain) {   /* in: FADE_IN or FADE_SONG */
    if (!hidden && *gain >= 1) return;
    for (int i = 0; i < frames; i++) {
        *gain += hidden ? -1.0f / FADE_OUT : 1.0f / (float)in;
        if (*gain < 0) *gain = 0;
        if (*gain > 1) *gain = 1;
        s[2 * i] = (short)((float)s[2 * i] * *gain);
        s[2 * i + 1] = (short)((float)s[2 * i + 1] * *gain);
    }
}
