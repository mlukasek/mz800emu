/*
 * unicard_cloud.c - the volume cloud: of the Unicard against a real server (api.mzpico.com) over HTTP.
 *
 * Copyright (C) 2026 Martin Lukasek
 * GPL-3.0-or-later, see LICENSE.
 *
 * As the cloud client of the mk3b firmware 0.31-0.38 (emu_CLOUD.c) and of MZPico: HTTP/1.1 GET without TLS, one
 * request at a time, "Connection: close":
 *   /list?path=/dir       JSON {"path":..,"folders":["a",..],"files":[{"name":"x.mzf","size":123},..]}, given to the
 *                         MZ as FILELIST text ("name[/]" 0Dh "size" 0Dh, folders as the JSON has them), at most 8 KB;
 *   /download?path=/file  the file, written to the SD card (the host's file) as it comes.
 * The server: CLOUDHOST in /unicard/network.cfg of the emulated SD card (a name or an IP, optionally :port, a leading
 * http:// skipped), empty = api.mzpico.com:80. api.mzpico.com sends a download chunked, although with Content-Length
 * (the length of the whole chunked body): a body starting with a hex digit is taken as chunked, and it has to end where
 * Content-Length says. Errors as the card: NOT_CONNECTED (DNS), TIMEOUT (10 s without data), FAILED (refused, not 200,
 * the connection broken), TOO_LARGE (the listing over 8 KB), INVALID (a bad answer, an incomplete MZF, a chunked body
 * not ending at Content-Length, an incomplete JSON). Names keep at most 63 bytes, \uXXXX becomes UTF-8, control
 * characters '_', as the card.
 * A request runs in a thread of its own with blocking sockets: the emulation never waits for the network, it takes the
 * result at the card's status reads (unimgr.c), as ftp: does (unicard_ftp.c). A cloud folder (unicard.c,
 * MZ800EMU_UNICARD_CLOUD or [UNICARD] cloud_dir) takes the place of the server in the tests of the manager.
 * The state for GETCONFIG STATUS CLOUD (the card checks its server every minute): WAIT until a request or a check got
 * an answer, then OK (the server answered, also 404) or FAIL. The emulation checks (GET /list?path=/, the status line
 * is enough) only when STATUS is read and the last check is more than 60 s old.
 * The network ends the step-back history (replay.h, cut unicard_net): what the card asks a step back cannot take back,
 * and the answer would differ when the program runs again.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
#define closesocket close
#endif

#include <glib.h>
#include <glib/gstdio.h>

#include "unicard.h"
#include "unicard_ini.h"
#include "unimgr_commands.h"
#include "unicard_cloud.h"
#include "replay.h"

#define CLOUD_TIMEOUT_MS    10000
#define CLOUD_DEFAULT_HOST  "api.mzpico.com"
#define CLOUD_DEFAULT_PORT  80
#define CLOUD_HOST_MAX      64
#define CLOUD_URL_MAX       200             /* the URL with the percent-encoded path, as the card */
#define CLOUD_LIST_MAX      8192            /* the listing as FILELIST text */
#define CLOUD_JSON_MAX      ( 1024 * 1024 ) /* the JSON of a listing kept for parsing */
#define CLOUD_NAME_MAX      64              /* a name of the listing with its 0 (63 bytes, as the card) */
#define CLOUD_CHECK_US      ( 60 * G_USEC_PER_SEC )
#define CLOUD_UNKNOWN       G_MAXUINT64     /* no Content-Length */

#define OP_LIST     1
#define OP_GET      2
#define OP_CHECK    3

#define HEALTH_WAIT 0
#define HEALTH_OK   1
#define HEALTH_FAIL 2

typedef struct {
    int op;
    char host[CLOUD_HOST_MAX];
    uint16_t port;
    char url[CLOUD_URL_MAX + 1];
    char *local;                    /* OP_GET: the host's file on the SD card (g_free) */
    int is_mzf;                     /* .mzf, .mzt, .m12: the length checked against the MZF header */
    char *list;                     /* OP_LIST: the FILELIST text */
    int list_len, list_full;
    gint done, result, cancel, http_code; /* atomic */
    volatile guint64 got, total;
    GThread *thread;
} st_CLOUDREQ;

static st_CLOUDREQ *s_req;          /* a request of the MZ (running or finished) */
static st_CLOUDREQ *s_zombie;       /* a cancelled request whose thread still runs */
static st_CLOUDREQ *s_check;        /* the check of the server */
static gint s_health = HEALTH_WAIT;
static gint64 s_check_time;         /* g_get_monotonic_time () of the last check, 0 = none yet */


/* ---------------- the server and the URL ---------------- */

