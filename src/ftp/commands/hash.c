/* Whole-file SHA-256 verification; intentionally bypasses SELF/VFS transforms. */
#include "ftp_hash.h"
#include "ftp_path.h"
#include "ftp_session.h"
#include "ftp_sha256.h"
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

#define HASH_READ_SIZE (64U * 1024U)

static void hash_mark_active(ftp_session_t *session) {
  time_t now = time(NULL);
  if (now != (time_t)-1)
    session->last_activity = now;
}

static int hash_same_file(const struct stat *a, const struct stat *b) {
  if (a->st_dev != b->st_dev || a->st_ino != b->st_ino ||
      a->st_mode != b->st_mode || a->st_size != b->st_size ||
      a->st_mtime != b->st_mtime || a->st_ctime != b->st_ctime) {
    return 0;
  }
#if defined(__APPLE__)
  return a->st_mtimespec.tv_nsec == b->st_mtimespec.tv_nsec &&
         a->st_ctimespec.tv_nsec == b->st_ctimespec.tv_nsec;
#else
  return a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
         a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
#endif
}

/* Peek only: pipelined control commands must remain available to the parser. */
static int hash_cancelled(ftp_session_t *session) {
  if (atomic_load(&session->state) == FTP_STATE_TERMINATING || session->ctrl_fd < 0)
    return 1;
  struct pollfd control = {.fd = session->ctrl_fd, .events = POLLIN};
  int ready = poll(&control, 1U, 0);
  if (ready < 0)
    return errno != EINTR;
  if (ready == 0)
    return 0;
  if ((control.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
    return 1;
  if ((control.revents & POLLIN) != 0) {
    char byte;
    ssize_t n = recv(session->ctrl_fd, &byte, 1U, MSG_PEEK | MSG_DONTWAIT);
    return n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK);
  }
  return 0;
}

static ftp_error_t hash_file(ftp_session_t *session, const char *args, int legacy) {
  if (session == NULL)
    return FTP_ERR_INVALID_PARAM;
  if (args == NULL || args[0] == '\0')
    return ftp_session_send_reply(session, FTP_REPLY_501_SYNTAX_ARGS,
      legacy ? "XSHA256 requires a path." : "HASH requires a path.");
  char resolved[FTP_PATH_MAX];
  if (ftp_path_resolve(session, args, resolved, sizeof(resolved)) != FTP_OK)
    return ftp_session_send_reply(session, FTP_REPLY_550_FILE_ERROR, "Invalid path.");

  struct stat before, opened, after, named;
  if (stat(resolved, &before) != 0 || !S_ISREG(before.st_mode) || before.st_size < 0)
    return ftp_session_send_reply(session, FTP_REPLY_550_FILE_ERROR, "Cannot hash this file.");

  /* A regular file can be replaced by a FIFO between stat and open. */
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  int fd = open(resolved, flags);
  if (fd < 0)
    return ftp_session_send_reply(session, FTP_REPLY_550_FILE_ERROR, "Cannot hash this file.");

  ftp_reply_code_t code = FTP_REPLY_550_FILE_ERROR;
  const char *message = "Cannot hash this file.";
  unsigned char *buffer = NULL;
  ftp_error_t result = FTP_OK;
  if (fstat(fd, &opened) != 0 || !S_ISREG(opened.st_mode))
    goto done;
  code = FTP_REPLY_450_FILE_UNAVAILABLE;
  message = "File changed while hashing.";
  if (!hash_same_file(&before, &opened))
    goto done;
  buffer = malloc(HASH_READ_SIZE);
  if (buffer == NULL) {
    code = FTP_REPLY_550_FILE_ERROR;
    message = "Cannot hash this file.";
    goto done;
  }
  ftp_sha256_t digest;
  ftp_sha256_init(&digest);
  uint64_t total = 0U;
  for (;;) {
    if (hash_cancelled(session)) {
      result = FTP_ERR_CANCELLED;
      goto done;
    }
    ssize_t n = read(fd, buffer, HASH_READ_SIZE);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      code = FTP_REPLY_550_FILE_ERROR;
      message = "Cannot hash this file.";
      goto done;
    }
    /* A large hash is active work, so it must not exhaust the idle timeout. */
    hash_mark_active(session);
    if (n == 0)
      break;
    if ((uint64_t)n > (uint64_t)opened.st_size - total)
      goto done;
    total += (uint64_t)n;
    ftp_sha256_update(&digest, buffer, (size_t)n);
  }
  if (total != (uint64_t)opened.st_size || fstat(fd, &after) != 0 ||
      !hash_same_file(&opened, &after))
    goto done;
  /* Resolve again to also notice retargeted symlinks in the original path. */
  char current[FTP_PATH_MAX];
  if (ftp_path_resolve(session, args, current, sizeof(current)) != FTP_OK ||
      strcmp(resolved, current) != 0 || stat(current, &named) != 0 ||
      !hash_same_file(&opened, &named))
    goto done;
  if (hash_cancelled(session)) {
    result = FTP_ERR_CANCELLED;
    goto done;
  }
  hash_mark_active(session);
  char hex[65];
  ftp_sha256_hex(&digest, hex);
  char reply[FTP_PATH_MAX + 128U];
  if (legacy) {
    (void)snprintf(reply, sizeof(reply), "%s", hex);
    code = FTP_REPLY_250_FILE_ACTION_OK;
  } else {
    (void)snprintf(reply, sizeof(reply), "SHA-256 0-%llu %s %s",
                   (unsigned long long)(total == 0U ? 0U : total - 1U), hex, args);
    code = FTP_REPLY_213_FILE_STATUS;
  }
  free(buffer);
  (void)close(fd);
  return ftp_session_send_reply(session, code, reply);

done:
  free(buffer);
  (void)close(fd);
  return result != FTP_OK ? result : ftp_session_send_reply(session, code, message);
}

ftp_error_t cmd_HASH(ftp_session_t *session, const char *args) {
  return hash_file(session, args, 0);
}

ftp_error_t cmd_XSHA256(ftp_session_t *session, const char *args) {
  return hash_file(session, args, 1);
}
