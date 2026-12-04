/* SPDX-License-Identifier: MIT
 * Clean implementation of the public FTPMC wire protocol and RFC 959 MODE B.
 * No foreign server implementation is used here. Memory is independent of
 * transfer size: the receiver exposes only the next contiguous logical bytes.
 */
#include "ftp_mc.h"
#include "ftp_session.h"
#include "pal_network.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>

static unsigned connection_count(const ftp_session_t *s) {
  return s->mc.selected != 0U ? s->mc.count : 1U;
}
static int connection_fd(const ftp_session_t *s, unsigned index) {
  return s->mc.selected != 0U ? s->mc.fd[index] : s->data_fd;
}
static void reset_phase(ftp_session_t *s) {
  s->mc.cursor = 0;
  s->mc.stripe_offset = 0;
  memset(s->mc.frame_left, 0, sizeof(s->mc.frame_left));
  memset(s->mc.frame_eof, 0, sizeof(s->mc.frame_eof));
  memset(s->mc.eof, 0, sizeof(s->mc.eof));
  s->mc.receive_done = 0;
  s->mc.failed = 0;
}
void ftp_mc_init(ftp_session_t *s) {
  memset(&s->mc, 0, sizeof(s->mc));
  s->mc.count = 1U;
  s->mc.stripe_size = FTP_MC_MAX_STRIPE_SIZE;
  for (unsigned i = 0; i < FTP_MC_MAX_CONNECTIONS; i++) {
    s->mc.fd[i] = -1;
    s->mc.listener[i] = -1;
  }
}
static void disable_linger(int fd) {
  if (fd >= 0) {
    struct linger linger = {0, 0};
    (void)PAL_SETSOCKOPT(fd, SOL_SOCKET, SO_LINGER, &linger, sizeof(linger));
  }
}
void ftp_mc_close(ftp_session_t *s) {
  if (s == NULL) return;
  int cancelling = s->mc.failed != 0 ||
                   atomic_load(&s->state) == FTP_STATE_TERMINATING;
  /* Keep normal successful stream draining, but cancellation cannot spend
   * sixteen successive SO_LINGER periods waiting for non-reading peers. */
  if (cancelling) disable_linger(s->data_fd);
  for (unsigned i = 0; i < FTP_MC_MAX_CONNECTIONS; i++) {
    if (s->mc.fd[i] >= 0) {
      if (cancelling) disable_linger(s->mc.fd[i]);
      PAL_CLOSE(s->mc.fd[i]);
      s->mc.fd[i] = -1;
    }
    if (s->mc.listener[i] >= 0) {
      PAL_CLOSE(s->mc.listener[i]);
      s->mc.listener[i] = -1;
    }
  }
  s->mc.selected = 0;
  reset_phase(s);
}
void ftp_session_reset_data_connection(ftp_session_t *s) {
  off_t restart = s->restart_offset;
  ftp_session_close_data_connection(s);
  s->restart_offset = restart;
}
int ftp_mc_uses_transport(const ftp_session_t *s) {
  return s->mc.selected != 0U || s->transfer_mode == FTP_MODE_BLOCK;
}

/* Nonblocking I/O plus short select intervals make shutdown/cancellation
 * observable even when one stripe's peer stops making progress. */