/* CLOUDHOST of /unicard/network.cfg: "name", "IP", ":port" optional, "http://" skipped; empty = the default. */
static void cloud_server ( char *host, uint16_t *port ) {
    g_strlcpy ( host, CLOUD_DEFAULT_HOST, CLOUD_HOST_MAX );
    *port = CLOUD_DEFAULT_PORT;
    GPtrArray *recs = unicard_config_get ( "NETWORK" );
    for ( guint i = 0; i < recs->len; i++ ) {
        const char *r = g_ptr_array_index ( recs, i );
        if ( strcmp ( r, "CLOUDHOST" ) ) continue;
        const char *v = r + UNICARD_INI_KEY_SIZE;
        while ( *v && ( (unsigned char) *v <= ' ' ) ) v++;
        if ( 0 == strncmp ( v, "http://", 7 ) ) v += 7;
        size_t n = 0;
        while ( ( (unsigned char) v[n] > ' ' ) && !strchr ( ":/;#", v[n] ) && ( n < CLOUD_HOST_MAX - 1 ) ) n++;
        if ( !n ) {
            g_strlcpy ( host, CLOUD_DEFAULT_HOST, CLOUD_HOST_MAX );
            *port = CLOUD_DEFAULT_PORT;
            continue;
        };
        memcpy ( host, v, n );
        host[n] = 0x00;
        *port = CLOUD_DEFAULT_PORT;
        if ( ':' == v[n] ) {
            int p = atoi ( &v[n + 1] );
            if ( ( p > 0 ) && ( p < 65536 ) ) *port = (uint16_t) p;
        };
    };
    g_ptr_array_free ( recs, TRUE );
}


/* "cloud:/a b/x.mzf" -> "/download?path=/a%20b/x.mzf" (the bytes of the path as they came). 0 = too long. */
static int make_url ( char *url, const char *what, const char *path ) {
    static const char hex[] = "0123456789ABCDEF";
    int n = g_snprintf ( url, CLOUD_URL_MAX, "/%s?path=", what );
    const unsigned char *p = (const unsigned char*) path;
    if ( unicard_cloud_is_path ( path ) ) p += 6;
    if ( '/' != *p ) url[n++] = '/';
    for ( ; *p; p++ ) {
        if ( n > CLOUD_URL_MAX - 4 ) return 0;
        if ( g_ascii_isalnum ( *p ) || strchr ( "/._-~", *p ) ) {
            url[n++] = (char) *p;
        } else {
            url[n++] = '%';
            url[n++] = hex[*p >> 4];
            url[n++] = hex[*p & 0x0f];
        };
    };
    url[n] = 0x00;
    return 1;
}


/* ---------------- the listing: JSON -> FILELIST ---------------- */

static void list_add ( st_CLOUDREQ *r, const char *name, size_t len, int dir, guint64 size ) {
    char num[24];
    if ( !len || r->list_full ) return;
    int nl = g_snprintf ( num, sizeof ( num ), "%" G_GUINT64_FORMAT, size );
    if ( (size_t) r->list_len + len + 1 + 1 + (size_t) nl + 1 > CLOUD_LIST_MAX ) {
        r->list_full = 1;
        return;
    };
    memcpy ( &r->list[r->list_len], name, len );
    r->list_len += (int) len;
    if ( dir ) r->list[r->list_len++] = '/';
    r->list[r->list_len++] = 0x0d;
    memcpy ( &r->list[r->list_len], num, (size_t) nl );
    r->list_len += nl;
    r->list[r->list_len++] = 0x0d;
}


typedef struct {
    const unsigned char *p, *e;
} st_JSON;


static void js_ws ( st_JSON *j ) {
    while ( ( j->p < j->e ) && strchr ( " \t\r\n", *j->p ) && *j->p ) j->p++;
}


static void js_put ( char *out, size_t *n, unsigned c ) {
    if ( out && ( *n < CLOUD_NAME_MAX - 1 ) ) out[( *n )++] = (char) c;
}


