#pragma once

#include <3ds.h>

#include "ringbuffer.h"

#define RING_BUFFER_SIZE (256 * 1024)

bool streamInit(const char *url, struct RingBuffer **ringBufferOut);
void streamExit();