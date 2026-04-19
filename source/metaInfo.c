#include "metaInfo.h"
#include "cJSON.h"
#include "constants.h"

#include <3ds.h>
#include <curl/curl.h>

#include <stdlib.h>
#include <string.h>

const char AGENT_NAME[] = "N3DS";

struct CurlBuffer {
  char *data;
  size_t size;
  size_t capacity;
};

static const long CURL_BUFF_SIZE = 32 * 1024;
static char LOADING_META_INFO[] = "Loading...";

static volatile bool s_quitFlag = false;
static CURL *curl = NULL;
static LightLock s_lock;
static struct MetaInfo *s_metaInfo = NULL;
static LightEvent *s_newSong = NULL;
static Thread s_metaInfoThreadID = NULL;
static struct Artwork *s_artwork;

static char *dupCString(const char *src) {
  if (!src) {
    return NULL;
  }
  size_t len = strlen(src);
  char *dst = (char *)malloc(len + 1);
  if (!dst) {
    return NULL;
  }
  memcpy(dst, src, len + 1);
  return dst;
}

static char *dupStringOrNull(const cJSON *item) {
  if (!cJSON_IsString(item) || !item->valuestring) {
    return NULL;
  }
  return dupCString(item->valuestring);
}

static void freeSong(struct Song *song) {
  if (!song) {
    return;
  }

  free(song->id);
  free(song->artist);
  free(song->album);
  free(song->title);
  free(song->artwork_src);
  free(song->artwork_sm_src);
  free(song->preview_src);

  memset(song, 0, sizeof(*song));
}

static void freeMetaInfoFields(struct MetaInfo *metaInfo) {
  if (!metaInfo) {
    return;
  }

  freeSong(&metaInfo->status.song);
  metaInfo->status.song.title = LOADING_META_INFO;
  memset(&metaInfo->metrics, 0, sizeof(metaInfo->metrics));
  metaInfo->status.listeners = 0;
  metaInfo->status.reactions = 0;
  metaInfo->status.position = 0;
  metaInfo->status.updated_at = 0;
}

static bool copySongFromJson(struct Song *out, cJSON *jsonSong) {
  memset(out, 0, sizeof(*out));

  out->id = dupStringOrNull(cJSON_GetObjectItemCaseSensitive(jsonSong, "id"));
  out->artist =
      dupStringOrNull(cJSON_GetObjectItemCaseSensitive(jsonSong, "artist"));
  out->album =
      dupStringOrNull(cJSON_GetObjectItemCaseSensitive(jsonSong, "album"));
  out->title =
      dupStringOrNull(cJSON_GetObjectItemCaseSensitive(jsonSong, "title"));
  out->artwork_src = dupStringOrNull(
      cJSON_GetObjectItemCaseSensitive(jsonSong, "artwork_src"));
  out->artwork_sm_src = dupStringOrNull(
      cJSON_GetObjectItemCaseSensitive(jsonSong, "artwork_sm_src"));
  out->preview_src = dupStringOrNull(
      cJSON_GetObjectItemCaseSensitive(jsonSong, "preview_src"));

  cJSON *length = cJSON_GetObjectItemCaseSensitive(jsonSong, "length");
  out->length = cJSON_IsNumber(length) ? length->valueint : 0;

  return true;
}