/* A string at j->p into out (UTF-8, at most CLOUD_NAME_MAX - 1 bytes kept, the rest dropped; out may be NULL). 0 = bad. */
static int js_string ( st_JSON *j, char *out, size_t *len ) {
    size_t n = 0;
    if ( ( j->p >= j->e ) || ( '"' != *j->p ) ) return 0;
    j->p++;
    while ( j->p < j->e ) {
        unsigned c = *j->p++;
        if ( '"' == c ) {
            if ( out ) out[n] = 0x00;
            if ( len ) *len = n;
            return 1;
        };
        if ( '\\' != c ) {
            js_put ( out, &n, ( c < 0x20 ) ? '_' : c );     /* control characters do not belong in a name */
            continue;
        };
        if ( j->p >= j->e ) return 0;
        c = *j->p++;
        if ( 'u' == c ) {
            unsigned v = 0;
            if ( j->e - j->p < 4 ) return 0;
            for ( int i = 0; i < 4; i++ ) {
                int d = g_ascii_xdigit_value ( j->p[i] );
                if ( d < 0 ) return 0;
                v = ( v << 4 ) | (unsigned) d;
            };
            j->p += 4;
            if ( v < 0x20 ) {
                js_put ( out, &n, '_' );
            } else if ( v < 0x80 ) {
                js_put ( out, &n, v );
            } else if ( v < 0x800 ) {
                js_put ( out, &n, 0xc0 | ( v >> 6 ) );
                js_put ( out, &n, 0x80 | ( v & 0x3f ) );
            } else {
                js_put ( out, &n, 0xe0 | ( v >> 12 ) );
                js_put ( out, &n, 0x80 | ( ( v >> 6 ) & 0x3f ) );
                js_put ( out, &n, 0x80 | ( v & 0x3f ) );
            };
        } else {
            js_put ( out, &n, strchr ( "nrtbf", (int) c ) ? '_' : c );   /* \" \\ \/ as they are */
        };
    };
    return 0;
}


/* A number (digits; a sign, a fraction or an exponent skipped) into *v. 0 = bad. */
static int js_number ( st_JSON *j, guint64 *v ) {
    const unsigned char *s = j->p;
    guint64 x = 0;
    if ( ( j->p < j->e ) && ( '-' == *j->p ) ) j->p++;
    while ( ( j->p < j->e ) && g_ascii_isdigit ( *j->p ) ) x = x * 10 + (guint64) ( *j->p++ - '0' );
    while ( ( j->p < j->e ) && strchr ( ".eE+-0123456789", *j->p ) && *j->p ) j->p++;
    if ( v ) *v = x;
    return j->p > s;
}


static int js_skip ( st_JSON *j, int depth );


/* An object or an array at j->p, its members skipped. */
static int js_skip_container ( st_JSON *j, int depth ) {
    unsigned char close = ( '{' == *j->p ) ? '}' : ']';
    int obj = ( '}' == close );
    j->p++;
    js_ws ( j );
    if ( ( j->p < j->e ) && ( close == *j->p ) ) {
        j->p++;
        return 1;
    };
    for (;;) {
        js_ws ( j );
        if ( obj ) {
            if ( !js_string ( j, NULL, NULL ) ) return 0;
            js_ws ( j );
            if ( ( j->p >= j->e ) || ( ':' != *j->p++ ) ) return 0;
        };
        if ( !js_skip ( j, depth + 1 ) ) return 0;
        js_ws ( j );
        if ( j->p >= j->e ) return 0;
        if ( ',' == *j->p ) {
            j->p++;
            continue;
        };
        if ( close == *j->p ) {
            j->p++;
            return 1;
        };
        return 0;
    };
}


static int js_skip ( st_JSON *j, int depth ) {
    js_ws ( j );
    if ( ( j->p >= j->e ) || ( depth > 32 ) ) return 0;
    switch ( *j->p ) {
        case '"': return js_string ( j, NULL, NULL );
        case '{':
        case '[': return js_skip_container ( j, depth );
        case 't': j->p += 4; return j->p <= j->e;
        case 'f': j->p += 5; return j->p <= j->e;
        case 'n': j->p += 4; return j->p <= j->e;
        default: return js_number ( j, NULL );
    };
}


/* "folders": an array of names; "files": an array of objects {"name", "size"}. Other elements skipped. */
static int js_names ( st_JSON *j, st_CLOUDREQ *r, int folders ) {
    j->p++;                                 /* '[' */
    js_ws ( j );
    if ( ( j->p < j->e ) && ( ']' == *j->p ) ) {
        j->p++;
        return 1;
    };
    for (;;) {
        js_ws ( j );
        if ( j->p >= j->e ) return 0;
        char name[CLOUD_NAME_MAX];
        size_t len = 0;
        if ( folders && ( '"' == *j->p ) ) {
            if ( !js_string ( j, name, &len ) ) return 0;
            list_add ( r, name, len, 1, 0 );
        } else if ( !folders && ( '{' == *j->p ) ) {
            guint64 size = 0;
            j->p++;
            js_ws ( j );
            if ( ( j->p < j->e ) && ( '}' == *j->p ) ) {
                j->p++;
            } else {
                for (;;) {
                    char key[16];
                    js_ws ( j );
                    if ( !js_string ( j, key, NULL ) ) return 0;
                    js_ws ( j );
                    if ( ( j->p >= j->e ) || ( ':' != *j->p++ ) ) return 0;
                    js_ws ( j );
                    if ( ( 0 == strcmp ( key, "name" ) ) && ( j->p < j->e ) && ( '"' == *j->p ) ) {
                        if ( !js_string ( j, name, &len ) ) return 0;
                    } else if ( ( 0 == strcmp ( key, "size" ) ) && ( j->p < j->e ) && g_ascii_isdigit ( *j->p ) ) {
                        if ( !js_number ( j, &size ) ) return 0;
                    } else if ( !js_skip ( j, 3 ) ) {
                        return 0;
                    };
                    js_ws ( j );
                    if ( j->p >= j->e ) return 0;
                    if ( ',' == *j->p ) {
                        j->p++;
                        continue;
                    };
                    if ( '}' == *j->p++ ) break;
                    return 0;
                };
            };
            list_add ( r, name, len, 0, size );
        } else if ( !js_skip ( j, 2 ) ) {
            return 0;
        };
        js_ws ( j );
        if ( j->p >= j->e ) return 0;
        if ( ',' == *j->p ) {
            j->p++;
            continue;
        };
        if ( ']' == *j->p++ ) return 1;
        return 0;
    };
}


