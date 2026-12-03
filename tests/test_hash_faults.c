/* Inject syscall faults around the real hashing handler, files and socket.
 * Source inclusion keeps wrappers local to this test, without production hooks.
 */
#include "ftp_hash.h"
#include "ftp_path.h"
#include "ftp_session.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define REQUIRE(x) do { if (!(x)) { perror(#x); abort(); } } while (0)
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); return 1; } } while (0)
enum fault { NONE, INTERRUPT, READ_ERROR, EARLY_EOF, GROW, SHRINK,
             REWRITE, REPLACE, UNLINK, CTIME_ONLY, STAT_ERROR, NO_MEMORY,
             TERMINATE, DISCONNECT, OPEN_MISMATCH, FIRST_STAT_ERROR, FIFO_SWAP };
static enum fault active;
static unsigned int reads, stats;
static char fixture[FTP_PATH_MAX];
static ftp_session_t *active_session;
static int active_peer;
static time_t clock_value;

static ssize_t fault_read(int fd, void *buffer, size_t count) {
  ++reads;
  if (active == NONE && reads == 2U)
    REQUIRE(active_session->last_activity == 123456);
  if (reads == 1U && active == INTERRUPT) { errno = EINTR; return -1; }
  if (reads == 2U && active == READ_ERROR) { errno = EIO; return -1; }
  if (reads == 1U && active == EARLY_EOF) return 0;
  /* Force multiple reads even for the short fixture. */
  if (count > 2U) count = 2U;
  ssize_t n = read(fd, buffer, count);
  if (reads == 1U) {
    int out = -1;
    switch (active) {
    case GROW:
      out = open(fixture, O_WRONLY | O_APPEND);
      REQUIRE(out >= 0);
      REQUIRE(write(out, "z", 1U) == 1); REQUIRE(close(out) == 0);
      break;
    case SHRINK:
      REQUIRE(truncate(fixture, 0) == 0);
      break;
    case REWRITE: {
      out = open(fixture, O_WRONLY);
      REQUIRE(out >= 0);
      {
        REQUIRE(write(out, "xyz", 3U) == 3);
        struct timespec times[2] = {{12345, 0}, {12345, 0}};
        REQUIRE(futimens(out, times) == 0);
        (void)close(out);
      }
      break;
    }
    case REPLACE:
      REQUIRE(unlink(fixture) == 0);
      out = open(fixture, O_CREAT | O_WRONLY, 0600);
      REQUIRE(out >= 0);
      REQUIRE(write(out, "abc", 3U) == 3); REQUIRE(close(out) == 0);
      break;
    case UNLINK: REQUIRE(unlink(fixture) == 0); break;
    case TERMINATE: atomic_store(&active_session->state, FTP_STATE_TERMINATING); break;
    case DISCONNECT: (void)shutdown(active_peer, SHUT_RDWR); break;
    default: break;
    }
  }
  return n;
}

static int fault_fstat(int fd, struct stat *st) {
  ++stats;
  if (stats == 1U && active == FIRST_STAT_ERROR) { errno = EIO; return -1; }
  if (stats == 2U && active == STAT_ERROR) { errno = EIO; return -1; }
  int result = fstat(fd, st);
  if (stats == 2U && (active == NONE || active == INTERRUPT))
    clock_value = 223456; /* Time passes during final metadata validation. */
  if (result == 0 && stats == 1U && active == OPEN_MISMATCH)
    st->st_ino ^= 1U;
  if (result == 0 && stats == 2U && active == CTIME_ONLY) {
#if defined(__APPLE__)
    st->st_ctimespec.tv_nsec = st->st_ctimespec.tv_nsec == 0 ? 1 : 0;
#else
    st->st_ctim.tv_nsec = st->st_ctim.tv_nsec == 0 ? 1 : 0;
#endif
  }
  return result;
}

static int fault_open(const char *path, int flags) {
  if (active == FIFO_SWAP) {
    (void)unlink(path);
    if (mkfifo(path, 0600) != 0) return -1;
  }
  return open(path, flags);
}

static void *fault_malloc(size_t size) {
  return active == NO_MEMORY ? NULL : malloc(size);
}

static time_t fault_time(time_t *out) {
  time_t now = clock_value++;
  if (out != NULL) *out = now;
  return now;
}

