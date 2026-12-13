#ifndef HLP_TEST_SOUND_H
#define HLP_TEST_SOUND_H
#define SOUND_DMA_SPEED 22050
typedef struct channel_s channel_t;
typedef struct sfx_s sfx_t;
typedef struct wavdata_s wavdata_t;
typedef struct {
    struct { int speed, channels, width; } format;
    int samples, samplepos, paintedtime, initialized;
    void *buffer;
    const char *backend_name;
} test_sound_globals;
extern test_sound_globals snd;
#endif