/* The listing JSON -> r->list. 0 = not a complete JSON object. */
static int js_listing ( st_CLOUDREQ *r, const unsigned char *d, size_t n ) {
    st_JSON j = { d, d + n };
    js_ws ( &j );
    if ( ( j.p >= j.e ) || ( '{' != *j.p ) ) return 0;
    j.p++;
    js_ws ( &j );
    if ( ( j.p < j.e ) && ( '}' == *j.p ) ) return 1;
    for (;;) {
        char key[16];
        js_ws ( &j );
        if ( !js_string ( &j, key, NULL ) ) return 0;
        js_ws ( &j );
        if ( ( j.p >= j.e ) || ( ':' != *j.p++ ) ) return 0;
        js_ws ( &j );
        if ( j.p >= j.e ) return 0;
        int folders = ( 0 == strcmp ( key, "folders" ) ), files = ( 0 == strcmp ( key, "files" ) );
        if ( ( folders || files ) && ( '[' == *j.p ) ) {
            if ( !js_names ( &j, r, folders ) ) return 0;
        } else if ( !js_skip ( &j, 1 ) ) {
            return 0;
        };
        js_ws ( &j );
        if ( j.p >= j.e ) return 0;
        if ( ',' == *j.p ) {
            j.p++;
            continue;
        };
        return '}' == *j.p;
    };
}


/* ---------------- the connection ---------------- */

static int net_init ( void ) {
#ifdef _WIN32
    static int done = 0;
    if ( !done ) {
        WSADATA wsa;
        if ( WSAStartup ( MAKEWORD ( 2, 2 ), &wsa ) ) return 0;
        done = 1;
    };
#endif
    return 1;
}


static int timed_out ( void ) {
#ifdef _WIN32
    return WSAETIMEDOUT == WSAGetLastError ( );
#else
    return ( EAGAIN == errno ) || ( EWOULDBLOCK == errno );
#endif
}


static void set_nonblocking ( SOCKET s, int on ) {
#ifdef _WIN32
    u_long nb = on ? 1 : 0;
    ioctlsocket ( s, FIONBIO, &nb );
#else
    int f = fcntl ( s, F_GETFL, 0 );
    fcntl ( s, F_SETFL, on ? ( f | O_NONBLOCK ) : ( f & ~O_NONBLOCK ) );
#endif
}


/* A connection to the server with the time limit. *s on success, else CLOUD_ERR_*: NOT_CONNECTED (DNS), TIMEOUT,
 * FAILED (refused, unreachable). */
