/*
 * uc3_038_ftpc.h - the volume ftp: of the Unicard mk3b fw 0.38 (an FTP client, emu_FTPC.c of martin_038 73edc2c).
 *
 * Copyright (C) 2026 Martin Lukasek
 * GPL-3.0-or-later, see LICENSE.
 *
 * The servers are the sections of /unicard/ftp.cfg (HOST, PORT, USER, PASS); paths "ftp:/server/path". The repository
 * (uc3_038_repo.c) sends FILELIST/READDIR, OPEN, COPY, MKDIR, UNLINK, RENAME and STAT with an ftp: path here; a
 * request runs in the background (status bit 6) like the cloud's, its result is taken at a status read. Errors are
 * the UC3_038_CLOUD_ERR_* codes (error 7 of the card, the code in status byte 3) and UC3_038_FTP_ERR_LOGIN.
 */

#ifndef UC3_038_FTPC_H
#define UC3_038_FTPC_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <glib.h>

#include "unicard/unicard_ff.h"
#include "unicard/unicard_net_host.h"
#include "unicard/unicard_state.h"

/** @brief The server refused the user or the password (530). */
#define UC3_038_FTP_ERR_LOGIN   8

/** @brief emuFTPC_cmd: what to do. */
#define UC3_038_FTPC_MKD        1
#define UC3_038_FTPC_DELE       2
#define UC3_038_FTPC_RMD        3
#define UC3_038_FTPC_REN        4

    /** @brief The path starts with "ftp:". */
    extern int uc3_038_ftpc_is_path ( const char *path );
    /** @brief The network is up and ftp.cfg has a server (LISTVOL). */
    extern int uc3_038_ftpc_available ( void );
    /** @brief A request runs (the cloud waits: one request of the cloud or FTP at a time). */
    extern int uc3_038_ftpc_busy ( void );

    /* Start a request: 0 = runs, else UC3_038_CLOUD_ERR_*. "ftp:/" (the servers) is ready at once. */
    extern int uc3_038_ftpc_list ( const char *path );
    extern int uc3_038_ftpc_get ( const char *path, st_UNICARD_FF_FIL *out );
    extern int uc3_038_ftpc_put ( const char *path, st_UNICARD_FF_FIL *in );
    extern int uc3_038_ftpc_cmd ( uint8_t what, const char *path, const char *path2 );
    /** @brief UC3_038_CLOUD_RUNNING, 0 = done, else an error; after the result the client is free. */
    extern int uc3_038_ftpc_result ( void );
    extern FRESULT uc3_038_ftpc_fresult ( void );
    extern uint8_t uc3_038_ftpc_percent ( void );
    extern void uc3_038_ftpc_cancel ( void );
    /** @brief The listing after uc3_038_ftpc_list: records "name[/]" 0Dh "size" 0Dh, as FILELIST. */
    extern const char* uc3_038_ftpc_list_text ( uint16_t *len );

    /* the network of the module (uc3_038_net.c, uc3_038_net_dns.c) */
    extern void uc3_038_ftpc_power_on ( st_UNICARD_FF *vol );
    extern void uc3_038_ftpc_detach ( void );
    extern void uc3_038_ftpc_verify ( int check_host );
    extern void uc3_038_ftpc_on_fact ( const st_UNICARD_NET_FACT *f );
    extern void uc3_038_ftpc_slow_tick ( uint64_t t );
    extern void uc3_038_ftpc_addr_changed ( const uint8_t old_ip[4] );
    extern void uc3_038_ftpc_poll ( void );
    extern void uc3_038_ftpc_dns_found ( const uint8_t *addr );
    extern void uc3_038_ftpc_state_save ( GByteArray *out );
    extern void uc3_038_ftpc_state_load ( st_UNICARD_STATE_R *r );

#ifdef __cplusplus
}
#endif

#endif /* UC3_038_FTPC_H */
