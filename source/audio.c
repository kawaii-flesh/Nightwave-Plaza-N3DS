#include "audio.h"
#include "constants.h"

#include <opusfile.h>
#include <stdio.h>
#include <string.h>

#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))

static OggOpusFile *s_opusFile = NULL;
static int16_t *s_audioBuffer = NULL;
static size_t s_audioBufferSize = 0;
static size_t s_samplesPerBuf = 0;
static int s_channels = 0;
static ndspWaveBuf s_waveBufs[3];
static volatile bool s_quitFlag = false;
struct RingBuffer *s_ringBuffer;
static LightEvent *s_newSong;
static LightEvent s_audioEvent;

static bool ndspAndBuffsInit(OggOpusFile *of) {
  const OpusHead *opusHead = op_head(of, -1);
  if (!opusHead) {
    printf("Failed to get Opus head\n");
    return false;
  }

  s_channels = opusHead->channel_count;
  int sampleRate = 48000;
  s_samplesPerBuf = sampleRate * 120 / 1000;

  printf("Audio: %d Hz, %d ch\n", sampleRate, s_channels);

  ndspChnReset(0);
  ndspSetOutputMode(NDSP_OUTPUT_STEREO);
  ndspChnSetInterp(0, NDSP_INTERP_POLYPHASE);
  ndspChnSetRate(0, (float)sampleRate);
  ndspChnSetFormat(0, s_channels == 1 ? NDSP_FORMAT_MONO_PCM16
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

static int s_oldLink = -1;
static bool fillBuffer(OggOpusFile *of, ndspWaveBuf *waveBuf) {
  int totalBytes = 0;
  int16_t *pcmBuffer = (int16_t *)waveBuf->data_pcm16;
  int samplesToRead = s_samplesPerBuf * s_channels;

  while (totalBytes < s_audioBufferSize && !s_quitFlag) {
    int li = -1;
    int samplesRead = op_read(of, pcmBuffer + (totalBytes / sizeof(int16_t)),
                              samplesToRead, &li);

    if (samplesRead < 0) {
      printf("op_read error: %d\n", samplesRead);
      break;
    }

    if (li != s_oldLink) {
      s_oldLink = li;
      LightEvent_Signal(s_newSong);
    }

    if (samplesRead == 0) {
      break;
    }

    int bytesRead = samplesRead * s_channels * sizeof(int16_t);
    totalBytes += bytesRead;
    samplesToRead -= samplesRead;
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
  OggOpusFile *of = (OggOpusFile *)arg;

  while (!s_quitFlag) {
    bool filledAny = false;

    for (size_t i = 0; i < ARRAY_SIZE(s_waveBufs); ++i) {
      if (s_waveBufs[i].status != NDSP_WBUF_DONE) {
        continue;
      }

      s_waveBufs[i].nsamples = s_samplesPerBuf;

      if (!fillBuffer(of, &s_waveBufs[i])) {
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

static int opusRead(void *_stream, unsigned char *_ptr, int _nbytes) {
  int total_read = 0;
  int needed = _nbytes;

  while (total_read < needed) {
    size_t avail = ringBufferAvailable(s_ringBuffer);
    if (avail == 0) {
      if (s_quitFlag) {
        return total_read;
      }
      svcSleepThread(1 * 1000 * 1000);
      continue;
    }

    int to_read =
        (avail < (needed - total_read)) ? (int)avail : (needed - total_read);
    ringBufferRead(s_ringBuffer, _ptr + total_read, to_read);
    total_read += to_read;
  }

  return total_read;
}

static int opusClose(void *_stream) { return 0; }

static Thread s_audioThreadID = NULL;

bool audioInit(struct RingBuffer *ringBuffer, LightEvent *newSongEvent) {
  LightEvent_Init(&s_audioEvent, RESET_ONESHOT);
  s_ringBuffer = ringBuffer;
  OpusFileCallbacks callbacks = {
      .read = opusRead, .seek = NULL, .tell = NULL, .close = opusClose};

  int err = 0;
  s_opusFile = op_open_callbacks((void *)0xdeadc0de, &callbacks, NULL, 0, &err);
  if (!s_opusFile) {
    printf("op_open_callbacks failed: %d\n", err);
    return false;
  }

  printf("Opus file opened!\n");

  if (!ndspAndBuffsInit(s_opusFile)) {
    printf("audioInit failed\n");
    op_free(s_opusFile);
    return false;
  }

  ndspSetCallback(audioCallback, NULL);

  int32_t priority = 0x30;
  svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
  priority -= 1;
  priority = priority < 0x18 ? 0x18 : priority;
  priority = priority > 0x3F ? 0x3F : priority;

  s_newSong = newSongEvent;

  Thread audioThreadID = threadCreate(audioThread, s_opusFile, THREAD_STACK_SZ,
                                      priority, THREAD_AFFINITY, false);

  if (!audioThreadID) {
    printf("Failed to create audio thread\n");
    op_free(s_opusFile);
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

  if (s_opusFile) {
    op_free(s_opusFile);
    s_opusFile = NULL;
  }

  printf("Audio thread exit\n");
}