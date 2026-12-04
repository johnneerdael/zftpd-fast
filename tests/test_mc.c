/* SPDX-License-Identifier: MIT
 * Independent literal wire fixtures from RFC959 and FTPMC documentation.
 * These tests catch wrong stripe order, transfer-boundary leakage, false EOF,
 * unchecked descriptors/truncation, and unsafely accepted active peers.
 */
#include "ftp_commands.h"
#include "ftp_mc.h"
#include "ftp_session.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s (errno=%d)\n", __LINE__, #x, errno); exit(1); } } while (0)

static ftp_session_t session;
static int control_peer;
static int clients[16];
static unsigned count;
static char root[128];
static void read_exact(int fd, void *data, size_t length) {
  size_t used = 0;
  while (used < length) {
    ssize_t n = recv(fd, (unsigned char *)data + used, length - used, 0);
    CHECK(n > 0);
    used += (size_t)n;
  }
}
static void send_exact(int fd, const void *data, size_t length) {
  size_t used = 0;
  while (used < length) {
    ssize_t n = send(fd, (const unsigned char *)data + used, length - used, 0);
    CHECK(n > 0);
    used += (size_t)n;
  }
}
static int reply(char *out, size_t size) {
  size_t n = 0;
  while (n + 1U < size) {
    read_exact(control_peer, out + n, 1);
    if (out[n++] == '\n') break;
  }
  out[n] = '\0';
  return atoi(out);
}
static void expect(int code) { char line[512]; CHECK(reply(line, sizeof(line)) == code); }
static int listener(uint16_t *port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  CHECK(fd >= 0);
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  CHECK(bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
  CHECK(listen(fd, 16) == 0);
  socklen_t len = sizeof(addr);
  CHECK(getsockname(fd, (struct sockaddr *)&addr, &len) == 0);
  *port = ntohs(addr.sin_port);
  return fd;
}
static int connect_port(uint16_t port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  CHECK(fd >= 0);
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(port);
  CHECK(connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
  struct timeval tv = {2, 0};
  CHECK(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0);
  return fd;
}
static void setup(void) {
  uint16_t port;
  int listen_fd = listener(&port);
  control_peer = connect_port(port);
  struct sockaddr_in peer;
  socklen_t len = sizeof(peer);
  int server = accept(listen_fd, (struct sockaddr *)&peer, &len);
  CHECK(server >= 0); close(listen_fd);
  CHECK(ftp_session_init(&session, server, &peer, 1, root) == FTP_OK);
  session.authenticated = 1;
  for (unsigned i = 0; i < 16; i++) clients[i] = -1;
  count = 0;
}
static void cleanup(void) {
  ftp_session_cleanup(&session);
  close(control_peer);
  for (unsigned i = 0; i < count; i++) if (clients[i] >= 0) close(clients[i]);
}
static void passive(const char *opts, unsigned connections) {
  CHECK(ftp_cmd_opts_mc(&session, opts) == FTP_OK); expect(200);
  CHECK(ftp_cmd_mpsv(&session, NULL) == FTP_OK);
  char line[512]; CHECK(reply(line, sizeof(line)) == 224);
  char *p = strstr(line, "(|||"); CHECK(p != NULL); p += 4;
  count = connections;
  for (unsigned i = 0; i < count; i++) {
    char *end;
    unsigned long port = strtoul(p, &end, 10);
    CHECK(port > 0 && port <= 65535);
    clients[i] = connect_port((uint16_t)port);
    CHECK(*end == (i + 1U < count ? ',' : '|')); p = end + 1;
  }
  CHECK(ftp_session_open_data_connection(&session) == FTP_OK);
}
static void block_mode(void) {
  CHECK(cmd_MODE(&session, "B") == FTP_OK); expect(200);
}
static void test_negotiation_and_active_peer(void) {
  setup();
  CHECK(cmd_MODE(&session, "") == FTP_OK); expect(501);
  CHECK(ftp_cmd_opts_mc(&session, "0 12") == FTP_OK); expect(501);
  CHECK(ftp_cmd_opts_mc(&session, "2 0") == FTP_OK); expect(501);
  CHECK(ftp_cmd_opts_mc(&session, "2 4garbage") == FTP_OK); expect(501);
  CHECK(ftp_cmd_opts_mc(&session, "99 999999") == FTP_OK);
  char line[512]; CHECK(reply(line, sizeof(line)) == 200);
  CHECK(strstr(line, "MC 16 65536") != NULL);
  CHECK(ftp_cmd_mprt(&session, "|1|127.0.0.2|23456|") == FTP_OK); expect(501);
  CHECK(ftp_cmd_opts_mc(&session, "2 4") == FTP_OK); expect(200);
  uint16_t ports[2]; int listeners[2];
  for (unsigned i = 0; i < 2; i++) listeners[i] = listener(&ports[i]);
  (void)snprintf(line, sizeof(line), "|1|127.0.0.1|%u,%u|", ports[0], ports[1]);
  CHECK(ftp_cmd_mprt(&session, line) == FTP_OK); expect(200);
  CHECK(ftp_session_open_data_connection(&session) == FTP_OK);
  count = 2;
  for (unsigned i = 0; i < count; i++) {
    clients[i] = accept(listeners[i], NULL, NULL); CHECK(clients[i] >= 0);
    close(listeners[i]);
  }
  CHECK(ftp_session_send_data(&session, "abcdefghij", 10) == 10);
  CHECK(ftp_session_finish_data_transfer(&session, 1, 1) == FTP_OK);
  char buf[10]; read_exact(clients[0], buf, 6); CHECK(memcmp(buf, "abcdij", 6) == 0);
  read_exact(clients[1], buf, 4); CHECK(memcmp(buf, "efgh", 4) == 0);
  cleanup();
}
static void test_stream_split_calls(void) {
  setup(); passive("3 4", 3);
  CHECK(ftp_session_send_data(&session, "abc", 3) == 3);
  CHECK(ftp_session_send_data(&session, "defghijklmn", 11) == 11);
  CHECK(ftp_session_finish_data_transfer(&session, 1, 1) == FTP_OK);
  char buf[16];
  read_exact(clients[0], buf, 6); CHECK(memcmp(buf, "abcdmn", 6) == 0);
  read_exact(clients[1], buf, 4); CHECK(memcmp(buf, "efgh", 4) == 0);
  read_exact(clients[2], buf, 4); CHECK(memcmp(buf, "ijkl", 4) == 0);
  for (unsigned i = 0; i < count; i++) CHECK(recv(clients[i], buf, 1, 0) == 0);
  cleanup();
}
static void test_block_persistent_empty_and_phase_reset(void) {
  setup(); block_mode(); passive("3 4", 3);
  CHECK(ftp_session_send_data(&session, "abcdefghij", 10) == 10);
  CHECK(ftp_session_finish_data_transfer(&session, 1, 1) == FTP_OK);
  const unsigned char expected0[] = {0,0,4,'a','b','c','d',64,0,0};
  const unsigned char expected1[] = {0,0,4,'e','f','g','h',64,0,0};
  const unsigned char expected2[] = {0,0,2,'i','j',64,0,0};
  unsigned char buf[32];
  read_exact(clients[0], buf, sizeof(expected0)); CHECK(memcmp(buf, expected0, sizeof(expected0)) == 0);
  read_exact(clients[1], buf, sizeof(expected1)); CHECK(memcmp(buf, expected1, sizeof(expected1)) == 0);
  read_exact(clients[2], buf, sizeof(expected2)); CHECK(memcmp(buf, expected2, sizeof(expected2)) == 0);
  CHECK(ftp_session_open_data_connection(&session) == FTP_OK);
  CHECK(ftp_session_finish_data_transfer(&session, 1, 1) == FTP_OK);
  for (unsigned i = 0; i < count; i++) {
    read_exact(clients[i], buf, 3); CHECK(memcmp(buf, "\100\0\0", 3) == 0);
  }
  CHECK(ftp_session_open_data_connection(&session) == FTP_OK);
  CHECK(ftp_session_send_data(&session, "z", 1) == 1);
  CHECK(ftp_session_finish_data_transfer(&session, 1, 1) == FTP_OK);
  read_exact(clients[0], buf, 7); CHECK(memcmp(buf, "\0\0\1z\100\0\0", 7) == 0);
  for (unsigned i = 1; i < count; i++) read_exact(clients[i], buf, 3);
  CHECK(ftp_session_transfer_complete_code(&session) == 250);
  cleanup();
}
static void test_frames_cross_stripes_and_partial_reads(void) {
  setup(); block_mode(); passive("2 4", 2);
  /* One EOF-bearing frame spans two stripes on socket0. */
  const unsigned char wire0[] = {64,0,6,'a','b','c','d','i','j'};
  const unsigned char wire1[] = {0,0,1,'e',0,0,3,'f','g','h',64,0,0};
  for (size_t i = 0; i < sizeof(wire0); i++) send_exact(clients[0], wire0+i, 1);
  send_exact(clients[1], wire1, sizeof(wire1));
  char output[16]; size_t used = 0;
  for (;;) {
    ssize_t n = ftp_session_recv_data(&session, output + used, 2);
    CHECK(n >= 0);
    if (n == 0) break;
    used += (size_t)n; CHECK(used <= 10);
  }
  CHECK(used == 10 && memcmp(output, "abcdefghij", 10) == 0);
  CHECK(ftp_session_finish_data_transfer(&session, 0, 1) == FTP_OK);
  CHECK(ftp_session_open_data_connection(&session) == FTP_OK);
  for (unsigned i = 0; i < count; i++) send_exact(clients[i], "\100\0\0", 3);
  CHECK(ftp_session_recv_data(&session, output, sizeof(output)) == 0);
  CHECK(ftp_session_finish_data_transfer(&session, 0, 1) == FTP_OK);
  cleanup();
}
/* A bulk upload must fill the caller buffer across both socket stripes and
 * independent block frames, then return a short tail only at aggregate EOF. */
static void test_receive_coalesces_stripes_frames_and_short_tail(void) {
  for (int block = 0; block <= 1; block++) {
    setup();
    if (block) block_mode();
    passive("2 4", 2);
    if (block) {
      send_exact(clients[0], "\0\0\2ab\0\0\4cdij\100\0\0", 15);
      send_exact(clients[1], "\100\0\4efgh", 7);
    } else {
      send_exact(clients[0], "abcdij", 6);
      send_exact(clients[1], "efgh", 4);
      for (unsigned i = 0; i < count; i++) CHECK(shutdown(clients[i], SHUT_WR) == 0);
    }
    char output[16];
    CHECK(ftp_session_recv_data(&session, output, 8) == 8);
    CHECK(memcmp(output, "abcdefgh", 8) == 0);
    CHECK(ftp_session_recv_data(&session, output, sizeof(output)) == 2);
    CHECK(memcmp(output, "ij", 2) == 0);
    CHECK(ftp_session_recv_data(&session, output, sizeof(output)) == 0);
    CHECK(ftp_session_finish_data_transfer(&session, 0, 1) == FTP_OK);
    if (block) {
      CHECK(ftp_session_open_data_connection(&session) == FTP_OK);
      for (unsigned i = 0; i < count; i++) send_exact(clients[i], "\100\0\0", 3);
      CHECK(ftp_session_recv_data(&session, output, sizeof(output)) == 0);
      CHECK(ftp_session_finish_data_transfer(&session, 0, 1) == FTP_OK);
      CHECK(ftp_session_open_data_connection(&session) == FTP_OK);
      send_exact(clients[0], "\100\0\1Z", 4);
      send_exact(clients[1], "\100\0\0", 3);
      CHECK(ftp_session_recv_data(&session, output, sizeof(output)) == 1);
      CHECK(output[0] == 'Z');
      CHECK(ftp_session_recv_data(&session, output, sizeof(output)) == 0);
      CHECK(ftp_session_finish_data_transfer(&session, 0, 1) == FTP_OK);
    }
    cleanup();
  }
}
/* Returning -1 after consuming bytes in this call loses the valid upload
 * prefix. Deliver it once, retain failure, and report -1 on the next call. */
static void test_coalesced_prefix_precedes_later_frame_error(void) {
  static const unsigned char faults[][8] = {
    {0,0,4,'e','f',0,0,0}, /* Truncated body after two valid bytes. */
    {0,0,2,'e','f',0,0,0}, /* Next header ends after two bytes. */
    {0,0,2,'e','f',128,0,0} /* Invalid next descriptor. */
  };
  static const size_t lengths[] = {5, 7, 8};
  for (unsigned fault = 0; fault < 3; fault++) {
    setup(); block_mode(); passive("2 4", 2);
    send_exact(clients[0], "\100\0\4abcd", 7);
    send_exact(clients[1], faults[fault], lengths[fault]);
    CHECK(shutdown(clients[1], SHUT_WR) == 0);
    char output[16];
    CHECK(ftp_session_recv_data(&session, output, sizeof(output)) == 6);
    CHECK(memcmp(output, "abcdef", 6) == 0);
    CHECK(atomic_load(&session.stats.bytes_received) == 6);
    /* A successful disk write can leave EINTR in errno. The deferred error
     * must restore a terminal cause or the upload loop retries forever. */
    errno = EINTR;
    CHECK(ftp_session_recv_data(&session, output, sizeof(output)) < 0);
    CHECK(errno != EINTR);
    errno = 0;
    CHECK(ftp_session_recv_data(&session, output, sizeof(output)) < 0);
    CHECK(errno != 0 && errno != EINTR);
    CHECK(ftp_session_finish_data_transfer(&session, 0, 1) != FTP_OK);
    cleanup();
  }
}
static void test_bad_frames_and_extra_tail(void) {
  static const unsigned char invalid[][4] = {
    {128,0,0,0}, /* MC cannot carry EOR descriptors. */
    {1,0,0,0},
    {0,0,2,'x'}, /* body truncated after one of two bytes */
    {0,0,0,0}   /* header truncated after two bytes below */
  };
  for (unsigned test = 0; test < 4; test++) {
    setup(); block_mode(); passive("2 4", 2);
    size_t bytes = test == 2 ? 4 : test == 3 ? 2 : 3;
    send_exact(clients[0], invalid[test], bytes);
    CHECK(shutdown(clients[0], SHUT_WR) == 0);
    char out[16]; ssize_t n;
    do { n = ftp_session_recv_data(&session, out, sizeof(out)); } while (n > 0);
    CHECK(n < 0);
    CHECK(ftp_session_finish_data_transfer(&session, 0, 0) != FTP_OK);
    CHECK(session.mc.selected == 0 && session.mc.fd[0] == -1);
    cleanup();
  }
  setup(); block_mode(); passive("2 4", 2);
  send_exact(clients[0], "\100\0\1a", 4);
  send_exact(clients[1], "\100\0\1x", 4);
  char out[8]; CHECK(ftp_session_recv_data(&session, out, sizeof(out)) == 1);
  CHECK(out[0] == 'a');
  CHECK(ftp_session_recv_data(&session, out, sizeof(out)) < 0);
  CHECK(ftp_session_finish_data_transfer(&session, 0, 0) != FTP_OK);
  cleanup();
}
static void test_restart_survives_data_negotiation(void) {
  setup();
  CHECK(cmd_REST(&session, "17") == FTP_OK); expect(350);
  passive("2 4", 2);
  CHECK(session.restart_offset == 17);
  cleanup();
}
static void test_upload_download_append_resume_and_listing(void) {
  setup(); block_mode(); passive("2 4", 2);
  send_exact(clients[0], "\100\0\6abcdij", 9);
  send_exact(clients[1], "\100\0\4efgh", 7);
  CHECK(cmd_STOR(&session, "file") == FTP_OK); expect(150); expect(250);
  char path[256]; (void)snprintf(path, sizeof(path), "%s/file", root);
  int fd = open(path, O_RDONLY); CHECK(fd >= 0);
  char data[32]; CHECK(read(fd, data, sizeof(data)) == 10); close(fd);
  CHECK(memcmp(data, "abcdefghij", 10) == 0);
  send_exact(clients[0], "\100\0\2kl", 5);
  send_exact(clients[1], "\100\0\0", 3);
  CHECK(cmd_APPE(&session, "file") == FTP_OK); expect(150); expect(250);
  CHECK(cmd_REST(&session, "8") == FTP_OK); expect(350);
  CHECK(cmd_RETR(&session, "file") == FTP_OK); expect(150); expect(250);
  unsigned char wire[10]; read_exact(clients[0], wire, 10);
  CHECK(memcmp(wire, "\0\0\4ijkl\100\0\0", 10) == 0);
  read_exact(clients[1], wire, 3); CHECK(memcmp(wire, "\100\0\0", 3) == 0);
  CHECK(cmd_NLST(&session, NULL) == FTP_OK); expect(150); expect(250);
  /* Single entry "file\r\n" spans two logical stripes. */
  read_exact(clients[0], wire, 10); CHECK(memcmp(wire, "\0\0\4file\100\0\0", 10) == 0);
  read_exact(clients[1], wire, 8); CHECK(memcmp(wire, "\0\0\2\r\n\100\0\0", 8) == 0);
  CHECK(cmd_REST(&session, "10") == FTP_OK); expect(350);
  send_exact(clients[0], "\100\0\2YZ", 5);
  send_exact(clients[1], "\100\0\0", 3);
  CHECK(cmd_STOR(&session, "file") == FTP_OK); expect(150); expect(250);
  fd = open(path, O_RDONLY); CHECK(fd >= 0);
  CHECK(read(fd, data, sizeof(data)) == 12); close(fd);
  CHECK(memcmp(data, "abcdefghijYZ", 12) == 0);
  CHECK(unlink(path) == 0);
  cleanup();
}
static void test_failed_resume_has_ordered_prefix_and_426(void) {
  setup(); block_mode(); passive("2 4", 2);
  char path[256]; (void)snprintf(path, sizeof(path), "%s/partial", root);
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600); CHECK(fd >= 0);
  CHECK(write(fd, "abc", 3) == 3); close(fd);
  CHECK(cmd_REST(&session, "3") == FTP_OK); expect(350);
  send_exact(clients[0], "\0\0\4WXYZ", 7);
  send_exact(clients[1], "\0\0\2x", 4);
  CHECK(shutdown(clients[1], SHUT_WR) == 0);
  CHECK(cmd_STOR(&session, "partial") == FTP_OK); expect(150); expect(426);
  CHECK(session.mc.selected == 0);
  fd = open(path, O_RDONLY); CHECK(fd >= 0);
  char data[20]; CHECK(read(fd, data, sizeof(data)) == 8); close(fd);
  CHECK(memcmp(data, "abcWXYZx", 8) == 0);
  CHECK(unlink(path) == 0);
  cleanup();
}
static void *blocked_receive(void *result) {
  char data;
  *(ssize_t *)result = ftp_session_recv_data(&session, &data, 1);
  return NULL;
}
static void test_control_disconnect_cancels_wait(void) {
  setup(); block_mode(); passive("2 4", 2);
  ssize_t result = 0;
  pthread_t thread; CHECK(pthread_create(&thread, NULL, blocked_receive, &result) == 0);
  CHECK(shutdown(control_peer, SHUT_RDWR) == 0);
  CHECK(pthread_join(thread, NULL) == 0);
  CHECK(result < 0);
  CHECK(ftp_session_finish_data_transfer(&session, 0, 0) != FTP_OK);
  cleanup();
}
typedef struct { ssize_t result; uint64_t cpu_ns; } stalled_result_t;
static void *measure_stalled_receive(void *opaque) {
  stalled_result_t *result = opaque;
  struct timespec begin, end;
  CHECK(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &begin) == 0);
  char byte;
  result->result = ftp_session_recv_data(&session, &byte, 1);
  CHECK(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &end) == 0);
  result->cpu_ns = (uint64_t)(end.tv_sec - begin.tv_sec) * 1000000000U +
                    (uint64_t)end.tv_nsec - (uint64_t)begin.tv_nsec;
  return NULL;
}
static void test_pipelined_control_does_not_spin(void) {
  setup(); block_mode(); passive("2 4", 2);
  send_exact(control_peer, "NOOP\r\n", 6);
  stalled_result_t result = {0, 0}; pthread_t thread;
  CHECK(pthread_create(&thread, NULL, measure_stalled_receive, &result) == 0);
  struct timespec pause = {0, 150000000};
  CHECK(nanosleep(&pause, NULL) == 0);
  for (unsigned i = 0; i < count; i++) send_exact(clients[i], "\100\0\0", 3);
  CHECK(pthread_join(thread, NULL) == 0);
  CHECK(result.result == 0);
  CHECK(result.cpu_ns < 50000000U);
  CHECK(ftp_session_finish_data_transfer(&session, 0, 1) == FTP_OK);
  cleanup();
}
#define LARGE_SIZE (3U * 1024U * 1024U + 19U)
static unsigned char pattern(size_t offset) { return (unsigned char)((offset * 17U + 31U) % 251U); }
typedef struct { unsigned index; size_t total; int uploading; } peer_job_t;
static void *large_peer(void *opaque) {
  peer_job_t *job = opaque;
  unsigned char data[65535];
  size_t local = 0;
  if (job->uploading) {
    /* Frame boundaries deliberately cross stripes: 65535 then 65535 ... */
    for (;;) {
      size_t n = 0;
      while (n < sizeof(data)) {
        size_t at = ((local + n) / 65536U * count + job->index) * 65536U +
                    (local + n) % 65536U;
        if (at >= LARGE_SIZE) break;
        data[n++] = pattern(at);
      }
      if (n == 0) break;
      unsigned char header[3] = {0, (unsigned char)(n >> 8), (unsigned char)n};
      send_exact(clients[job->index], header, 3);
      send_exact(clients[job->index], data, n);
      local += n;
    }
    send_exact(clients[job->index], "\100\0\0", 3);
  } else {
    for (;;) {
      unsigned char header[3]; read_exact(clients[job->index], header, 3);
      CHECK(header[0] == 0 || header[0] == 64);
      size_t n = ((size_t)header[1] << 8) | header[2];
      read_exact(clients[job->index], data, n);
      for (size_t i = 0; i < n; i++) {
        size_t at = ((local + i) / 65536U * count + job->index) * 65536U +
                    (local + i) % 65536U;
        CHECK(at < LARGE_SIZE && data[i] == pattern(at));
      }
      local += n;
      if (header[0] == 64) break;
    }
  }
  job->total = local;
  return NULL;
}
static void test_large_transfer_and_cross_stripe_frames(void) {
  for (int uploading = 0; uploading <= 1; uploading++) {
    setup(); block_mode(); passive("4 65536", 4);
    peer_job_t jobs[4]; pthread_t threads[4];
    for (unsigned i = 0; i < 4; i++) {
      jobs[i] = (peer_job_t){i, 0, uploading};
      CHECK(pthread_create(&threads[i], NULL, large_peer, &jobs[i]) == 0);
    }
    size_t buffer_size = uploading ? (size_t)FTP_BUFFER_SIZE : 8191U;
    unsigned char *buffer = malloc(buffer_size); CHECK(buffer != NULL);
    size_t total = 0;
    while (total < LARGE_SIZE) {
      size_t n = LARGE_SIZE - total;
      if (n > buffer_size) n = buffer_size;
      if (uploading) {
        ssize_t got = ftp_session_recv_data(&session, buffer, n);
        /* Bulk upload reads must not expose 65535+1 MODE B fragments or
         * socket stripe boundaries to the disk writer. */
        CHECK(got == (ssize_t)n);
        for (size_t i = 0; i < (size_t)got; i++) CHECK(buffer[i] == pattern(total + i));
        total += (size_t)got;
      } else {
        for (size_t i = 0; i < n; i++) buffer[i] = pattern(total + i);
        CHECK(ftp_session_send_data(&session, buffer, n) == (ssize_t)n);
        total += n;
      }
    }
    if (uploading) CHECK(ftp_session_recv_data(&session, buffer, buffer_size) == 0);
    CHECK(ftp_session_finish_data_transfer(&session, !uploading, 1) == FTP_OK);
    size_t peer_total = 0;
    for (unsigned i = 0; i < 4; i++) {
      CHECK(pthread_join(threads[i], NULL) == 0); peer_total += jobs[i].total;
    }
    CHECK(peer_total == LARGE_SIZE);
    free(buffer);
    cleanup();
  }
}
static void test_tiny_stripes_preserve_upload_fifo(void) {
  setup(); block_mode(); passive("2 1", 2);
  unsigned char frame[259] = {64, 1, 0};
  for (unsigned i = 0; i < 2; i++) {
    for (size_t j = 0; j < 256; j++) frame[j + 3] = pattern(j * 2U + i);
    send_exact(clients[i], frame, sizeof(frame));
  }
  CHECK(cmd_STOR(&session, "fifo") == FTP_OK); expect(150); expect(250);
  char path[256]; (void)snprintf(path, sizeof(path), "%s/fifo", root);
  int fd = open(path, O_RDONLY); CHECK(fd >= 0);
  unsigned char data[513]; CHECK(read(fd, data, sizeof(data)) == 512); close(fd);
  for (size_t i = 0; i < 512; i++) CHECK(data[i] == pattern(i));
  CHECK(unlink(path) == 0);
  cleanup();
}
static void test_cancel_cleanup_does_not_wait_for_socket_linger(void) {
  setup(); block_mode(); passive("1 4", 1);
  int small = 4096;
  CHECK(setsockopt(session.mc.fd[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof(small)) == 0);
  CHECK(setsockopt(clients[0], SOL_SOCKET, SO_RCVBUF, &small, sizeof(small)) == 0);
  unsigned char data[65536] = {0};
  for (;;) {
    ssize_t n = send(session.mc.fd[0], data, sizeof(data), 0);
    if (n < 0) { CHECK(errno == EAGAIN || errno == EWOULDBLOCK); break; }
    CHECK(n > 0);
  }
  struct timespec begin, end;
  CHECK(clock_gettime(CLOCK_MONOTONIC, &begin) == 0);
  CHECK(ftp_session_finish_data_transfer(&session, 1, 0) != FTP_OK);
  CHECK(clock_gettime(CLOCK_MONOTONIC, &end) == 0);
  uint64_t elapsed = (uint64_t)(end.tv_sec - begin.tv_sec) * 1000000000U +
                     (uint64_t)end.tv_nsec - (uint64_t)begin.tv_nsec;
  CHECK(elapsed < 800000000U);
  cleanup();
}
static void test_ordinary_single_connection_block_mode(void) {
  setup(); block_mode();
  CHECK(cmd_EPSV(&session, NULL) == FTP_OK);
  char line[512]; CHECK(reply(line, sizeof(line)) == 229);
  char *start = strstr(line, "(|||"); CHECK(start != NULL);
  count = 1; clients[0] = connect_port((uint16_t)strtoul(start + 4, NULL, 10));
  CHECK(ftp_session_open_data_connection(&session) == FTP_OK);
  send_exact(clients[0], "\300\0\3abc", 6); /* EOF+EOR allowed outside MC. */
  char out[4]; CHECK(ftp_session_recv_data(&session, out, sizeof(out)) == 3);
  CHECK(memcmp(out, "abc", 3) == 0);
  CHECK(ftp_session_recv_data(&session, out, sizeof(out)) == 0);
  CHECK(ftp_session_finish_data_transfer(&session, 0, 1) == FTP_OK);
  CHECK(ftp_session_open_data_connection(&session) == FTP_OK);
  CHECK(ftp_session_send_data(&session, "x", 1) == 1);
  CHECK(ftp_session_finish_data_transfer(&session, 1, 1) == FTP_OK);
  unsigned char wire[7]; read_exact(clients[0], wire, sizeof(wire));
  CHECK(memcmp(wire, "\0\0\1x\100\0\0", 7) == 0);
  cleanup();
}
int main(void) {
  alarm(30); /* Bound deadlock regressions in the FIFO/upload path. */
  (void)snprintf(root, sizeof(root), "/tmp/zftpd-mc-XXXXXX");
  CHECK(mkdtemp(root) != NULL);
  test_negotiation_and_active_peer();
  test_stream_split_calls();
  test_block_persistent_empty_and_phase_reset();
  test_frames_cross_stripes_and_partial_reads();
  test_receive_coalesces_stripes_frames_and_short_tail();
  test_coalesced_prefix_precedes_later_frame_error();
  test_bad_frames_and_extra_tail();
  test_restart_survives_data_negotiation();
  test_upload_download_append_resume_and_listing();
  test_failed_resume_has_ordered_prefix_and_426();
  test_control_disconnect_cancels_wait();
  test_pipelined_control_does_not_spin();
  test_large_transfer_and_cross_stripe_frames();
  test_tiny_stripes_preserve_upload_fifo();
  test_cancel_cleanup_does_not_wait_for_socket_linger();
  test_ordinary_single_connection_block_mode();
  CHECK(rmdir(root) == 0);
  puts("mc tests passed");
  return 0;
}