static int cloud_connect ( const char *host, uint16_t port, SOCKET *out ) {
    struct addrinfo hints, *res = NULL;
    memset ( &hints, 0, sizeof ( hints ) );
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if ( !net_init ( ) || getaddrinfo ( host, NULL, &hints, &res ) || !res ) {
        if ( res ) freeaddrinfo ( res );
        return CLOUD_ERR_NOT_CONNECTED;
    };
    struct sockaddr_in a;
    memcpy ( &a, res->ai_addr, sizeof ( a ) );
    freeaddrinfo ( res );
    a.sin_port = htons ( port );

    SOCKET s = socket ( AF_INET, SOCK_STREAM, IPPROTO_TCP );
    if ( INVALID_SOCKET == s ) return CLOUD_ERR_NOT_CONNECTED;
    set_nonblocking ( s, 1 );
    connect ( s, (const struct sockaddr*) &a, sizeof ( a ) );
    fd_set w, e;
    FD_ZERO ( &w );
    FD_ZERO ( &e );
    FD_SET ( s, &w );
    FD_SET ( s, &e );
    struct timeval tv = { CLOUD_TIMEOUT_MS / 1000, 0 };
    int k = select ( (int) s + 1, NULL, &w, &e, &tv );
    int err = 0;
    if ( k > 0 ) {
#ifdef _WIN32
        int el = sizeof ( err );
#else
        socklen_t el = sizeof ( err );
#endif
        getsockopt ( s, SOL_SOCKET, SO_ERROR, (char*) &err, &el );
    };
    if ( ( k <= 0 ) || FD_ISSET ( s, &e ) || err || !FD_ISSET ( s, &w ) ) {
        closesocket ( s );
        return ( 0 == k ) ? CLOUD_ERR_TIMEOUT : CLOUD_ERR_FAILED;
    };
    set_nonblocking ( s, 0 );
#ifdef _WIN32
    DWORD ms = CLOUD_TIMEOUT_MS;
    setsockopt ( s, SOL_SOCKET, SO_RCVTIMEO, (const char*) &ms, sizeof ( ms ) );
    setsockopt ( s, SOL_SOCKET, SO_SNDTIMEO, (const char*) &ms, sizeof ( ms ) );
#else
    struct timeval to = { CLOUD_TIMEOUT_MS / 1000, 0 };
    setsockopt ( s, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof ( to ) );
    setsockopt ( s, SOL_SOCKET, SO_SNDTIMEO, &to, sizeof ( to ) );
#endif
    *out = s;
    return 0;
}


static int send_all ( SOCKET s, const char *d, size_t n ) {
    while ( n ) {
        int k = send ( s, d, (int) n, 0 );
        if ( k <= 0 ) return 0;
        d += k;
        n -= (size_t) k;
    };
    return 1;
}


/* ---------------- the answer ---------------- */

#define HS_STATUS   0
#define HS_HEADERS  1
#define HS_BODY     2

#define CH_SIZE     0
#define CH_EXT      1       /* an extension after the size, to the end of the line */
#define CH_DATA     2
#define CH_CRLF     3

typedef struct {
    st_CLOUDREQ *r;
    FILE *out;              /* OP_GET */
    GByteArray *json;       /* OP_LIST */
    int json_full;
    int st, result;         /* result -1 = not finished */
    char line[256];
    size_t line_len;
    int chunked, body_started;
    guint64 content_len, body_got, raw_got, raw_end;
    int ch_st, ch_digits;
    guint64 ch_left;
    uint8_t head[20];       /* the start of an MZF: the length of its body in bytes 18-19 */
    guint64 expect;         /* 128 + the length from the MZF header, 0 = unknown */
} st_HTTP;


static void http_finish ( st_HTTP *h, int res ) {
    st_CLOUDREQ *r = h->r;
    if ( h->result >= 0 ) return;
    if ( !res && ( OP_GET == r->op ) && r->is_mzf && ( ( h->body_got < 20 ) || ( h->body_got < h->expect ) ) ) {
        res = CLOUD_ERR_INVALID;            /* an incomplete MZF */
    };
    if ( !res && ( OP_GET == r->op ) && !h->chunked && ( CLOUD_UNKNOWN != h->content_len ) &&
         ( h->body_got < h->content_len ) ) res = CLOUD_ERR_FAILED;
    /* a formally good end with a wrong body: a chunked body behind Content-Length ends where the length says (the
     * last empty line may follow) */
    if ( !res && ( OP_CHECK != r->op ) && h->chunked && ( CLOUD_UNKNOWN != h->content_len ) &&
         ( h->raw_end != h->content_len ) && ( h->raw_end + 2 != h->content_len ) ) res = CLOUD_ERR_INVALID;
    h->result = res;
}


/* The bytes of the body (without the chunked framing): to the listing or to the file. 0 = the file failed. */
static int http_data ( st_HTTP *h, const uint8_t *d, size_t n ) {
    st_CLOUDREQ *r = h->r;
    if ( !n ) return 1;
    if ( OP_LIST == r->op ) {
        if ( h->json->len + n > CLOUD_JSON_MAX ) {
            h->json_full = 1;
        } else {
            g_byte_array_append ( h->json, d, (guint) n );
        };
    } else if ( OP_GET == r->op ) {
        for ( size_t i = 0; ( i < n ) && ( h->body_got + i < sizeof ( h->head ) ); i++ ) h->head[h->body_got + i] = d[i];
        if ( r->is_mzf && ( h->body_got < sizeof ( h->head ) ) && ( h->body_got + n >= sizeof ( h->head ) ) ) {
            h->expect = 128 + (guint64) ( h->head[18] | ( h->head[19] << 8 ) );
            r->total = h->expect;
        };
        if ( !h->out || ( fwrite ( d, 1, n, h->out ) != n ) ) return 0;
    };
    h->body_got += n;
    r->got = h->body_got;
    return 1;
}


