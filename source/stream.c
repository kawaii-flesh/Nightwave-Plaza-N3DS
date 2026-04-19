#include "stream.h"
#include "constants.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct UrlParts {
  const char *host;
  size_t hostLen;
  int port;
  const char *path;
};

static volatile bool s_quitFlag = false;
static int s_socket = -1;
static struct RingBuffer s_ringBuffer;

static void streamThread(void *arg) {
  unsigned char tempBuf[4096];

  printf("Stream thread started\n");

  while (!s_quitFlag) {
    size_t freeSpace = RING_BUFFER_SIZE - ringBufferAvailable(&s_ringBuffer);
    if (freeSpace == 0) {
      svcSleepThread(5 * 1000 * 1000);
      continue;
    }

    size_t want = sizeof(tempBuf);
    if (want > freeSpace) {
      want = freeSpace;
    }

    int n = recv(s_socket, tempBuf, (int)want, 0);
    if (n <= 0) {
      if (n < 0) {
        printf("Stream error\n");
        break;
      } else {
        printf("Stream EOF\n");
        continue;
      }
    }

    ringBufferWrite(&s_ringBuffer, tempBuf, (size_t)n);
  }

  printf("Stream thread ended\n");
}

static int findOggS(const unsigned char *buf, int len) {
  for (int i = 0; i <= len - 4; i++) {
    if (memcmp(buf + i, "OggS", 4) == 0) {
      return i;
    }
  }
  return -1;
}

static int buildRequest(const char *host, const char *path, char *out,
                        size_t outSize) {
  return snprintf(out, outSize,
                  "GET %s HTTP/1.1\r\n"
                  "Host: %s\r\n"
                  "User-Agent: N3DS\r\n"
                  "Icy-MetaData: 0\r\n"
                  "Connection: close\r\n"
                  "\r\n",
                  path, host);
}

static void parseUrl(const char *url, struct UrlParts *out) {
  const char *p = strstr(url, "://");
  p = p ? p + 3 : url;

  out->host = p;

  while (*p && *p != ':' && *p != '/') {
    p++;
  }

  out->hostLen = (size_t)(p - out->host);

  if (*p == ':') {
    out->port = atoi(p + 1);
    while (*p && *p != '/') {
      p++;
    }
  } else {
    out->port = 80;
  }

  out->path = *p ? p : "/";
}

static int createStreamSocket(const char *url, char *hostOut,
                              size_t hostOutSize, char *pathOut,
                              size_t pathOutSize) {
  struct UrlParts parts;
  parseUrl(url, &parts);

  if (parts.hostLen == 0 || parts.hostLen + 1 > hostOutSize) {
    return -1;
  }

  memcpy(hostOut, parts.host, parts.hostLen);
  hostOut[parts.hostLen] = '\0';

  if (snprintf(pathOut, pathOutSize, "%s", parts.path) >= (int)pathOutSize) {
    return -1;
  }

  printf("Connecting to %s:%d%s\n", hostOut, parts.port, pathOut);

  struct hostent *hostInfo = gethostbyname(hostOut);
  if (!hostInfo || !hostInfo->h_addr_list || !hostInfo->h_addr_list[0]) {
    return -1;
  }

  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons((uint16_t)parts.port);
  memcpy(&addr.sin_addr, hostInfo->h_addr_list[0], sizeof(addr.sin_addr));

  int sock = socket(AF_INET, SOCK_STREAM, 0);
  if (sock < 0) {
    return -1;
  }

  if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
    close(sock);
    return -1;
  }

  printf("Connected!\n");
  return sock;
}

static Thread s_streamThreadID = NULL;
bool streamInit(const char *url, struct RingBuffer **ringBufferOut) {
  char host[256];
  char path[512];
  char request[1024];

  s_socket = createStreamSocket(url, host, sizeof(host), path, sizeof(path));
  if (s_socket < 0) {
    printf("Socket error\n");
    return false;
  }

  int reqLen = buildRequest(host, path, request, sizeof(request));
  if (reqLen <= 0 || reqLen >= (int)sizeof(request)) {
    printf("Request build error\n");
    close(s_socket);
    return false;
  }

  if (send(s_socket, request, reqLen, 0) < 0) {
    printf("send failed\n");
    close(s_socket);
    return false;
  }

  if (!ringBufferInit(&s_ringBuffer, RING_BUFFER_SIZE)) {
    printf("ringBufferInit failed\n");
    close(s_socket);
    return false;
  }
  *ringBufferOut = &s_ringBuffer;

  unsigned char buffer[2048];
  int total = 0;
  int oggOffset = -1;

  printf("Reading HTTP headers...\n");

  while (total < (int)sizeof(buffer)) {
    int n = recv(s_socket, buffer + total, sizeof(buffer) - total, 0);
    if (n <= 0) {
      printf("recv error during header/body start\n");
      close(s_socket);
      ringBufferFree(&s_ringBuffer);
      return false;
    }

    total += n;

    oggOffset = findOggS(buffer, total);
    if (oggOffset >= 0) {
      break;
    }
  }

  if (oggOffset < 0) {
    printf("OggS not found\n");
    close(s_socket);
    ringBufferFree(&s_ringBuffer);
    return false;
  }

  printf("Found OggS at offset %d\n", oggOffset);

  ringBufferWrite(&s_ringBuffer, buffer + oggOffset, (size_t)total - oggOffset);

  int32_t streamPriority = 0x30;
  svcGetThreadPriority(&streamPriority, CUR_THREAD_HANDLE);
  streamPriority -= 2;
  streamPriority = streamPriority < 0x18 ? 0x18 : streamPriority;
  streamPriority = streamPriority > 0x3F ? 0x3F : streamPriority;

  Thread streamThreadID = threadCreate(streamThread, NULL, THREAD_STACK_SZ,
                                       streamPriority, THREAD_AFFINITY, false);

  if (streamThreadID == NULL) {
    close(s_socket);
    return false;
  }

  s_streamThreadID = streamThreadID;
  return true;
}

void streamExit() {
  s_quitFlag = true;

  threadJoin(s_streamThreadID, UINT64_MAX);
  threadFree(s_streamThreadID);

  shutdown(s_socket, SHUT_RDWR);
  close(s_socket);
  ringBufferFree(&s_ringBuffer);

  printf("Stream thread exit\n");
}