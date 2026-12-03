/* Protocol regressions use real handlers, files and a local control socket. */
#include "ftp_commands.h"
#include "ftp_protocol.h"
#include "ftp_session.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); return 1; } } while (0)

static int call(ftp_session_t *session, int peer, const char *name,
                const char *args, const char *expected) {
  const ftp_command_entry_t *entry = ftp_find_command(name);
  CHECK(entry != NULL);
  CHECK(entry->handler(session, args) == FTP_OK);
  char reply[2048];
  ssize_t n = recv(peer, reply, sizeof(reply) - 1U, 0);
  CHECK(n > 0);
  reply[(size_t)n] = '\0';
  if (strcmp(reply, expected) != 0) {
    fprintf(stderr, "reply=%s expected=%s\n", reply, expected);
    return 1;
  }
  return 0;
}

static int file(const char *path, const void *bytes, size_t size) {
  FILE *out = fopen(path, "wb");
  CHECK(out != NULL);
  CHECK(fwrite(bytes, 1U, size, out) == size);
  CHECK(fclose(out) == 0);
  return 0;
}

int main(void) {
  CHECK(ftp_find_command("HASH") != NULL);
  CHECK(ftp_find_command("XSHA256") != NULL);
  char root[] = "/tmp/zftpd-hash-XXXXXX";
  CHECK(mkdtemp(root) != NULL);
  int sockets[2];
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
  struct sockaddr_in address = {.sin_family = AF_INET};
  ftp_session_t session;
  CHECK(ftp_session_init(&session, sockets[0], &address, 101U, root) == FTP_OK);
  session.authenticated = 1U;
  session.restart_offset = 7;
  session.transfer_type = FTP_TYPE_ASCII;
  session.last_activity = 1;
  char path[FTP_PATH_MAX];
  CHECK(snprintf(path, sizeof(path), "%s/with spaces.bin", root) > 0);
  const char *empty = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
  const char *abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
  char expected[256];
  CHECK(file(path, "abc", 3U) == 0);
  (void)snprintf(expected, sizeof(expected), "213 SHA-256 0-2 %s with spaces.bin\r\n", abc);
  CHECK(call(&session, sockets[1], "HASH", "with spaces.bin", expected) == 0);
  CHECK(session.last_activity > 1);
  (void)snprintf(expected, sizeof(expected), "250 %s\r\n", abc);
  CHECK(call(&session, sockets[1], "XSHA256", "with spaces.bin", expected) == 0);
  (void)snprintf(expected, sizeof(expected), "213 SHA-256 0-2 %s ./with spaces.bin\r\n", abc);
  CHECK(call(&session, sockets[1], "HASH", "./with spaces.bin", expected) == 0);
  CHECK(session.restart_offset == 7 && session.transfer_type == FTP_TYPE_ASCII);
  CHECK(file(path, "", 0U) == 0);
  (void)snprintf(expected, sizeof(expected), "213 SHA-256 0-0 %s with spaces.bin\r\n", empty);
  CHECK(call(&session, sockets[1], "HASH", "with spaces.bin", expected) == 0);
  CHECK(call(&session, sockets[1], "HASH", NULL, "501 HASH requires a path.\r\n") == 0);
  CHECK(call(&session, sockets[1], "HASH", "absent", "550 Cannot hash this file.\r\n") == 0);
  CHECK(call(&session, sockets[1], "HASH", root, "550 Cannot hash this file.\r\n") == 0);
  CHECK(call(&session, sockets[1], "HASH", "/etc/passwd", "550 Invalid path.\r\n") == 0);
  CHECK(call(&session, sockets[1], "OPTS", "HASH", "200 SHA-256\r\n") == 0);
  CHECK(call(&session, sockets[1], "OPTS", "HASH sha-256", "200 SHA-256\r\n") == 0);
  CHECK(call(&session, sockets[1], "OPTS", "HASH MD5", "504 Only SHA-256 is supported.\r\n") == 0);
  /* Padding boundaries and the 64KiB read boundary catch buffering mistakes. */
  static const struct { size_t size; const char *hex; } vectors[] = {
    {55U, "463eb28e72f82e0a96c0a4cc53690c571281131f672aa229e0d45ae59b598b59"},
    {56U, "da2ae4d6b36748f2a318f23e7ab1dfdf45acdc9d049bd80e59de82a60895f562"},
    {63U, "29af2686fd53374a36b0846694cc342177e428d1647515f078784d69cdb9e488"},
    {64U, "fdeab9acf3710362bd2658cdc9a29e8f9c757fcf9811603a8c447cd1d9151108"},
    {65U, "4bfd2c8b6f1eec7a2afeb48b934ee4b2694182027e6d0fc075074f2fabb31781"},
    {65535U, "5f1bf999bcba5e05d4c34a13710d2e4bff005877874dcce49ac87af61076231e"},
    {65536U, "7daca2095d0438260fa849183dfc67faa459fdf4936e1bc91eec6b281b27e4c2"},
    {65537U, "2deb0bd2129a9d3aed91e3cff58b3993752be549642890a3e853ec1065f9b617"}
  };
  unsigned char *data = malloc(1000000U);
  CHECK(data != NULL);
  for (size_t i = 0U; i < 65537U; ++i) data[i] = (unsigned char)(i % 256U);
  for (size_t i = 0U; i < sizeof(vectors)/sizeof(vectors[0]); ++i) {
    CHECK(file(path, data, vectors[i].size) == 0);
    (void)snprintf(expected, sizeof(expected), "213 SHA-256 0-%zu %s with spaces.bin\r\n",
                   vectors[i].size - 1U, vectors[i].hex);
    CHECK(call(&session, sockets[1], "HASH", "with spaces.bin", expected) == 0);
  }
  memset(data, 'a', 1000000U);
  CHECK(file(path, data, 1000000U) == 0);
  CHECK(call(&session, sockets[1], "XSHA256", "with spaces.bin",
    "250 cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0\r\n") == 0);
  free(data);
  static const unsigned char self[] = {0x4f,0x15,0x3d,0x1d,0,0xff,'\r','\n',0x80,
                                      'S','E','L','F',0,'b','i','n','a','r','y'};
  CHECK(file(path, self, sizeof(self)) == 0);
  CHECK(call(&session, sockets[1], "XSHA256", "with spaces.bin",
    "250 990f31e8d783b1e6a74a8a691481c8d9d9c97b66a4367e2898acdbaa534f5b09\r\n") == 0);
  CHECK(call(&session, sockets[1], "XSHA256", "", "501 XSHA256 requires a path.\r\n") == 0);
  CHECK(session.restart_offset == 7 && session.transfer_type == FTP_TYPE_ASCII);
  CHECK(unlink(path) == 0);
  CHECK(mkfifo(path, 0600) == 0);
  CHECK(call(&session, sockets[1], "HASH", "with spaces.bin", "550 Cannot hash this file.\r\n") == 0);
  CHECK(unlink(path) == 0);
  CHECK(symlink("/etc/passwd", path) == 0);
  CHECK(call(&session, sockets[1], "HASH", "with spaces.bin", "550 Invalid path.\r\n") == 0);
  CHECK(unlink(path) == 0);
  ftp_session_cleanup(&session);
  CHECK(close(sockets[1]) == 0);
  CHECK(rmdir(root) == 0);
  puts("test_hash: ok");
  return 0;
}
