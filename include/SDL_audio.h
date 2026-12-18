#ifndef SDL_AUDIO_H
#define SDL_AUDIO_H

typedef struct {
    int freq;
    unsigned short format;
    unsigned char channels;
    unsigned short samples;
    unsigned short padding;
    unsigned int size;
    void (*callback)(void *userdata, unsigned char *stream, int len);
    void *userdata;
} SDL_AudioSpec;

#endif