static void http_body ( st_HTTP *h, const uint8_t *d, size_t n ) {
    if ( !h->body_started && n ) {
        h->body_started = 1;
        if ( !h->chunked && g_ascii_isxdigit ( d[0] ) ) h->chunked = 1;    /* chunked with Content-Length (api.mzpico.com) */
    };
    h->raw_got += n;
    if ( h->chunked && ( CLOUD_UNKNOWN != h->content_len ) && ( h->raw_got > h->content_len ) ) {
        http_finish ( h, CLOUD_ERR_INVALID );     /* chunked behind Content-Length: not past it */
        return;
    };
    if ( !h->chunked ) {
        if ( ( CLOUD_UNKNOWN != h->content_len ) && ( h->body_got + n > h->content_len ) ) n = h->content_len - h->body_got;
        if ( !http_data ( h, d, n ) ) {
            http_finish ( h, UNICARD_CLOUD_ERR_FS );
            return;
        };
        if ( ( CLOUD_UNKNOWN != h->content_len ) && ( h->body_got >= h->content_len ) ) http_finish ( h, 0 );
        return;
    };
    size_t i = 0;
    while ( ( i < n ) && ( h->result < 0 ) ) {
        uint8_t c = d[i];
        switch ( h->ch_st ) {
            case CH_SIZE:
                if ( g_ascii_isxdigit ( c ) ) {
                    if ( h->ch_digits++ >= 7 ) {
                        http_finish ( h, CLOUD_ERR_INVALID );
                        return;
                    };
                    h->ch_left = ( h->ch_left << 4 ) | (guint64) g_ascii_xdigit_value ( c );
                    i++;
                    break;
                };
                if ( !h->ch_digits ) {
                    http_finish ( h, CLOUD_ERR_INVALID );
                    return;
                };
                h->ch_st = CH_EXT;
                /* fall through */
            case CH_EXT:
                i++;
                if ( '\n' == c ) {
                    if ( !h->ch_left ) {          /* the last chunk: its trailers do not matter */
                        h->raw_end = h->raw_got - n + i;
                        http_finish ( h, 0 );
                        return;
                    };
                    h->ch_st = CH_DATA;
                };
                break;
            case CH_DATA:
            {
                size_t k = n - i;
                if ( k > h->ch_left ) k = (size_t) h->ch_left;
                if ( !http_data ( h, &d[i], k ) ) {
                    http_finish ( h, UNICARD_CLOUD_ERR_FS );
                    return;
                };
                i += k;
                h->ch_left -= k;
                if ( !h->ch_left ) h->ch_st = CH_CRLF;
                break;
            }
            default:                            /* CH_CRLF after the data */
                i++;
                if ( '\n' == c ) {
                    h->ch_st = CH_SIZE;
                    h->ch_digits = 0;
                    h->ch_left = 0;
                };
                break;
        };
    };
}


static void http_header_line ( st_HTTP *h ) {
    st_CLOUDREQ *r = h->r;
    h->line[h->line_len] = 0x00;
    if ( HS_STATUS == h->st ) {                 /* "HTTP/1.1 200 OK" */
        if ( strncmp ( h->line, "HTTP/1.", 7 ) || ( h->line_len < 12 ) ) {
            http_finish ( h, CLOUD_ERR_INVALID );
            return;
        };
        int code = atoi ( &h->line[9] );
        g_atomic_int_set ( &r->http_code, code );
        if ( OP_CHECK == r->op ) {              /* the check needs only this */
            http_finish ( h, ( 200 == code ) ? 0 : CLOUD_ERR_FAILED );
            return;
        };
        if ( 200 != code ) {
            http_finish ( h, CLOUD_ERR_FAILED );
            return;
        };
        h->st = HS_HEADERS;
        return;
    };
    if ( !h->line_len ) {                       /* an empty line: the body */
        h->st = HS_BODY;
        if ( OP_GET == r->op ) {
            h->out = g_fopen ( r->local, "wb" );
            if ( !h->out ) {
                http_finish ( h, UNICARD_CLOUD_ERR_FS );
                return;
            };
        };
        if ( 0 == h->content_len ) http_finish ( h, 0 );
        return;
    };
    if ( 0 == g_ascii_strncasecmp ( h->line, "content-length:", 15 ) ) {
        h->content_len = g_ascii_strtoull ( &h->line[15], NULL, 10 );
    } else if ( ( 0 == g_ascii_strncasecmp ( h->line, "transfer-encoding:", 18 ) ) && strstr ( &h->line[18], "chunked" ) ) {
        h->chunked = 1;
    };
}


