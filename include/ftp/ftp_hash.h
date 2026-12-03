#ifndef FTP_HASH_H
#define FTP_HASH_H

#include "ftp_types.h"

/* Hash the entire raw regular file, independently of TYPE and REST. */
ftp_error_t cmd_HASH(ftp_session_t *session, const char *args);
ftp_error_t cmd_XSHA256(ftp_session_t *session, const char *args);

#endif
