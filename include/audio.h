#pragma once

#include <3ds.h>
#include <tremor/ivorbisfile.h>

#include "ringbuffer.h"

bool audioInit(struct RingBuffer *ringBuffer, LightEvent *newSongEvent);
void audioExit(void);