static void http_bytes ( st_HTTP *h, const uint8_t *d, size_t n ) {
    size_t i = 0;
    while ( ( i < n ) && ( h->result < 0 ) ) {
        if ( HS_BODY == h->st ) {
            http_body ( h, &d[i], n - i );
            return;
        };
        uint8_t c = d[i++];
        if ( '\n' == c ) {
            if ( h->line_len && ( '\r' == h->line[h->line_len - 1] ) ) h->line_len--;
            http_header_line ( h );
            h->line_len = 0;
        } else if ( h->line_len < sizeof ( h->line ) - 1 ) {
            h->line[h->line_len++] = (char) c;
        };
    };
}


static int http_request ( st_CLOUDREQ *r, st_HTTP *h ) {
    SOCKET s = INVALID_SOCKET;
    int res = cloud_connect ( r->host, r->port, &s );
    if ( res ) return res;
    char req[CLOUD_URL_MAX + CLOUD_HOST_MAX + 128];
    char host[CLOUD_HOST_MAX + 8];
    if ( CLOUD_DEFAULT_PORT == r->port ) {
        g_strlcpy ( host, r->host, sizeof ( host ) );
    } else {
        g_snprintf ( host, sizeof ( host ), "%s:%u", r->host, (unsigned) r->port );
    };
    int n = g_snprintf ( req, sizeof ( req ), "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: Unicard\r\n"
                         "Connection: close\r\n\r\n", r->url, host );
    if ( !send_all ( s, req, (size_t) n ) ) {
        closesocket ( s );
        return CLOUD_ERR_FAILED;
    };
    uint8_t buf[4096];
    while ( h->result < 0 ) {
        if ( g_atomic_int_get ( &r->cancel ) ) {
            http_finish ( h, CLOUD_ERR_FAILED );
            break;
        };
        int k = recv ( s, (char*) buf, sizeof ( buf ), 0 );
        if ( k > 0 ) {
            http_bytes ( h, buf, (size_t) k );
            continue;
        };
        if ( 0 == k ) {                         /* the server closed the connection */
            if ( ( HS_BODY == h->st ) && !h->chunked && ( CLOUD_UNKNOWN == h->content_len ) ) {
                /* the body to the end of the connection: a download without a length only as an MZF (its header) */
                http_finish ( h, ( ( OP_GET == r->op ) && !r->is_mzf ) ? CLOUD_ERR_INVALID : 0 );
            } else {
                http_finish ( h, CLOUD_ERR_FAILED );
            };
            break;
        };
        http_finish ( h, timed_out ( ) ? CLOUD_ERR_TIMEOUT : CLOUD_ERR_FAILED );
    };
    closesocket ( s );
    return h->result;
}


static gpointer cloud_thread ( gpointer data ) {
    st_CLOUDREQ *r = data;
    st_HTTP h;
    memset ( &h, 0, sizeof ( h ) );
    h.r = r;
    h.result = -1;
    h.content_len = CLOUD_UNKNOWN;
    if ( OP_LIST == r->op ) h.json = g_byte_array_new ( );
    int res = http_request ( r, &h );
    if ( h.out && fclose ( h.out ) && !res ) res = UNICARD_CLOUD_ERR_FS;
    if ( !res && ( OP_LIST == r->op ) ) {
        if ( h.json_full ) {
            res = CLOUD_ERR_TOO_LARGE;
        } else if ( !js_listing ( r, h.json->data, h.json->len ) ) {
            res = CLOUD_ERR_INVALID;
        } else if ( r->list_full ) {
            res = CLOUD_ERR_TOO_LARGE;
        };
    };
    if ( h.json ) g_byte_array_free ( h.json, TRUE );
    if ( g_atomic_int_get ( &r->cancel ) && !res ) res = CLOUD_ERR_FAILED;
    if ( res && ( OP_GET == r->op ) && r->local ) g_remove ( r->local );   /* an unfinished download away */
    g_atomic_int_set ( &r->result, res );
    g_atomic_int_set ( &r->done, 1 );
    return NULL;
}


/* ---------------- the requests ---------------- */

static void req_free ( st_CLOUDREQ *r ) {
    if ( !r ) return;
    if ( r->thread ) g_thread_join ( r->thread );
    g_free ( r->local );
    g_free ( r->list );
    g_free ( r );
}


static st_CLOUDREQ* req_alloc ( int op, const char *what, const char *path, int *err ) {
    st_CLOUDREQ *r = g_new0 ( st_CLOUDREQ, 1 );
    r->op = op;
    cloud_server ( r->host, &r->port );
    if ( !make_url ( r->url, what, path ) ) {
        g_free ( r );
        *err = CLOUD_ERR_INVALID;
        return NULL;
    };
    return r;
}