static uint64_t now_ms(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
  return (uint64_t)ts.tv_sec * 1000U + (uint64_t)ts.tv_nsec / 1000000U;
}
static int wait_ready(ftp_session_t *s, int fd, int writing,
                       uint32_t timeout_ms) {
  if (fd < 0 || fd >= FD_SETSIZE) { errno = EBADF; return -1; }
  uint64_t start = now_ms();
  int control_pending = 0;
  for (;;) {
    if (atomic_load(&s->state) == FTP_STATE_TERMINATING ||
        (s->server_ctx != NULL && atomic_load(&s->server_ctx->running) == 0)) {
      errno = ECANCELED;
      return -1;
    }
    uint64_t elapsed = now_ms() - start;
    if (elapsed >= timeout_ms) { errno = ETIMEDOUT; return -1; }
    uint32_t slice = timeout_ms - (uint32_t)elapsed;
    if (slice > 100U) slice = 100U;
    struct timeval tv = {(time_t)(slice / 1000U),
                         (suseconds_t)((slice % 1000U) * 1000U)};
    fd_set readfds, writefds;
    FD_ZERO(&readfds); FD_ZERO(&writefds);
    FD_SET(fd, writing != 0 ? &writefds : &readfds);
    int highest = fd;
    if (!control_pending && s->ctrl_fd >= 0 && s->ctrl_fd < FD_SETSIZE) {
      FD_SET(s->ctrl_fd, &readfds);
      if (s->ctrl_fd > highest) highest = s->ctrl_fd;
    }
    int rc = select(highest + 1, &readfds, &writefds, NULL, &tv);
    if (rc < 0) { if (errno == EINTR) continue; return -1; }
    if (s->ctrl_fd >= 0 && s->ctrl_fd < FD_SETSIZE &&
        (control_pending || FD_ISSET(s->ctrl_fd, &readfds))) {
      char byte;
      ssize_t n = PAL_RECV(s->ctrl_fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
      if (n == 0) { errno = ECANCELED; return -1; }
      /* Leave pipelined commands for the dispatcher, but avoid continuously
       * selecting a readable control socket while its bytes remain queued. */
      if (n > 0) control_pending = 1;
      if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
        return -1;
    }
    if (rc > 0 && FD_ISSET(fd, writing != 0 ? &writefds : &readfds)) return 0;
  }
}
static int prepare_fd(int fd) {
  (void)pal_socket_configure_data(fd);
  int flags = fcntl(fd, F_GETFL, 0);
  return flags >= 0 ? fcntl(fd, F_SETFL, flags | O_NONBLOCK) : -1;
}
static ssize_t read_socket(ftp_session_t *s, int fd, void *buf, size_t len) {
  for (;;) {
    if (wait_ready(s, fd, 0, FTP_DATA_IO_TIMEOUT_MS) != 0) return -1;
    ssize_t n = PAL_RECV(fd, buf, len, 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
      continue;
    return n;
  }
}
static int read_exact(ftp_session_t *s, int fd, void *buf, size_t len) {
  size_t used = 0;
  while (used < len) {
    ssize_t n = read_socket(s, fd, (unsigned char *)buf + used, len - used);
    if (n <= 0) { if (n == 0) errno = EPROTO; return -1; }
    used += (size_t)n;
  }
  return 0;
}
static int write_exact(ftp_session_t *s, int fd, const void *buf, size_t len) {
  size_t used = 0;
  while (used < len) {
    if (wait_ready(s, fd, 1, FTP_DATA_IO_TIMEOUT_MS) != 0) return -1;
#ifdef MSG_NOSIGNAL
    int flags = MSG_NOSIGNAL;
#else
    int flags = 0;
#endif
    ssize_t n = PAL_SEND(fd, (const unsigned char *)buf + used, len - used, flags);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
      continue;
    if (n <= 0) return -1;
    used += (size_t)n;
  }
  return 0;
}
static ftp_error_t syntax(ftp_session_t *s) {
  return ftp_session_send_reply(s, FTP_REPLY_501_SYNTAX_ARGS,
                                "Invalid MC parameters.");
}
static int decimal(const char **at, unsigned long *out) {
  const char *p = *at;
  if (*p < '0' || *p > '9') return -1;
  unsigned long n = 0;
  while (*p >= '0' && *p <= '9') {
    if (n > 100000000UL) return -1;
    n = n * 10UL + (unsigned long)(*p++ - '0');
  }
  *out = n; *at = p;
  return 0;
}
ftp_error_t ftp_cmd_opts_mc(ftp_session_t *s, const char *args) {
  if (s == NULL) return FTP_ERR_INVALID_PARAM;
  if (args == NULL) return syntax(s);
#if FTP_ENABLE_CRYPTO
  if (s->crypto.active != 0U)
    return ftp_session_send_reply(s, FTP_REPLY_503_BAD_SEQUENCE,
                                  "MC is unavailable with XCRYPT.");
#endif
  const char *p = args;
  unsigned long count, stripe;
  if (decimal(&p, &count) != 0 || (*p != ' ' && *p != '\t')) return syntax(s);
  while (*p == ' ' || *p == '\t') p++;
  if (decimal(&p, &stripe) != 0) return syntax(s);
  while (*p == ' ' || *p == '\t') p++;
  if (*p != '\0' || count == 0 || stripe == 0) return syntax(s);
  if (count > FTP_MC_MAX_CONNECTIONS) count = FTP_MC_MAX_CONNECTIONS;
  if (stripe > FTP_MC_MAX_STRIPE_SIZE) stripe = FTP_MC_MAX_STRIPE_SIZE;
  ftp_session_reset_data_connection(s);
  s->mc.count = (unsigned)count;
  s->mc.stripe_size = (size_t)stripe;
  char reply[80];
  (void)snprintf(reply, sizeof(reply), "MC %u %u", s->mc.count,
                 (unsigned)s->mc.stripe_size);
  return ftp_session_send_reply(s, FTP_REPLY_200_OK, reply);
}
ftp_error_t ftp_cmd_mpsv(ftp_session_t *s, const char *args) {
  if (s == NULL) return FTP_ERR_INVALID_PARAM;
  if (args != NULL && *args != '\0') return syntax(s);
#if FTP_ENABLE_CRYPTO
  if (s->crypto.active != 0U)
    return ftp_session_send_reply(s, FTP_REPLY_503_BAD_SEQUENCE,
                                  "MC is unavailable with XCRYPT.");
#endif
  ftp_session_reset_data_connection(s);
  s->mc.selected = 1;
  struct sockaddr_in local;
  socklen_t local_len = sizeof(local);
  memset(&local, 0, sizeof(local));
  if (PAL_GETSOCKNAME(s->ctrl_fd, (struct sockaddr *)&local, &local_len) != 0 ||
      local.sin_family != AF_INET) {
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = PAL_HTONL(INADDR_ANY);
  }
  for (unsigned i = 0; i < s->mc.count; i++) {
    int fd = PAL_SOCKET(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) goto failed;
    s->mc.listener[i] = fd;
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) goto failed;
    (void)pal_socket_set_reuseaddr(fd);
    int rcvbuf = (int)FTP_TCP_RCVBUF;
    (void)PAL_SETSOCKOPT(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
    local.sin_port = 0;
    if (PAL_BIND(fd, (struct sockaddr *)&local, sizeof(local)) != 0 ||
        PAL_LISTEN(fd, 1) != 0) goto failed;
    socklen_t len = sizeof(local);
    if (PAL_GETSOCKNAME(fd, (struct sockaddr *)&local, &len) != 0) goto failed;
    s->mc.port[i] = PAL_NTOHS(local.sin_port);
  }
  char reply[256];
  size_t used = (size_t)snprintf(reply, sizeof(reply),
                                "Entering Multi-Passive Mode (|||");
  for (unsigned i = 0; i < s->mc.count; i++) {
    int n = snprintf(reply + used, sizeof(reply) - used, "%s%u",
                      i != 0U ? "," : "", (unsigned)s->mc.port[i]);
    if (n < 0 || (size_t)n >= sizeof(reply) - used) goto failed;
    used += (size_t)n;
  }
  (void)snprintf(reply + used, sizeof(reply) - used, "|)");
  return ftp_session_send_reply(s, (ftp_reply_code_t)224, reply);
failed:
  ftp_session_close_data_connection(s);
  return ftp_session_send_reply(s, FTP_REPLY_425_CANT_OPEN_DATA,
                                "Cannot create multi-passive listeners.");
}
ftp_error_t ftp_cmd_mprt(ftp_session_t *s, const char *args) {
  if (s == NULL) return FTP_ERR_INVALID_PARAM;
  if (args == NULL) return syntax(s);
#if FTP_ENABLE_CRYPTO
  if (s->crypto.active != 0U)
    return ftp_session_send_reply(s, FTP_REPLY_503_BAD_SEQUENCE,
                                  "MC is unavailable with XCRYPT.");
#endif
  /* EPRT-style delimiters, with the control peer as the only allowed host. */
  char delimiter = *args++;
  if ((unsigned char)delimiter < 33U || (unsigned char)delimiter > 126U ||
      *args++ != '1' || *args++ != delimiter) return syntax(s);
  const char *end = strchr(args, delimiter);
  if (end == NULL || (size_t)(end - args) >= INET_ADDRSTRLEN) return syntax(s);
  char ip[INET_ADDRSTRLEN];
  memcpy(ip, args, (size_t)(end - args)); ip[end - args] = '\0';
  struct in_addr address;
  if (PAL_INET_PTON(AF_INET, ip, &address) != 1 ||
      address.s_addr != s->ctrl_addr.sin_addr.s_addr) return syntax(s);
  args = end + 1;
  uint16_t ports[FTP_MC_MAX_CONNECTIONS];
  for (unsigned i = 0; i < s->mc.count; i++) {
    unsigned long port;
    if (decimal(&args, &port) != 0 || port == 0 || port > 65535) return syntax(s);
    ports[i] = (uint16_t)port;
    if (i + 1U < s->mc.count) { if (*args++ != ',') return syntax(s); }
  }
  if (*args++ != delimiter || *args != '\0') return syntax(s);
  ftp_session_reset_data_connection(s);
  s->mc.selected = 2;
  memcpy(s->mc.port, ports, s->mc.count * sizeof(ports[0]));
  return ftp_session_send_reply(s, FTP_REPLY_200_OK, "MPRT command successful.");
}
ftp_error_t ftp_mc_open(ftp_session_t *s) {
  reset_phase(s);
  if (s->mc.selected == 0U) {
    if (prepare_fd(s->data_fd) != 0) return FTP_ERR_SOCKET_CREATE;
    return FTP_OK;
  }
  if (s->mc.fd[0] >= 0) return FTP_OK; /* persistent MODE B set */
  for (unsigned i = 0; i < s->mc.count; i++) {
    int fd;
    if (s->mc.selected == 1U) {
      uint64_t deadline = now_ms() + FTP_DATA_CONNECT_TIMEOUT_MS;
      for (;;) {
        uint64_t now = now_ms();
        if (now >= deadline) { errno = ETIMEDOUT; goto failed; }
        if (wait_ready(s, s->mc.listener[i], 0, (uint32_t)(deadline - now)) != 0)
          goto failed;
        struct sockaddr_in peer;
        socklen_t len = sizeof(peer);
        fd = PAL_ACCEPT(s->mc.listener[i], (struct sockaddr *)&peer, &len);
        if (fd < 0) {
          if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
          goto failed;
        }
        s->mc.fd[i] = fd;
        if (peer.sin_addr.s_addr != s->ctrl_addr.sin_addr.s_addr) goto failed;
        break;
      }
      s->mc.fd[i] = fd;
      PAL_CLOSE(s->mc.listener[i]); s->mc.listener[i] = -1;
    } else {
      fd = PAL_SOCKET(AF_INET, SOCK_STREAM, 0);
      if (fd < 0) goto failed;
      s->mc.fd[i] = fd;
      if (prepare_fd(fd) != 0) goto failed;
      struct sockaddr_in address = s->ctrl_addr;
      address.sin_port = PAL_HTONS(s->mc.port[i]);
      if (PAL_CONNECT(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        if (errno != EINPROGRESS ||
            wait_ready(s, fd, 1, FTP_DATA_CONNECT_TIMEOUT_MS) != 0) goto failed;
        int error = 0; socklen_t len = sizeof(error);
        if (PAL_GETSOCKOPT(fd, SOL_SOCKET, SO_ERROR, &error, &len) != 0 ||
            error != 0) goto failed;
      }
    }
    if (prepare_fd(fd) != 0) goto failed;
  }
  atomic_store(&s->state, FTP_STATE_TRANSFERRING);
  return FTP_OK;
failed:
  s->mc.failed = 1;
  ftp_session_close_data_connection(s);
  return FTP_ERR_SOCKET_ACCEPT;
}
static void advance(ftp_session_t *s, size_t n) {
  s->mc.stripe_offset += n;
  size_t stripe = s->mc.selected != 0U ? s->mc.stripe_size : FTP_MC_MAX_STRIPE_SIZE;
  if (s->mc.stripe_offset == stripe) {
    s->mc.stripe_offset = 0;
    s->mc.cursor = (s->mc.cursor + 1U) % connection_count(s);
  }
}
ssize_t ftp_mc_send(ftp_session_t *s, const void *buffer, size_t length) {
  size_t used = 0;
  while (used < length) {
    size_t stripe = s->mc.selected != 0U ? s->mc.stripe_size : FTP_MC_MAX_STRIPE_SIZE;
    size_t n = stripe - s->mc.stripe_offset;
    if (n > length - used) n = length - used;
    int fd = connection_fd(s, s->mc.cursor);
    if (s->transfer_mode == FTP_MODE_BLOCK) {
      if (n > 65535U) n = 65535U;
      unsigned char header[3] = {0, (unsigned char)(n >> 8), (unsigned char)n};
      if (write_exact(s, fd, header, sizeof(header)) != 0) goto failed;
    }
    if (write_exact(s, fd, (const unsigned char *)buffer + used, n) != 0)
      goto failed;
    used += n; advance(s, n);
  }
  return (ssize_t)used;
failed:
  s->mc.failed = 1;
  return -1;
}
/* Return payload bytes, zero for explicit EOF, -1 for truncation/invalid frame.
 * A frame may span multiple stripes; its unread payload stays on that socket. */
static ssize_t read_channel(ftp_session_t *s, unsigned i, void *buffer, size_t len) {
  if (s->mc.eof[i] != 0U) return 0;
  int fd = connection_fd(s, i);
  if (s->transfer_mode != FTP_MODE_BLOCK) {
    ssize_t n = read_socket(s, fd, buffer, len);
    if (n == 0) s->mc.eof[i] = 1;
    return n;
  }
  while (s->mc.frame_left[i] == 0) {
    if (s->mc.frame_eof[i] != 0U) { s->mc.eof[i] = 1; return 0; }
    unsigned char header[3];
    if (read_exact(s, fd, header, sizeof(header)) != 0) return -1;
    unsigned char allowed = s->mc.selected != 0U ? 0x40U : 0xc0U;
    if ((header[0] & (unsigned char)~allowed) != 0U) { errno = EPROTO; return -1; }
    s->mc.frame_left[i] = (uint16_t)(((unsigned)header[1] << 8) | header[2]);
    s->mc.frame_eof[i] = (uint8_t)(header[0] & 0x40U);
  }
  if (len > s->mc.frame_left[i]) len = s->mc.frame_left[i];
  ssize_t n = read_socket(s, fd, buffer, len);
  if (n <= 0) { if (n == 0) errno = EPROTO; return -1; }
  s->mc.frame_left[i] = (uint16_t)(s->mc.frame_left[i] - (unsigned)n);
  return n;
}
ssize_t ftp_mc_recv(ftp_session_t *s, void *buffer, size_t length) {
  if (s->mc.failed != 0) {
    /* Intervening disk writes may leave EINTR in errno. A latched transport
     * failure is terminal, so never let upload callers retry it as EINTR. */
    errno = EPROTO;
    return -1;
  }
  if (s->mc.receive_done != 0) return 0;
  size_t used = 0;
  size_t stripe = s->mc.selected != 0U ? s->mc.stripe_size : FTP_MC_MAX_STRIPE_SIZE;
  /* A socket read or MODE B frame can end inside a stripe. Fill the existing
   * caller buffer across these boundaries so disk uploads do bulk writes. */
  while (used < length) {
    size_t nbytes = stripe - s->mc.stripe_offset;
    if (nbytes > length - used) nbytes = length - used;
    ssize_t n = read_channel(s, s->mc.cursor,
                             (unsigned char *)buffer + used, nbytes);
    if (n > 0) {
      advance(s, (size_t)n);
      used += (size_t)n;
      continue;
    }
    if (n < 0) goto failed;
    /* The first short stripe terminates the aggregate. Require all remaining
     * channels to end too; accepting payload here would silently drop a tail. */
    for (unsigned i = 0; i < connection_count(s); i++) {
      unsigned char extra;
      if (read_channel(s, i, &extra, 1) != 0) { errno = EPROTO; goto failed; }
    }
    s->mc.receive_done = 1;
    break;
  }
  return (ssize_t)used;
failed:
  s->mc.failed = 1;
  /* Bytes already read belong to the contiguous prefix. Expose them once,
   * then report the latched failure on the next call instead of losing them. */
  return used != 0U ? (ssize_t)used : -1;
}
ftp_error_t ftp_session_finish_data_transfer(ftp_session_t *s,
                                             int sending, int success) {
  int ok = success && s->mc.failed == 0;
  if (ok && s->transfer_mode == FTP_MODE_BLOCK && sending != 0) {
    const unsigned char eof[3] = {0x40, 0, 0};
    for (unsigned i = 0; i < connection_count(s); i++) {
      if (write_exact(s, connection_fd(s, i), eof, sizeof(eof)) != 0) {
        ok = 0; break;
      }
    }
  }
  if (ok && s->transfer_mode == FTP_MODE_BLOCK) {
    s->restart_offset = 0;
    int expected = FTP_STATE_TRANSFERRING;
    (void)atomic_compare_exchange_strong(
        &s->state, &expected, s->authenticated != 0U ? FTP_STATE_AUTHENTICATED
                                                   : FTP_STATE_CONNECTED);
  } else {
    if (!ok) s->mc.failed = 1;
    ftp_session_close_data_connection(s);
  }
  return ok ? FTP_OK : FTP_ERR_PROTOCOL;
}
ftp_reply_code_t ftp_session_transfer_complete_code(const ftp_session_t *s) {
  return s->transfer_mode == FTP_MODE_BLOCK ? FTP_REPLY_250_FILE_ACTION_OK
                                           : FTP_REPLY_226_TRANSFER_COMPLETE;
}
