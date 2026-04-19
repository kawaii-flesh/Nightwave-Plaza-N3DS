#include "audio.h"
#include "constants.h"

#include <stdio.h>
#include <string.h>

#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))

static OggVorbis_File s_vf;
static int16_t *s_audioBuffer = NULL;
static size_t s_audioBufferSize = 0;
static size_t s_samplesPerBuf = 0;
static int s_channels = 0;
static ndspWaveBuf s_waveBufs[3];
static volatile bool s_quitFlag = false;
struct RingBuffer *s_ringBuffer;
static LightEvent *s_newSong;
static LightEvent s_audioEvent;

static bool ndspAndBuffsInit(OggVorbis_File *vf) {
  vorbis_info *vi = ov_info(vf, -1);
  if (!vi) {
    printf("Failed to get vorbis info\n");
    return false;
  }

  s_channels = vi->channels;
  s_samplesPerBuf = vi->rate * 120 / 1000;

  printf("Audio: %ld Hz, %d ch\n", vi->rate, vi->channels);

  ndspChnReset(0);
  ndspSetOutputMode(NDSP_OUTPUT_STEREO);
  ndspChnSetInterp(0, NDSP_INTERP_POLYPHASE);
  ndspChnSetRate(0, (float)vi->rate);
  ndspChnSetFormat(0, vi->channels == 1 ? NDSP_FORMAT_MONO_PCM16
                                        : NDSP_FORMAT_STEREO_PCM16);

  s_audioBufferSize = s_samplesPerBuf * (size_t)s_channels * sizeof(int16_t);
  const size_t totalBytes = s_audioBufferSize * ARRAY_SIZE(s_waveBufs);

  s_audioBuffer = (int16_t *)linearAlloc(totalBytes);
  if (!s_audioBuffer) {
    printf("Failed to allocate audio buffer\n");
    return false;
  }

  memset(s_waveBufs, 0, sizeof(s_waveBufs));

  int16_t *buffer = s_audioBuffer;
  for (size_t i = 0; i < ARRAY_SIZE(s_waveBufs); ++i) {
    s_waveBufs[i].data_pcm16 = buffer;
    s_waveBufs[i].nsamples = s_samplesPerBuf;
    s_waveBufs[i].status = NDSP_WBUF_DONE;
    buffer += s_samplesPerBuf * (size_t)s_channels;
  }

  return true;
}

static int s_oldSection = -1;
static bool fillBuffer(OggVorbis_File *vf, ndspWaveBuf *waveBuf) {
  int totalBytes = 0;

  while (totalBytes < s_audioBufferSize && !s_quitFlag) {
    char *buffer = (char *)waveBuf->data_pcm16 + totalBytes;
    int bufferSize = s_audioBufferSize - totalBytes;

    int currentSection = -1;
    int bytesRead = ov_read(vf, buffer, bufferSize, &currentSection);
    if (currentSection != s_oldSection) {
      s_oldSection = currentSection;
      LightEvent_Signal(s_newSong);
    }
    if (bytesRead == OV_HOLE) {
      continue;
    }

    if (bytesRead <= 0) {
      if (bytesRead < 0) {
        printf("ov_read: %d\n", bytesRead);
      }
      break;
    }

    totalBytes += bytesRead;
  }

  if (totalBytes == 0) {
    return false;
  }

  waveBuf->nsamples =
      (uint32_t)(totalBytes / (s_channels * (int)sizeof(int16_t)));

  DSP_FlushDataCache(waveBuf->data_pcm16, totalBytes);
  ndspChnWaveBufAdd(0, waveBuf);

  return true;
}

static void audioCallback(void *nul_) {
  if (!s_quitFlag) {
    LightEvent_Signal(&s_audioEvent);
  }
}

static void audioThread(void *arg) {
  OggVorbis_File *vf = (OggVorbis_File *)arg;

  while (!s_quitFlag) {
    bool filledAny = false;

    for (size_t i = 0; i < ARRAY_SIZE(s_waveBufs); ++i) {
      if (s_waveBufs[i].status != NDSP_WBUF_DONE) {
        continue;
      }

      s_waveBufs[i].nsamples = s_samplesPerBuf;

      if (!fillBuffer(vf, &s_waveBufs[i])) {
        printf("Stream ended\n");
        s_quitFlag = true;
        return;
      }

      filledAny = true;
    }

    if (!filledAny) {
      LightEvent_Wait(&s_audioEvent);
    }
  }
}

static size_t tremorRead(void *ptr, size_t size, size_t nmemb,
                         void *datasource) {
  unsigned char *out = (unsigned char *)ptr;
  size_t needed = size * nmemb;

  size_t avail = ringBufferAvailable(s_ringBuffer);
  while (avail == 0) {
    if (s_quitFlag) {
      return 0;
    }

    svcSleepThread(2 * 1000 * 1000);
    avail = ringBufferAvailable(s_ringBuffer);
  }
  if (avail < needed) {
    needed = avail - (avail % size);
  }
  ringBufferRead(s_ringBuffer, out, needed);

  return needed / size;
}

static int tremorClose(void *datasource) { return 0; }

static ov_callbacks tremorCallbacks = {.read_func = tremorRead,
                                       .seek_func = NULL,
                                       .close_func = tremorClose,
                                       .tell_func = NULL};

static Thread s_audioThreadID = NULL;
bool audioInit(struct RingBuffer *ringBuffer, LightEvent *newSongEvent) {
  LightEvent_Init(&s_audioEvent, RESET_ONESHOT);
  s_ringBuffer = ringBuffer;
  int err =
      ov_open_callbacks((void *)0xdeadc0de, &s_vf, NULL, 0, tremorCallbacks);
  if (err < 0) {
    printf("ov_open_callbacks: %d\n", err);
    return false;
  }

  printf("Vorbis opened!\n");

  if (!ndspAndBuffsInit(&s_vf)) {
    printf("audioInit failed\n");
    ov_clear(&s_vf);
    return false;
  }

  ndspSetCallback(audioCallback, NULL);

  int32_t priority = 0x30;
  svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
  priority -= 1;
  priority = priority < 0x18 ? 0x18 : priority;
  priority = priority > 0x3F ? 0x3F : priority;

  s_newSong = newSongEvent;

  Thread audioThreadID = threadCreate(audioThread, &s_vf, THREAD_STACK_SZ,
                                      priority, THREAD_AFFINITY, false);

  if (!audioThreadID) {
    printf("Failed to create audio thread\n");
    ov_clear(&s_vf);
    return false;
  }

  s_audioThreadID = audioThreadID;
  return true;
}

void audioExit() {
  s_quitFlag = true;
  LightEvent_Signal(&s_audioEvent);

  threadJoin(s_audioThreadID, U64_MAX);
  threadFree(s_audioThreadID);

  ndspChnReset(0);

  if (s_audioBuffer) {
    linearFree(s_audioBuffer);
  }

  ov_clear(&s_vf);

  printf("Audio thread exit\n");
}