static bool parseMetaInfoJson(const char *jsonText, struct MetaInfo *out) {
  cJSON *root = cJSON_Parse(jsonText);
  if (!root) {
    return false;
  }

  struct MetaInfo tmp;
  memset(&tmp, 0, sizeof(tmp));

  cJSON *status = cJSON_GetObjectItemCaseSensitive(root, "status");
  cJSON *metrics = cJSON_GetObjectItemCaseSensitive(root, "metrics");
  cJSON *song =
      status ? cJSON_GetObjectItemCaseSensitive(status, "song") : NULL;

  if (!cJSON_IsObject(status) || !cJSON_IsObject(metrics) ||
      !cJSON_IsObject(song)) {
    cJSON_Delete(root);
    return false;
  }

  copySongFromJson(&tmp.status.song, song);

  cJSON *listeners = cJSON_GetObjectItemCaseSensitive(status, "listeners");
  cJSON *reactions = cJSON_GetObjectItemCaseSensitive(status, "reactions");
  cJSON *position = cJSON_GetObjectItemCaseSensitive(status, "position");
  cJSON *updated_at = cJSON_GetObjectItemCaseSensitive(status, "updated_at");
  cJSON *connections = cJSON_GetObjectItemCaseSensitive(metrics, "connections");

  tmp.status.listeners = cJSON_IsNumber(listeners) ? listeners->valueint : 0;
  tmp.status.reactions = cJSON_IsNumber(reactions) ? reactions->valueint : 0;
  tmp.status.position = cJSON_IsNumber(position) ? position->valueint : 0;
  tmp.status.updated_at =
      cJSON_IsNumber(updated_at) ? (long)updated_at->valuedouble : 0;
  tmp.metrics.connections =
      cJSON_IsNumber(connections) ? connections->valueint : 0;

  cJSON_Delete(root);

  freeMetaInfoFields(out);
  *out = tmp;
  return true;
}

static size_t curlWriteCallback(void *contents, size_t size, size_t nmemb,
                                void *userp) {
  size_t totalSize = size * nmemb;
  struct CurlBuffer *buf = (struct CurlBuffer *)userp;

  if (!buf) {
    return 0;
  }

  size_t required = buf->size + totalSize + 1;

  if (required > buf->capacity) {
    size_t newCapacity = buf->capacity ? buf->capacity : 8192;

    while (newCapacity < required) {
      newCapacity *= 2;
    }

    char *newData = (char *)realloc(buf->data, newCapacity);
    if (!newData) {
      return 0;
    }

    buf->data = newData;
    buf->capacity = newCapacity;
  }

  memcpy(buf->data + buf->size, contents, totalSize);
  buf->size += totalSize;
  buf->data[buf->size] = '\0';

  return totalSize;
}

static bool httpsGetText(const char *url, char **outText) {
  if (!curl || !url || !outText) {
    return false;
  }

  struct CurlBuffer buffer;
  buffer.data = NULL;
  buffer.size = 0;
  buffer.capacity = 0;

  long responseCode = 0;

  curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, CURL_BUFF_SIZE);
  curl_easy_setopt(curl, CURLOPT_URL, url);
  curl_easy_setopt(curl, CURLOPT_USERAGENT, AGENT_NAME);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteCallback);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buffer);
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

  curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
  curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);

  CURLcode res = curl_easy_perform(curl);
  if (res != CURLE_OK) {
    free(buffer.data);
    return false;
  }

  res = curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &responseCode);
  if (res != CURLE_OK) {
    free(buffer.data);
    return false;
  }

  if (responseCode != 200 || !buffer.data) {
    free(buffer.data);
    return false;
  }

  *outText = buffer.data;
  return true;
}

static bool fetchMetaInfo(struct MetaInfo *metaInfo) {
  char *jsonText = NULL;

  bool ret = httpsGetText("https://plaza.one/ws", &jsonText);
  if (!ret) {
    return false;
  }

  bool ok = parseMetaInfoJson(jsonText, metaInfo);
  free(jsonText);

  return ok;
}

static bool metaInfoDownloadArtworkSm(const struct MetaInfo *metaInfo,
                                      struct Artwork *artwork) {
  if (!metaInfo || !artwork) {
    return false;
  }
  artwork->bin = NULL;
  artwork->size = 0;

  char *urlCopy = NULL;
  if (metaInfo->status.song.artwork_sm_src) {
    urlCopy = dupCString(metaInfo->status.song.artwork_sm_src);
  }

  if (!urlCopy) {
    return false;
  }

  CURL *h = curl_easy_init();
  if (!h) {
    free(urlCopy);
    return false;
  }

  struct CurlBuffer buffer;
  buffer.data = NULL;
  buffer.size = 0;
  buffer.capacity = 0;

  long responseCode = 0;

  curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, CURL_BUFF_SIZE);
  curl_easy_setopt(h, CURLOPT_URL, urlCopy);
  curl_easy_setopt(h, CURLOPT_USERAGENT, AGENT_NAME);
  curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, curlWriteCallback);
  curl_easy_setopt(h, CURLOPT_WRITEDATA, &buffer);
  curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);

  curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 0L);
  curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 0L);

  CURLcode res = curl_easy_perform(h);
  if (res != CURLE_OK) {
    curl_easy_cleanup(h);
    free(urlCopy);
    free(buffer.data);
    return false;
  }

  res = curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &responseCode);
  if (res != CURLE_OK || responseCode != 200 || buffer.size == 0) {
    curl_easy_cleanup(h);
    free(urlCopy);
    free(buffer.data);
    return false;
  }

  curl_easy_cleanup(h);
  free(urlCopy);

  artwork->bin = (u8 *)buffer.data;
  artwork->size = buffer.size;
  return true;
}

