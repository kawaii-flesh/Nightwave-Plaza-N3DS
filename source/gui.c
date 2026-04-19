#include "gui.h"
#include "metaInfo.h"
#include "stb_image.h"

#include <3ds.h>
#include <citro2d.h>
#include <tex3ds.h>

static C3D_RenderTarget *s_bottom;
static C2D_SpriteSheet s_bgSpriteSheet;
static C2D_Sprite s_bgSprite;

static C2D_TextBuf s_textBuf;
static C2D_Text s_text;

static bool s_artValid = false;
static C3D_Tex s_artTex;
static Tex3DS_SubTexture s_artSubtex;
static C2D_Image s_artImage;
static C2D_Sprite s_artSprite;

static char s_lastTitle[256] = {0};

static const char *safeStr(const char *s) { return s ? s : ""; }

static int utf8_char_len(unsigned char c) {
  if ((c & 0x80) == 0x00) {
    return 1;
  } // 0xxxxxxx
  if ((c & 0xE0) == 0xC0) {
    return 2;
  } // 110xxxxx
  if ((c & 0xF0) == 0xE0) {
    return 3;
  } // 1110xxxx
  if ((c & 0xF8) == 0xF0) {
    return 4;
  } // 11110xxx
  return 1;
}

void wrapTextN(char *dst, size_t dstSize, const char *src, int n) {
  if (!dst || dstSize == 0) {
    return;
  }

  if (!src) {
    dst[0] = '\0';
    return;
  }

  size_t i = 0;
  size_t j = 0;
  int count = 0;

  size_t lastSpaceDst = (size_t)-1;
  bool lineBreakUsed = false;

  while (src[i] && j < dstSize - 1) {

    int len = utf8_char_len((unsigned char)src[i]);

    if (j + len >= dstSize - 1) {
      break;
    }

    for (int k = 0; k < len; k++) {
      dst[j++] = src[i++];
    }

    if (!lineBreakUsed) {
      count++;

      if (len == 1 && dst[j - 1] == ' ') {
        lastSpaceDst = j - 1;
      }

      if (count >= n) {

        if (lastSpaceDst != (size_t)-1) {
          dst[lastSpaceDst] = '\n';
        } else {
          if (j < dstSize - 1) {
            dst[j++] = '\n';
          }
        }

        lineBreakUsed = true;
        count = 0;
        lastSpaceDst = (size_t)-1;
      }
    }
  }

  dst[j] = '\0';
}

static void drawFittedText(const char *str, float x, float y, float baseScale,
                           float maxWidthPx) {
  if (!str) {
    return;
  }

  char wrapped[256];
  size_t len = strlen(str);

  if (len > 20) {
    wrapTextN(wrapped, sizeof(wrapped), str, 20);
  } else {
    strncpy(wrapped, str, sizeof(wrapped) - 1);
    wrapped[sizeof(wrapped) - 1] = '\0';
  }

  C2D_TextBufClear(s_textBuf);
  C2D_TextParse(&s_text, s_textBuf, wrapped);
  C2D_TextOptimize(&s_text);

  float scale = baseScale;
  float w = 0.0f;
  float h = 0.0f;

  C2D_TextGetDimensions(&s_text, scale, scale, &w, &h);

  if (w > maxWidthPx && w > 0.0f) {
    float factor = maxWidthPx / w;
    scale *= factor;

    if (scale < 0.48f) {
      scale = 0.48f;
    }
  }

  C2D_DrawText(&s_text, 0, x, y, 0.5f, scale, scale);
}

static size_t nextPow2(int v) {
  int p = 1;
  while (p < v)
    p <<= 1;
  return p;
}

static void artworkFree(void) {
  if (s_artValid) {
    C3D_TexDelete(&s_artTex);
    s_artValid = false;
  }
}

