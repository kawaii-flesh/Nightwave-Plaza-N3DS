#include "ringbuffer.h"

#include <stdlib.h>
#include <string.h>

bool ringBufferInit(struct RingBuffer *rb, size_t size) {
  rb->data = (unsigned char *)malloc(size);
  if (!rb->data) {
    return false;
  }

  rb->size = size;
  rb->writeOffset = 0;
  rb->readOffset = 0;
  rb->available = 0;
  LightLock_Init(&rb->lock);
  return true;
}

void ringBufferFree(struct RingBuffer *rb) {
  if (rb->data) {
    free(rb->data);
    rb->data = NULL;
  }
  rb->size = 0;
  rb->writeOffset = 0;
  rb->readOffset = 0;
  rb->available = 0;
}

size_t ringBufferWrite(struct RingBuffer *rb, const unsigned char *data,
                       size_t len) {
  LightLock_Lock(&rb->lock);

  size_t freeSpace = rb->size - rb->available;
  if (len > freeSpace) {
    len = freeSpace;
  }

  size_t firstPart = len;
  size_t spaceToEnd = rb->size - rb->writeOffset;
  if (firstPart > spaceToEnd) {
    firstPart = spaceToEnd;
  }

  memcpy(rb->data + rb->writeOffset, data, firstPart);

  size_t secondPart = len - firstPart;
  if (secondPart > 0) {
    memcpy(rb->data, data + firstPart, secondPart);
  }

  rb->writeOffset = (rb->writeOffset + len) % rb->size;
  rb->available += len;

  LightLock_Unlock(&rb->lock);

  return len;
}

size_t ringBufferRead(struct RingBuffer *rb, unsigned char *data, size_t len) {
  LightLock_Lock(&rb->lock);

  if (len > rb->available) {
    len = rb->available;
  }

  size_t firstPart = len;
  size_t dataToEnd = rb->size - rb->readOffset;
  if (firstPart > dataToEnd) {
    firstPart = dataToEnd;
  }

  memcpy(data, rb->data + rb->readOffset, firstPart);

  size_t secondPart = len - firstPart;
  if (secondPart > 0) {
    memcpy(data + firstPart, rb->data, secondPart);
  }

  rb->readOffset = (rb->readOffset + len) % rb->size;
  rb->available -= len;

  LightLock_Unlock(&rb->lock);

  return len;
}

size_t ringBufferAvailable(struct RingBuffer *rb) {
  LightLock_Lock(&rb->lock);
  size_t avail = rb->available;
  LightLock_Unlock(&rb->lock);
  return avail;
}