static void req_run ( st_CLOUDREQ *r ) {
    r->thread = g_thread_new ( "unicard-cloud", cloud_thread, r );
}


/* A request of the MZ: BUSY while one runs. */
static st_CLOUDREQ* req_new ( int op, const char *what, const char *path, int *err ) {
    if ( s_zombie && g_atomic_int_get ( &s_zombie->done ) ) {
        req_free ( s_zombie );
        s_zombie = NULL;
    };
    if ( s_req || s_zombie ) {
        *err = CLOUD_ERR_BUSY;
        return NULL;
    };
    return req_alloc ( op, what, path, err );
}


static int req_start ( st_CLOUDREQ *r ) {
    replay_hist_note_cut ( "unicard_net" );
    s_req = r;
    req_run ( r );
    return 0;
}


int unicard_cloudc_list ( const char *path ) {
    int err = 0;
    st_CLOUDREQ *r = req_new ( OP_LIST, "list", path, &err );
    if ( !r ) return err;
    r->list = g_malloc ( CLOUD_LIST_MAX );
    return req_start ( r );
}


int unicard_cloudc_get ( const char *path, char *dst_host ) {
    int err = 0;
    st_CLOUDREQ *r = req_new ( OP_GET, "download", path, &err );
    if ( !r ) {
        g_free ( dst_host );
        return err;
    };
    size_t n = strlen ( path );
    r->is_mzf = ( n > 4 ) && ( !g_ascii_strcasecmp ( &path[n - 4], ".mzf" ) || !g_ascii_strcasecmp ( &path[n - 4], ".mzt" ) ||
                               !g_ascii_strcasecmp ( &path[n - 4], ".m12" ) );
    /* The download writes a file on the SD card: a step back cannot undo it (replay.h, cut unicard_sd). */
    replay_hist_note_cut ( "unicard_sd" );
    r->local = dst_host;
    return req_start ( r );
}


int unicard_cloudc_result ( char *list, size_t max, int *len ) {
    st_CLOUDREQ *r = s_req;
    *len = 0;
    if ( !r ) return CLOUD_ERR_FAILED;
    replay_hist_note_cut ( "unicard_net" );   /* the state of the request comes from the server */
    if ( !g_atomic_int_get ( &r->done ) ) return -1;
    int res = g_atomic_int_get ( &r->result );
    if ( ( OP_LIST == r->op ) && !res && list ) {
        size_t n = ( (size_t) r->list_len < max ) ? (size_t) r->list_len : max;
        memcpy ( list, r->list, n );
        *len = (int) n;
    };
    /* the server answered (also 404): the cloud works */
    g_atomic_int_set ( &s_health, ( res && !g_atomic_int_get ( &r->http_code ) ) ? HEALTH_FAIL : HEALTH_OK );
    s_req = NULL;
    req_free ( r );
    return res;
}


uint8_t unicard_cloudc_percent ( void ) {
    st_CLOUDREQ *r = s_req;
    if ( !r ) return 0;
    replay_hist_note_cut ( "unicard_net" );
    guint64 total = r->total, got = r->got;
    if ( !total ) return 0;
    guint64 p = got * 100 / total;
    return ( p > 99 ) ? 99 : (uint8_t) p;
}


void unicard_cloudc_cancel ( void ) {
    st_CLOUDREQ *r = s_req;
    if ( !r ) return;
    replay_hist_note_cut ( "unicard_net" );
    s_req = NULL;
    g_atomic_int_set ( &r->cancel, 1 );
    if ( g_atomic_int_get ( &r->done ) ) {
        req_free ( r );
        return;
    };
    if ( s_zombie ) req_free ( s_zombie );      /* (a thread ends within the time limit) */
    s_zombie = r;
}


const char* unicard_cloudc_health ( void ) {
    static const char *const txt[] = { "WAIT", "OK", "FAIL" };
    replay_hist_note_cut ( "unicard_net" );   /* the state comes from the server */
    if ( s_check && g_atomic_int_get ( &s_check->done ) ) {
        g_atomic_int_set ( &s_health, g_atomic_int_get ( &s_check->result ) ? HEALTH_FAIL : HEALTH_OK );
        req_free ( s_check );
        s_check = NULL;
    };
    gint64 now = g_get_monotonic_time ( );
    if ( !s_check && ( !s_check_time || ( now - s_check_time > CLOUD_CHECK_US ) ) ) {
        int err = 0;
        s_check_time = now;
        s_check = req_alloc ( OP_CHECK, "list", "cloud:/", &err );
        if ( s_check ) req_run ( s_check );
    };
    return txt[g_atomic_int_get ( &s_health )];
}