static void artworkUpdateIfNeeded(struct MetaInfo *metaInfo,
                                  struct Artwork *artwork) {
  if (!metaInfo || !metaInfo->status.song.title || artwork->size == 0) {
    return;
  }

  const char *currentTitle = metaInfo->status.song.title;

  if (strcmp(currentTitle, s_lastTitle) == 0) {
    return;
  }

  strncpy(s_lastTitle, currentTitle, sizeof(s_lastTitle) - 1);
  s_lastTitle[sizeof(s_lastTitle) - 1] = '\0';

  int w = 0, h = 0, comp = 0;
  unsigned char *rgba = stbi_load_from_memory(
      (const stbi_uc *)artwork->bin, (int)artwork->size, &w, &h, &comp, 4);
  if (!rgba || w <= 0 || h <= 0) {
    if (rgba) {
      stbi_image_free(rgba);
    }
    artworkFree();
    return;
  }

  size_t tw = nextPow2(w);
  size_t th = nextPow2(h);

  u8 *src = (u8 *)linearAlloc(tw * th * 4);
  if (!src) {
    stbi_image_free(rgba);
    artworkFree();
    return;
  }
  memset(src, 0, tw * th * 4);

  for (int y = 0; y < h; y++) {
    const u8 *inRow = rgba + (size_t)y * w * 4;
    u8 *outRow = src + (size_t)y * tw * 4;
    for (int x = 0; x < w; x++) {
      u8 R = inRow[x * 4 + 0];
      u8 G = inRow[x * 4 + 1];
      u8 B = inRow[x * 4 + 2];
      outRow[x * 4 + 0] = 255;
      outRow[x * 4 + 1] = B;
      outRow[x * 4 + 2] = G;
      outRow[x * 4 + 3] = R;
    }
  }
  stbi_image_free(rgba);
  artworkFree();

  if (!C3D_TexInit(&s_artTex, tw, th, GPU_RGBA8)) {
    linearFree(src);
    s_artValid = false;
    return;
  }
  C3D_TexSetFilter(&s_artTex, GPU_LINEAR, GPU_LINEAR);
  C3D_TexSetWrap(&s_artTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);

  GSPGPU_FlushDataCache(src, (u32)(tw * th * 4));
  C3D_SyncDisplayTransfer((u32 *)src, GX_BUFFER_DIM(tw, th),
                          (u32 *)s_artTex.data, GX_BUFFER_DIM(tw, th),
                          GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(1) |
                              GX_TRANSFER_RAW_COPY(0) |
                              GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                              GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                              GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
  C3D_TexFlush(&s_artTex);
  linearFree(src);

  s_artSubtex.width = (u16)w;
  s_artSubtex.height = (u16)h;
  s_artSubtex.left = 0.0f;
  s_artSubtex.top = 1.0f;
  s_artSubtex.right = (float)w / (float)tw;
  s_artSubtex.bottom = 1.0f - ((float)h / (float)th);

  s_artImage.tex = &s_artTex;
  s_artImage.subtex = &s_artSubtex;
  C2D_SpriteFromImage(&s_artSprite, s_artImage);

  const float targetW = 110.0f;
  const float targetH = 110.0f;
  float sx = targetW / (float)w;
  float sy = targetH / (float)h;
  C2D_SpriteSetScale(&s_artSprite, sx, sy);

  C2D_SpriteSetPos(&s_artSprite, 14.0f, 59.0f);

  s_artValid = true;
}

bool loadBackground(void) {
  s_bgSpriteSheet = C2D_SpriteSheetLoad("romfs:/gfx/bg.t3x");
  if (!s_bgSpriteSheet) {
    printf("Failed to load bg.t3x\n");
    return false;
  }

  C2D_SpriteFromSheet(&s_bgSprite, s_bgSpriteSheet, 0);
  C2D_SpriteSetPos(&s_bgSprite, 0, 0);

  return true;
}

void unloadBackground(void) {
  if (s_bgSpriteSheet) {
    C2D_SpriteSheetFree(s_bgSpriteSheet);
    s_bgSpriteSheet = NULL;
  }
}

void sceneRender(struct MetaInfo *metaInfo, struct Artwork *artwork) {
  artworkUpdateIfNeeded(metaInfo, artwork);

  C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
  C2D_TargetClear(s_bottom, C2D_Color32(0x68, 0xB0, 0xD8, 0xFF));
  C2D_SceneBegin(s_bottom);

  C2D_DrawSprite(&s_bgSprite);

  if (s_artValid) {
    C2D_DrawSprite(&s_artSprite);
  }

  if (metaInfo != NULL) {
    char buffer[256];

    // Artist
    drawFittedText(safeStr(metaInfo->status.song.artist), 130.0f, 60.0f, 0.6f,
                   180.0f);

    // Title

    // const char testStr[] =
    // "Weeki Wachee (feat. 良い乗り物 through the city)";
    drawFittedText(safeStr(metaInfo->status.song.title), 130.0f, 95.0f, 0.6f,
                   180.0f);

    // Listeners
    C2D_TextBufClear(s_textBuf);
    snprintf(buffer, sizeof(buffer), "Listeners: %d", metaInfo->status.listeners);
    C2D_TextParse(&s_text, s_textBuf, buffer);
    C2D_TextOptimize(&s_text);
    C2D_DrawText(&s_text, 0, 10.0f, 187.0f, 0.5f, 0.5f, 0.4f);

    // Reactions
    C2D_TextBufClear(s_textBuf);
    snprintf(buffer, sizeof(buffer), "%d", metaInfo->status.reactions);
    C2D_TextParse(&s_text, s_textBuf, buffer);
    C2D_TextOptimize(&s_text);
    C2D_DrawText(&s_text, 0, 153.0f, 215.0f, 0.5f, 0.5f, 0.5f);
  }

  C3D_FrameEnd(0);
}

bool guiInit(void) {
  C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
  C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
  C2D_Prepare();

  s_textBuf = C2D_TextBufNew(4096);
  if (!s_textBuf) {
    printf("Failed to create text buffer\n");
    return false;
  }

  s_bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);

  if (!loadBackground()) {
    return false;
  }
  atexit(unloadBackground);

  return true;
}

void guiExit(void) {
  artworkFree();

  if (s_textBuf) {
    C2D_TextBufDelete(s_textBuf);
    s_textBuf = NULL;
  }

  C2D_Fini();
  C3D_Fini();
}