ftp_error_t fault_cmd_HASH(ftp_session_t *session, const char *args);
ftp_error_t fault_cmd_XSHA256(ftp_session_t *session, const char *args);
#define read fault_read
#define fstat fault_fstat
#define malloc fault_malloc
#define open fault_open
#define time fault_time
#define cmd_HASH fault_cmd_HASH
#define cmd_XSHA256 fault_cmd_XSHA256
#include "../src/ftp/commands/hash.c"
#undef read
#undef fstat
#undef malloc
#undef open
#undef time
#undef cmd_HASH
#undef cmd_XSHA256

static int exercise(enum fault scenario, const char *expected) {
  active = scenario;
  reads = 0U;
  stats = 0U;
  clock_value = 123456;
  int out = open(fixture, O_CREAT | O_WRONLY | O_TRUNC, 0600);
  CHECK(out >= 0);
  CHECK(write(out, "abc", 3U) == 3);
  CHECK(close(out) == 0);
  int sockets[2];
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
  struct sockaddr_in address = {.sin_family = AF_INET};
  ftp_session_t session;
  char root[FTP_PATH_MAX];
  CHECK(ftp_path_dirname(fixture, root, sizeof(root)) == FTP_OK);
  CHECK(ftp_session_init(&session, sockets[0], &address, 102U, root) == FTP_OK);
  active_session = &session;
  active_peer = sockets[1];
  session.restart_offset = 123;
  session.transfer_type = FTP_TYPE_ASCII;
  session.transfer_mode = FTP_MODE_STREAM;
  session.last_activity = 1;
  ftp_error_t result = fault_cmd_HASH(&session, "fixture");
  CHECK(session.restart_offset == 123 && session.transfer_type == FTP_TYPE_ASCII &&
        session.transfer_mode == FTP_MODE_STREAM);
  char reply[256];
  ssize_t n = recv(sockets[1], reply, sizeof(reply) - 1U, MSG_DONTWAIT);
  if (expected == NULL) {
    CHECK(result == FTP_ERR_CANCELLED);
    CHECK(n <= 0);
  } else {
    CHECK(result == FTP_OK);
    if (scenario == NONE || scenario == INTERRUPT)
      CHECK(session.last_activity == 223456);
    CHECK(n > 0);
    reply[(size_t)n] = '\0';
    if (strcmp(reply, expected) != 0) {
      fprintf(stderr, "scenario %d: %s expected %s", (int)scenario, reply, expected);
      return 1;
    }
  }
  ftp_session_cleanup(&session);
  CHECK(close(sockets[1]) == 0);
  if (scenario == FIFO_SWAP) CHECK(unlink(fixture) == 0);
  return 0;
}

int main(void) {
  (void)alarm(10U); /* A regression that blocks opening a FIFO fails promptly. */
  char root[] = "/tmp/zftpd-hash-faults-XXXXXX";
  CHECK(mkdtemp(root) != NULL);
  CHECK(snprintf(fixture, sizeof(fixture), "%s/fixture", root) > 0);
  const char *abc = "213 SHA-256 0-2 ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad fixture\r\n";
  CHECK(exercise(NONE, abc) == 0);
  CHECK(exercise(INTERRUPT, abc) == 0);
  CHECK(exercise(READ_ERROR, "550 Cannot hash this file.\r\n") == 0);
  CHECK(exercise(NO_MEMORY, "550 Cannot hash this file.\r\n") == 0);
  CHECK(exercise(FIRST_STAT_ERROR, "550 Cannot hash this file.\r\n") == 0);
  CHECK(exercise(FIFO_SWAP, "550 Cannot hash this file.\r\n") == 0);
  static const enum fault changes[] = {EARLY_EOF, GROW, SHRINK, REWRITE,
                                      REPLACE, UNLINK, CTIME_ONLY, STAT_ERROR,
                                      OPEN_MISMATCH};
  for (size_t i = 0U; i < sizeof(changes)/sizeof(changes[0]); ++i)
    CHECK(exercise(changes[i], "450 File changed while hashing.\r\n") == 0);
  CHECK(exercise(TERMINATE, NULL) == 0);
  CHECK(exercise(DISCONNECT, NULL) == 0);
  CHECK(unlink(fixture) == 0);
  CHECK(rmdir(root) == 0);
  puts("test_hash_faults: ok");
  return 0;
}
