#pragma once

#include <3ds.h>
#include <stddef.h>

struct RingBuffer {
  unsigned char *data;
  size_t size;
  volatile size_t writeOffset;
  volatile size_t readOffset;
  volatile size_t available;
  LightLock lock;
};

bool ringBufferInit(struct RingBuffer *rb, size_t size);
void ringBufferFree(struct RingBuffer *rb);
size_t ringBufferWrite(struct RingBuffer *rb, const unsigned char *data,
                       size_t len);
size_t ringBufferRead(struct RingBuffer *rb, unsigned char *data, size_t len);
size_t ringBufferAvailable(struct RingBuffer *rb);