/*
 * unicard_cloud.h - the volume cloud: of the Unicard against a real server over HTTP (unicard_cloud.c).
 *
 * Copyright (C) 2026 Martin Lukasek
 * GPL-3.0-or-later, see LICENSE.
 */

#ifndef UNICARD_CLOUD_H
#define UNICARD_CLOUD_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>

#define UNICARD_CLOUD_ERR_FS    0x80    /* the file of the SD card (the host) could not be written (as UNICARD_FTP_ERR_FS) */

    /**
     * @brief Start a request in its own thread. 0 = it runs, else CLOUD_ERR_* (5 = a request still runs).
     *        The server: CLOUDHOST in /unicard/network.cfg of the emulated SD card, empty = api.mzpico.com.
     *        get takes dst_host (the host's path of the file on the SD card, freed here).
     */
    extern int unicard_cloudc_list ( const char *path );
    extern int unicard_cloudc_get ( const char *path, char *dst_host );

    /**
     * @brief The result of the request: -1 it runs, 0 done, else CLOUD_ERR_* or UNICARD_CLOUD_ERR_FS. A listing goes
     *        to list as FILELIST text (*len bytes, at most max). After a result the module is free.
     */
    extern int unicard_cloudc_result ( char *list, size_t max, int *len );

    /** @brief The progress of a download, 0-99. */
    extern uint8_t unicard_cloudc_percent ( void );

    /** @brief STORNO, RESET: the request ends (a downloaded part is deleted). */
    extern void unicard_cloudc_cancel ( void );

    /**
     * @brief The state of the cloud for GETCONFIG STATUS CLOUD: "WAIT" (no answer yet), "OK" (the server answered)
     *        or "FAIL". Starts a check of the server (GET /list?path=/) when the last one is more than 60 s old.
     */
    extern const char* unicard_cloudc_health ( void );

#ifdef __cplusplus
}
#endif

#endif /* UNICARD_CLOUD_H */
