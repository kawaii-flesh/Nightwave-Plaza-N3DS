#pragma once

#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

struct Song {
  char *id;
  char *artist;
  char *album;
  char *title;
  int length;
  char *artwork_src;
  char *artwork_sm_src;
  char *preview_src;
};

struct Status {
  struct Song song;
  int listeners;
  int reactions;
  int position;
  long updated_at;
};

struct Metrics {
  int connections;
};

struct MetaInfo {
  struct Status status;
  struct Metrics metrics;
};

struct Artwork {
  u8 *bin;
  size_t size;
};

bool metaInfoInit(struct MetaInfo *metaInfo, struct Artwork *artwork,
                  LightEvent *newSong);
void metaInfoExit(void);
void printMetaInfo(struct MetaInfo *metaInfo);
void preDownload(struct MetaInfo *metaInfo, struct Artwork *artwork);