void preDownload(struct MetaInfo *metaInfo, struct Artwork *artwork) {
  printf("First download of MetaInfo. Please wait...\n");
  struct MetaInfo tmp;
  memset(&tmp, 0, sizeof(tmp));

  if (fetchMetaInfo(&tmp)) {
    freeMetaInfoFields(metaInfo);
    metaInfoDownloadArtworkSm(&tmp, artwork);
    *metaInfo = tmp;

    printMetaInfo(&tmp);
  } else {
    freeMetaInfoFields(&tmp);
  }
}

bool s_skipFirst = true;
static void metaInfoThread(void *arg) {
  while (!s_quitFlag) {
    LightEvent_Wait(s_newSong);
    if (s_quitFlag) {
      break;
    }
    if (s_skipFirst) {
      s_skipFirst = false;
      continue;
    }

    struct MetaInfo tmp;
    memset(&tmp, 0, sizeof(tmp));

    if (fetchMetaInfo(&tmp)) {
      LightLock_Lock(&s_lock);
      freeMetaInfoFields(s_metaInfo);
      metaInfoDownloadArtworkSm(&tmp, s_artwork);
      *s_metaInfo = tmp;
      printMetaInfo(&tmp);
      LightLock_Unlock(&s_lock);
    } else {
      freeMetaInfoFields(&tmp);
    }
  }
}

bool metaInfoInit(struct MetaInfo *metaInfo, struct Artwork *artwork,
                  LightEvent *newSong) {
  if (!metaInfo || !artwork || !newSong) {
    return false;
  }

  s_quitFlag = false;
  s_newSong = newSong;
  s_artwork = artwork;
  s_artwork->size = 0;

  memset(metaInfo, 0, sizeof(*metaInfo));
  s_metaInfo = metaInfo;

  LightLock_Init(&s_lock);

  int32_t prio = 0x30;
  svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
  prio = prio > 0x3D ? 0x3D : prio;

  curl = curl_easy_init();
  if (!curl) {
    return false;
  }

  preDownload(s_metaInfo, s_artwork);
  s_metaInfoThreadID = threadCreate(metaInfoThread, NULL, THREAD_STACK_SZ, prio,
                                    THREAD_AFFINITY, false);

  if (!s_metaInfoThreadID) {
    curl_easy_cleanup(curl);
    curl = NULL;
    return false;
  }

  return true;
}

void metaInfoExit(void) {
  s_quitFlag = true;

  if (s_newSong) {
    LightEvent_Signal(s_newSong);
  }

  if (s_metaInfoThreadID) {
    threadJoin(s_metaInfoThreadID, UINT64_MAX);
    threadFree(s_metaInfoThreadID);
    s_metaInfoThreadID = NULL;
  }

  if (curl) {
    curl_easy_cleanup(curl);
    curl = NULL;
  }

  if (s_metaInfo) {
    LightLock_Lock(&s_lock);
    freeMetaInfoFields(s_metaInfo);
    LightLock_Unlock(&s_lock);
  }

  free(s_artwork->bin);
  s_artwork->size = 0;

  printf("MetaInfo thread exit\n");
}

void printMetaInfo(struct MetaInfo *metaInfo) {
  if (!metaInfo) {
    return;
  }

  printf("\nartist: %s\n", metaInfo->status.song.artist
                               ? metaInfo->status.song.artist
                               : "(null)");
  printf("title: %s\n",
         metaInfo->status.song.title ? metaInfo->status.song.title : "(null)");
  printf("listeners: %d\n", metaInfo->status.listeners);
  printf("reactions: %d\n\n", metaInfo->status.reactions);
}