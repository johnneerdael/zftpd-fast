/* SPDX-License-Identifier: MIT */
#ifndef FTP_MC_H
#define FTP_MC_H
#include "ftp_types.h"

/* FTPMC is a logical stream striped over independently ordered TCP streams.
 * MODE B framing belongs to each TCP stream, not to the aggregate stream. */
void ftp_mc_init(ftp_session_t *session);
void ftp_mc_close(ftp_session_t *session);
/* Replace negotiated endpoints without consuming a pending REST marker. */
void ftp_session_reset_data_connection(ftp_session_t *session);
ftp_error_t ftp_cmd_opts_mc(ftp_session_t *session, const char *args);
ftp_error_t ftp_cmd_mpsv(ftp_session_t *session, const char *args);
ftp_error_t ftp_cmd_mprt(ftp_session_t *session, const char *args);
int ftp_mc_uses_transport(const ftp_session_t *session);
ftp_error_t ftp_mc_open(ftp_session_t *session);
ssize_t ftp_mc_send(ftp_session_t *session, const void *buffer, size_t length);
ssize_t ftp_mc_recv(ftp_session_t *session, void *buffer, size_t length);
ftp_error_t ftp_session_finish_data_transfer(ftp_session_t *session,
                                             int sending, int success);
ftp_reply_code_t ftp_session_transfer_complete_code(const ftp_session_t *session);
#endif
