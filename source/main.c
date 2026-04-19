#include <malloc.h>
#include <stdlib.h>

#include <3ds.h>
#include <curl/curl.h>
#include <unistd.h>

#include "audio.h"
#include "gui.h"
#include "metaInfo.h"
#include "stream.h"

#define SOC_ALIGN 0x1000
#define SOC_BUFFERSIZE 0x100000

static u32 *SOC_buffer = NULL;
static struct RingBuffer *s_ringBuffer;
static LightEvent g_newSong;
struct MetaInfo metaInfo;
struct Artwork artworkSm;

static bool initApp(const char *url) {
  LightEvent_Init(&g_newSong, RESET_ONESHOT);
  if (!metaInfoInit(&metaInfo, &artworkSm, &g_newSong)) {
    return false;
  }
  atexit(metaInfoExit);

  if (!streamInit(url, &s_ringBuffer)) {
    printf("Failed to create stream thread\n");
    return false;
  }
  atexit(streamExit);

  if (!audioInit(s_ringBuffer, &g_newSong)) {
    return false;
  }
  atexit(audioExit);

  if (!guiInit()) {
    printf("guiInit failed\n");
    return false;
  }
  atexit(guiExit);

  return true;
}

void exitApp() {}

void socShutdown() { socExit(); }

void curlShutdown() { curl_global_cleanup(); }

void romfsShutdown() { romfsExit(); }

bool preinit() {
  gfxInitDefault();
  atexit(gfxExit);

  consoleInit(GFX_TOP, NULL);

  if (romfsInit()) {
    printf("romfsInit failed\n");
    return false;
  }
  atexit(romfsShutdown);

  if (acInit() != 0) {
    printf("acInit failed\n");
    return false;
  }
  u32 connectionStatus;
  Result getWifiStatusResult = ACU_GetStatus(&connectionStatus);
  acExit();
  if (getWifiStatusResult != 0) {
    printf("ACU_GetStatus failed\n");
    return false;
  }
  if (connectionStatus != 3) {
    printf("Wifi is not connected\n");
    return false;
  }

  SOC_buffer = (u32 *)memalign(SOC_ALIGN, SOC_BUFFERSIZE);
  if (!SOC_buffer) {
    printf("memalign failed\n");
    return false;
  }

  if (socInit(SOC_buffer, SOC_BUFFERSIZE) != 0) {
    printf("socInit failed\n");
    return false;
  }
  atexit(socShutdown);

  CURLcode cc = curl_global_init(CURL_GLOBAL_DEFAULT);
  if (cc != CURLE_OK) {
    printf("curl_global_init failed: %d\n", (int)cc);
    return false;
  }
  atexit(curlShutdown);

  if (ndspInit() != 0) {
    printf("ndspInit failed\n");
    return false;
  }
  atexit(ndspExit);

  return true;
}

void deinit() {
  if (SOC_buffer) {
    free(SOC_buffer);
    SOC_buffer = NULL;
  }
}

int main(void) {
  if (preinit()) {
    atexit(deinit);

    if (initApp("http://radio.plaza.one:80/ogg")) {
      atexit(exitApp);

      printf("=== Plaza One Radio ===\n");
      printf("Ring buffer: %d KB\n", RING_BUFFER_SIZE / 1024);
      printf("Playing! START=exit\n");

      while (aptMainLoop()) {
        hidScanInput();

        u32 kDown = hidKeysDown();
        if (kDown & KEY_START) {
          printf("\nStopping...\n");
          break;
        }

        sceneRender(&metaInfo, &artworkSm);
      }
    }
  } else {
    printf("\nPress any key...\n");
    while (aptMainLoop()) {
      hidScanInput();
      if (hidKeysDown()) {
        break;
      }
    }
  }

  return 0;
}