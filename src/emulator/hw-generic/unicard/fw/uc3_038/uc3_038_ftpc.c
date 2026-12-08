/*
 * uc3_038_ftpc.c - the volume ftp: of the Unicard mk3b fw 0.38: an FTP client (emu_FTPC.c of martin_038 73edc2c).
 *
 * Copyright (C) 2026 Martin Lukasek
 * GPL-3.0-or-later, see LICENSE.
 *
 * A transfer of emu_FTPC.c onto the lwIP model of the module (uc3_038_net_pcb.c), as uc3_038_cloud.c is one of
 * emu_CLOUD.c. The servers are the sections of /unicard/ftp.cfg:
 *     [home]
 *     HOST=192.168.1.10
 *     PORT=21
 *     USER=martin
 *     PASS=secret
 * Paths "ftp:/home/dir/file"; "ftp:/" lists the servers (from the file, without the network).
 *
 * Every request of the MZ logs in, does one thing and quits: LIST (a listing as FILELIST text), RETR (straight into
 * the open file), STOR (from the open file), MKD, DELE (a directory: RMD), RNFR + RNTO. Passive mode (EPSV, then
 * PASV to the address of the control connection), TYPE I. The listing buffer of the cloud (8 KB) is borrowed: one
 * request of the cloud or FTP at a time. A download checks its length against SIZE; an upload reads the SD in the
 * poll, by 2 KB, at most 2 segments in TCP. A download goes through a buffer of 4 KB written by whole sectors.
 * The connections go through the network of the computer as all of the card's (unicard_net_host.c).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

#include "unicard/ff_open_mode.h"
#include "uc3_038_net.h"
#include "uc3_038_net_int.h"
#include "uc3_038_ftpc.h"
#include "uc3_038_repo.h"

#define s_net g_uc3_038_net

#define FTPC_CFG        "/unicard/ftp.cfg"
#define FTPC_NAME       17          /* a server's name (a section), with its 0 */
#define FTPC_HOST       64
#define FTPC_USER       32
#define FTPC_PASS       32
#define FTPC_PATH       200         /* a path on the server */
#define FTPC_LINE       128         /* a reply line (a longer one is cut) */
#define FTPC_TAIL       FTPC_PATH   /* the end of the listing buffer: a LIST line or the target of RNTO */
#define FTPC_TIMEOUT    10000       /* ms without a reply or data */
#define FTPC_PUT_STEP   2048        /* an upload reads the SD by these (the listing buffer) */
#define FTPC_TCP_MSS    1460
#define FTPC_SND_MAX    ( 2 * FTPC_TCP_MSS )    /* an upload: at most 2 segments in TCP */
#define FTPC_GET_BUF    4096        /* a download's buffer: a segment fits after the whole sectors are written */
#define FTPC_GET_STEP   2048        /* a download writes by these */

#define OP_NONE     0
#define OP_LIST     1
#define OP_GET      2
#define OP_PUT      3
#define OP_CMD      4

#define F_IDLE      0
#define F_RESOLVE   1
#define F_CONNECT   2
#define F_GREET     3
#define F_USER      4
#define F_PASS      5
#define F_TYPE      6
#define F_SIZE      7
#define F_EPSV      8
#define F_PASV      9
#define F_DCONNECT  10              /* the data connection connects */
#define F_XFER      11              /* LIST, RETR or STOR sent */
#define F_SIMPLE    12              /* MKD, DELE, RMD sent */
#define F_RNFR      13
#define F_RNTO      14
#define F_DONE      15              /* the result in result; the poll closes the connections */

/** @brief The state of the client (the static variables of emu_FTPC.c). */
static struct {
    uint8_t op, st, what;
    int result;
    uint8_t fres;
    st_UC3_038_PCB cpcb, dpcb;      /* the control and the data connection */
    uint8_t addr[4];
    uint16_t port, dport;
    uint32_t t_last;
    char host[FTPC_HOST], user[FTPC_USER], pass[FTPC_PASS];
    char path[FTPC_PATH];           /* on the server */
    char line[FTPC_LINE];
    uint8_t line_len;
    uint16_t multi;                 /* a multi-line reply "ddd-" goes on */
    uint8_t got_150;                /* the transfer started (150, 125) */
    uint8_t data_done;              /* LIST, RETR: the data connection ended; STOR: all sent and closed */
    uint8_t reply_done;             /* 226 or 250 came */
    uint8_t put_eof;
    uint32_t total;                 /* RETR: SIZE; STOR: the file; 0 unknown */
    uint32_t moved;                 /* bytes down or up */
    uint16_t list_len;
    uint8_t list_full;
    uint16_t tail_len;              /* a LIST line in the tail of the buffer */
    uint16_t put_len, put_off;      /* an upload's piece in the buffer */
    uint16_t get_len;               /* the bytes in the download's buffer */
} s_f;

static uint8_t s_gbuf[FTPC_GET_BUF];   /* a download's buffer (the firmware: from the lwIP heap) */
static st_UNICARD_FF_FIL *s_file;      /* the open file of the repository (g_copy_out, g_copy_in) */
static st_UNICARD_FF *s_vol;
static char *s_buf;                    /* the cloud's listing buffer (UC3_038_CLOUD_LIST_MAX) */
static uint32_t s_orphan[2];           /* connections of the host left by a power on (aborted at the next verify) */
static const char *s_want;             /* cfg_find: the server */
static uint8_t s_found;

static void fail ( int res );


static uint32_t local_time ( void ) {
    uint64_t now = uc3_038_net_now_ms ( );
    return ( now > s_net.origin_ms ) ? (uint32_t) ( now - s_net.origin_ms ) : 0;
}


/* ---------------- ftp.cfg ---------------- */

typedef void ( *cfg_fn ) ( const char *sec, const char *key, const char *val );

static char* trim ( char *s ) {
    char *e;
    while ( *s && ( *s <= ' ' ) ) s++;
    e = s + strlen ( s );
    while ( ( e > s ) && ( e[-1] <= ' ' ) ) *--e = 0;
    return s;
}

/* cfg_line() - one line of ftp.cfg: a section starts (key NULL) or KEY=value in it */
static void cfg_line ( char *ln, char *sec, cfg_fn fn ) {
    char *s = trim ( ln ), *v;
    if ( !*s || ( *s == ';' ) || ( *s == '#' ) ) return;
    if ( *s == '[' ) {
        char *e = strchr ( s, ']' );
        if ( !e ) {
            sec[0] = 0;
            return;
        }
        *e = 0;
        s = trim ( s + 1 );
        if ( !*s || ( strlen ( s ) >= FTPC_NAME ) || strchr ( s, '/' ) ) {
            sec[0] = 0;
            return;
        }
        strcpy ( sec, s );
        fn ( sec, NULL, NULL );
        return;
    }
    if ( !sec[0] ) return;
    v = strchr ( s, '=' );
    if ( !v ) return;
    *v++ = 0;
    fn ( sec, trim ( s ), trim ( v ) );
}

/* cfg_scan() - ftp.cfg line by line */
static void cfg_scan ( cfg_fn fn ) {
    st_UNICARD_FF_FIL f;
    char chunk[64], ln[100], sec[FTPC_NAME];
    uint32_t br, i;
    uint8_t n = 0;
    sec[0] = 0;
    if ( !s_vol ) return;
    memset ( &f, 0, sizeof ( f ) );
    if ( FR_OK != unicard_ff_open ( s_vol, &f, FTPC_CFG, FA_READ ) ) return;
    for (;; ) {
        if ( FR_OK != unicard_ff_read ( &f, chunk, sizeof ( chunk ), &br ) ) br = 0;
        for ( i = 0; i < br; i++ ) {
            char c = chunk[i];
            if ( ( c == '\r' ) || ( c == '\n' ) ) {
                ln[n] = 0;
                cfg_line ( ln, sec, fn );
                n = 0;
            } else if ( n < sizeof ( ln ) - 1 ) {
                ln[n++] = c;
            }
        }
        if ( !br ) break;
    }
    if ( n ) {                  /* the last line without its end */
        ln[n] = 0;
        cfg_line ( ln, sec, fn );
    }
    unicard_ff_close ( &f );
}

static void copy ( char *dst, const char *src, size_t max ) {
    strncpy ( dst, src, max - 1 );
    dst[max - 1] = 0;
}

static void find_fn ( const char *sec, const char *key, const char *val ) {
    if ( strcasecmp ( sec, s_want ) ) return;
    if ( !key ) {
        s_found = 1;
        return;
    }
    if ( !strcasecmp ( key, "HOST" ) ) copy ( s_f.host, val, sizeof ( s_f.host ) );
    else if ( !strcasecmp ( key, "PORT" ) ) s_f.port = (uint16_t) atoi ( val );
    else if ( !strcasecmp ( key, "USER" ) ) copy ( s_f.user, val, sizeof ( s_f.user ) );
    else if ( !strcasecmp ( key, "PASS" ) ) copy ( s_f.pass, val, sizeof ( s_f.pass ) );
}

/* cfg_find() - the server name: host, port, user, pass. 0 = not in ftp.cfg */
static int cfg_find ( const char *name ) {
    s_f.host[0] = 0;
    strcpy ( s_f.user, "anonymous" );
    s_f.pass[0] = 0;
    s_f.port = 21;
    s_want = name;
    s_found = 0;
    cfg_scan ( find_fn );
    if ( !s_f.port ) s_f.port = 21;
    return s_found && s_f.host[0];
}

static void count_fn ( const char *sec, const char *key, const char *val ) {
    (void) sec;
    (void) val;
    if ( !key ) s_found = 1;
}


/* ---------------- the listing ---------------- */

static void list_add ( const char *name, size_t len, int dir, uint32_t size ) {
    char num[12];
    int nl;
    if ( !len || s_f.list_full ) return;
    nl = sprintf ( num, "%lu", (unsigned long) size );
    if ( s_f.list_len + len + 1 + 1 + nl + 1 > UC3_038_CLOUD_LIST_MAX - FTPC_TAIL ) {
        s_f.list_full = 1;
        return;
    }
    memcpy ( &s_buf[s_f.list_len], name, len );
    s_f.list_len += (uint16_t) len;
    if ( dir ) s_buf[s_f.list_len++] = '/';
    s_buf[s_f.list_len++] = 0x0d;
    memcpy ( &s_buf[s_f.list_len], num, nl );
    s_f.list_len += (uint16_t) nl;
    s_buf[s_f.list_len++] = 0x0d;
}

static void server_fn ( const char *sec, const char *key, const char *val ) {
    (void) val;
    if ( !key ) list_add ( sec, strlen ( sec ), 1, 0 );
}

static int is_month ( const char *t, size_t n ) {
    static const char m[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    int i;
    if ( n != 3 ) return 0;
    for ( i = 0; i < 36; i += 3 )
        if ( !strncasecmp ( t, &m[i], 3 ) ) return 1;
    return 0;
}

/* list_line() - one line of LIST: Unix "ls -l" (the name after month, day and time or year) or DOS
 * ("11-25-26  01:30PM  <DIR>  name", or the size instead of <DIR>) */
static void list_line ( char *l, size_t n ) {
    char *t[12];
    size_t tl[12];
    int k = 0, i;
    char *p = l, *end = l + n, *name;
    size_t len;
    while ( ( k < 12 ) && ( p < end ) ) {
        while ( ( p < end ) && ( *p == ' ' ) ) p++;
        if ( p >= end ) break;
        t[k] = p;
        while ( ( p < end ) && ( *p != ' ' ) ) p++;
        tl[k] = (size_t) ( p - t[k] );
        k++;
    }
    if ( k < 4 ) return;
    if ( isdigit ( (unsigned char) t[0][0] ) && memchr ( t[0], '-', tl[0] ) ) {     /* DOS */
        int dir = ( tl[2] == 5 ) && !strncasecmp ( t[2], "<DIR>", 5 );
        name = t[3];
        len = (size_t) ( end - name );
        if ( ( len == 1 && name[0] == '.' ) || ( len == 2 && name[0] == '.' && name[1] == '.' ) ) return;
        list_add ( name, len, dir, dir ? 0 : (uint32_t) strtoul ( t[2], NULL, 10 ) );
        return;
    }
    if ( !strchr ( "-dlpbcs", t[0][0] ) ) return;       /* "total 12" and the like */
    for ( i = 3; i + 2 < k; i++ ) {
        if ( is_month ( t[i], tl[i] ) && isdigit ( (unsigned char) t[i + 1][0] ) && isdigit ( (unsigned char) t[i + 2][0] ) ) {
            name = t[i + 2] + tl[i + 2];
            while ( ( name < end ) && ( *name == ' ' ) ) name++;
            len = (size_t) ( end - name );
            if ( t[0][0] == 'l' ) {                     /* a link: "name -> target" */
                char *a;
                for ( a = name; a + 4 <= end; a++ )
                    if ( !memcmp ( a, " -> ", 4 ) ) {
                        len = (size_t) ( a - name );
                        break;
                    }
            }
            if ( ( len == 1 && name[0] == '.' ) || ( len == 2 && name[0] == '.' && name[1] == '.' ) ) return;
            list_add ( name, len, t[0][0] == 'd', (uint32_t) strtoul ( t[i - 1], NULL, 10 ) );
            return;
        }
    }
}

static void list_byte ( char c ) {
    char *tail = &s_buf[UC3_038_CLOUD_LIST_MAX - FTPC_TAIL];
    if ( c == '\n' ) {
        if ( s_f.tail_len && ( tail[s_f.tail_len - 1] == '\r' ) ) s_f.tail_len--;
        list_line ( tail, s_f.tail_len );
        s_f.tail_len = 0;
    } else if ( s_f.tail_len < FTPC_TAIL ) {
        tail[s_f.tail_len++] = c;
    }
}


/* ---------------- the connections ---------------- */

static void send_cmd ( const char *cmd, const char *arg ) {
    char b[FTPC_PATH + 8];
    int n = arg ? snprintf ( b, sizeof ( b ) - 2, "%s %s", cmd, arg ) : snprintf ( b, sizeof ( b ) - 2, "%s", cmd );
    if ( ( n < 0 ) || ( n > (int) sizeof ( b ) - 3 ) ) {
        fail ( UC3_038_CLOUD_ERR_INVALID );
        return;
    }
    b[n++] = '\r';
    b[n++] = '\n';
    if ( !s_f.cpcb.used || uc3_038_pcb_write ( &s_f.cpcb, (const uint8_t *) b, (unsigned) n ) ) {
        fail ( UC3_038_CLOUD_ERR_FAILED );
        return;
    }
    uc3_038_pcb_output ( &s_f.cpcb );
    s_f.t_last = local_time ( );
}

static void data_connect ( void ) {
    s_f.st = F_DCONNECT;
    s_f.t_last = local_time ( );
    if ( uc3_038_pcb_connect ( &s_f.dpcb, s_f.addr, s_f.dport ) ) fail ( UC3_038_CLOUD_ERR_FAILED );
}

static void check_done ( void ) {
    if ( !s_f.data_done || !s_f.reply_done || ( s_f.st == F_DONE ) ) return;
    if ( ( s_f.op == OP_GET ) && s_f.get_len ) return;     /* (the poll writes the rest first) */
    if ( ( s_f.op == OP_GET ) && s_f.total && ( s_f.moved != s_f.total ) ) {
        fail ( UC3_038_CLOUD_ERR_INVALID );                 /* not the size of SIZE */
        return;
    }
    if ( ( s_f.op == OP_LIST ) && s_f.list_full ) {
        fail ( UC3_038_CLOUD_ERR_TOO_LARGE );
        return;
    }
    s_f.result = 0;
    s_f.st = F_DONE;
}

static void after_login ( void ) {
    send_cmd ( "TYPE", "I" );
    s_f.st = F_TYPE;
}

static void after_type ( void ) {
    switch ( s_f.op ) {
        case OP_GET:
            send_cmd ( "SIZE", s_f.path );
            s_f.st = F_SIZE;
            return;
        case OP_LIST:
        case OP_PUT:
            send_cmd ( "EPSV", NULL );
            s_f.st = F_EPSV;
            return;
        default:
            if ( UC3_038_FTPC_REN == s_f.what ) {
                send_cmd ( "RNFR", s_f.path );
                s_f.st = F_RNFR;
            } else {
                send_cmd ( ( UC3_038_FTPC_MKD == s_f.what ) ? "MKD" : ( UC3_038_FTPC_RMD == s_f.what ) ? "RMD" : "DELE", s_f.path );
                s_f.st = F_SIMPLE;
            }
            return;
    }
}

/* reply() - a whole reply with its code (the last line in line[]) */
static void reply ( int code ) {
    char *p;
    s_f.t_last = local_time ( );
    switch ( s_f.st ) {
        case F_GREET:
            if ( 220 == code ) {
                send_cmd ( "USER", s_f.user );
                s_f.st = F_USER;
            } else if ( code >= 400 ) fail ( UC3_038_CLOUD_ERR_NOT_CONNECTED );
            break;
        case F_USER:
            if ( 230 == code ) after_login ( );
            else if ( ( 331 == code ) || ( 332 == code ) ) {
                send_cmd ( "PASS", s_f.pass );
                s_f.st = F_PASS;
            } else fail ( ( 530 == code ) ? UC3_038_FTP_ERR_LOGIN : UC3_038_CLOUD_ERR_FAILED );
            break;
        case F_PASS:
            if ( ( 230 == code ) || ( 202 == code ) ) after_login ( );
            else fail ( ( 530 == code ) ? UC3_038_FTP_ERR_LOGIN : UC3_038_CLOUD_ERR_FAILED );
            break;
        case F_TYPE:
            if ( 2 == code / 100 ) after_type ( );
            else fail ( UC3_038_CLOUD_ERR_FAILED );
            break;
        case F_SIZE:
            if ( 213 == code ) s_f.total = (uint32_t) strtoul ( &s_f.line[4], NULL, 10 );
            send_cmd ( "EPSV", NULL );
            s_f.st = F_EPSV;
            break;
        case F_EPSV:
            if ( 229 == code ) {
                p = strstr ( s_f.line, "|||" );
                s_f.dport = p ? (uint16_t) atoi ( p + 3 ) : 0;
                if ( s_f.dport ) data_connect ( );
                else fail ( UC3_038_CLOUD_ERR_INVALID );
            } else {
                send_cmd ( "PASV", NULL );
                s_f.st = F_PASV;
            }
            break;
        case F_PASV:
            if ( 227 == code ) {
                int v[6], i;
                p = strchr ( s_f.line, '(' );
                for ( i = 0; p && ( i < 6 ); i++ ) {
                    v[i] = atoi ( p + 1 );
                    p = strchr ( p + 1, ( i < 5 ) ? ',' : ')' );
                }
                if ( ( i == 6 ) && p ) {
                    s_f.dport = (uint16_t) ( ( v[4] << 8 ) | v[5] );    /* to the address of the control connection (NAT) */
                    data_connect ( );
                } else {
                    fail ( UC3_038_CLOUD_ERR_INVALID );
                }
            } else {
                fail ( UC3_038_CLOUD_ERR_FAILED );
            }
            break;
        case F_DCONNECT:
        case F_XFER:
            if ( ( 150 == code ) || ( 125 == code ) ) s_f.got_150 = 1;
            else if ( ( 226 == code ) || ( 250 == code ) ) {
                s_f.reply_done = 1;
                check_done ( );
            } else if ( code >= 400 ) fail ( UC3_038_CLOUD_ERR_FAILED );  /* 550 no such file, 425, 426, 451, 452 */
            break;
        case F_SIMPLE:
            if ( 2 == code / 100 ) {
                s_f.result = 0;
                s_f.st = F_DONE;
            } else if ( ( UC3_038_FTPC_DELE == s_f.what ) && ( code >= 500 ) ) {   /* a directory? */
                send_cmd ( "RMD", s_f.path );
                s_f.what = UC3_038_FTPC_RMD;
            } else fail ( UC3_038_CLOUD_ERR_FAILED );
            break;
        case F_RNFR:
            if ( 350 == code ) {
                send_cmd ( "RNTO", &s_buf[UC3_038_CLOUD_LIST_MAX - FTPC_TAIL] );
                s_f.st = F_RNTO;
            } else fail ( UC3_038_CLOUD_ERR_FAILED );
            break;
        case F_RNTO:
            if ( 2 == code / 100 ) {
                s_f.result = 0;
                s_f.st = F_DONE;
            } else fail ( UC3_038_CLOUD_ERR_FAILED );
            break;
        default:
            break;
    }
}

static void c_line ( void ) {
    int code;
    s_f.line[s_f.line_len] = 0;
    if ( ( s_f.line_len < 3 ) || !isdigit ( (unsigned char) s_f.line[0] ) || !isdigit ( (unsigned char) s_f.line[1] ) ||
         !isdigit ( (unsigned char) s_f.line[2] ) )
        return;                                 /* a text line inside a multi-line reply */
    code = ( s_f.line[0] - '0' ) * 100 + ( s_f.line[1] - '0' ) * 10 + ( s_f.line[2] - '0' );
    if ( s_f.multi ) {
        if ( ( code == s_f.multi ) && ( s_f.line[3] != '-' ) ) {
            s_f.multi = 0;
            reply ( code );
        }
        return;
    }
    if ( s_f.line[3] == '-' ) {
        s_f.multi = (uint16_t) code;
        return;
    }
    reply ( code );
}

/* the control connection: the bytes of the server */
static void c_recv ( const uint8_t *d, uint32_t n ) {
    uc3_038_pcb_recved ( &s_f.cpcb, n );
    for ( uint32_t i = 0; ( i < n ) && ( F_DONE != s_f.st ); i++ ) {
        if ( d[i] == '\n' ) {
            if ( s_f.line_len && ( s_f.line[s_f.line_len - 1] == '\r' ) ) s_f.line_len--;
            c_line ( );
            s_f.line_len = 0;
        } else if ( s_f.line_len < FTPC_LINE - 1 ) {
            s_f.line[s_f.line_len++] = (char) d[i];
        }
    }
}

/* get_step() - a download: the buffer to the SD: up to the end of a sector the file position is in, else whole
 * sectors, FTPC_GET_STEP at most (the poll) or all of them (full: the receive); at the end of the data the rest */
static void get_step ( int full ) {
    uint32_t bw = 0;
    uint32_t w = s_f.get_len;
    uint32_t head = ( 512U - ( s_file->fptr & 511U ) ) & 511U;
    if ( head ) {
        if ( w > head ) w = head;
    } else {
        if ( !full && ( w > FTPC_GET_STEP ) ) w = FTPC_GET_STEP;
        if ( !s_f.data_done ) w &= ~511U;
    }
    if ( !w ) return;
    s_f.fres = (uint8_t) unicard_ff_write ( s_file, s_gbuf, w, &bw );
    if ( ( FR_OK == s_f.fres ) && ( bw != w ) ) s_f.fres = FR_DENIED;    /* a full card */
    if ( FR_OK != s_f.fres ) {
        fail ( UC3_038_CLOUD_ERR_FS );
        return;
    }
    s_f.moved += w;
    s_f.get_len -= (uint16_t) w;
    memmove ( s_gbuf, s_gbuf + w, s_f.get_len );
    s_f.t_last = local_time ( );
    if ( full && head && ( s_f.get_len >= 512 ) ) get_step ( 1 );     /* (after a head: the whole sectors) */
}

/* the data connection: LIST or RETR bytes */
static void d_recv ( const uint8_t *d, uint32_t n ) {
    uc3_038_pcb_recved ( &s_f.dpcb, n );
    s_f.t_last = local_time ( );
    if ( F_DONE == s_f.st ) return;
    if ( OP_LIST == s_f.op ) {
        for ( uint32_t i = 0; i < n; i++ ) list_byte ( (char) d[i] );
    } else if ( OP_GET == s_f.op ) {
        if ( s_f.get_len + n > FTPC_GET_BUF ) {     /* full: its whole sectors now (then at most 511 B are left) */
            get_step ( 1 );
            if ( F_DONE == s_f.st ) return;
        }
        if ( s_f.get_len + n > FTPC_GET_BUF ) {     /* (a segment over the buffer: the window is 2 segments) */
            fail ( UC3_038_CLOUD_ERR_FAILED );
            return;
        }
        memcpy ( s_gbuf + s_f.get_len, d, n );
        s_f.get_len += (uint16_t) n;
    }
}

/* the end of the data of LIST, RETR (the server closed the data connection) */
static void d_closed ( void ) {
    if ( OP_LIST == s_f.op ) list_byte ( '\n' );   /* (the last line without its end) */
    s_f.data_done = 1;
    uc3_038_pcb_close ( &s_f.dpcb );
    check_done ( );
}

/* put_step() - an upload: the SD into TCP (in the poll) */
static void put_step ( void ) {
    uint32_t room, inflight, n;
    if ( !s_f.dpcb.used || !s_f.dpcb.est || !s_f.got_150 || s_f.put_eof ) return;
    if ( s_f.put_off == s_f.put_len ) {
        uint32_t br = 0;
        s_f.fres = (uint8_t) unicard_ff_read ( s_file, s_buf, FTPC_PUT_STEP, &br );
        if ( FR_OK != s_f.fres ) {
            fail ( UC3_038_CLOUD_ERR_FS );
            return;
        }
        if ( !br ) {                            /* all sent: the end of the data */
            s_f.put_eof = 1;
            uc3_038_pcb_close ( &s_f.dpcb );
            s_f.data_done = 1;
            check_done ( );
            return;
        }
        s_f.put_len = (uint16_t) br;
        s_f.put_off = 0;
    }
    room = uc3_038_pcb_sndbuf ( &s_f.dpcb );
    inflight = UC3_038_TCP_SND_BUF - room;
    if ( inflight >= FTPC_SND_MAX ) return;
    if ( room > FTPC_SND_MAX - inflight ) room = FTPC_SND_MAX - inflight;
    n = s_f.put_len - s_f.put_off;
    if ( n > room ) n = room;
    if ( n && !uc3_038_pcb_write ( &s_f.dpcb, (const uint8_t *) &s_buf[s_f.put_off], n ) ) {
        s_f.put_off += (uint16_t) n;
        s_f.moved += n;
        uc3_038_pcb_output ( &s_f.dpcb );
        s_f.t_last = local_time ( );
    }
}


/* ---------------- requests ---------------- */

static void fail ( int res ) {
    if ( F_DONE == s_f.st ) return;
    s_f.result = res;
    s_f.st = F_DONE;                            /* the poll (or the result) closes the connections */
}

/* close_all() - the data connection away, the control one with QUIT (when quit) */
static void close_all ( int quit ) {
    if ( s_f.dpcb.used ) {
        if ( quit ) uc3_038_pcb_close ( &s_f.dpcb );
        else uc3_038_pcb_abort ( &s_f.dpcb );
    }
    if ( s_f.cpcb.used ) {
        if ( quit && s_f.cpcb.est && ( uc3_038_pcb_sndbuf ( &s_f.cpcb ) >= 6 )
             && !uc3_038_pcb_write ( &s_f.cpcb, (const uint8_t *) "QUIT\r\n", 6 ) )
            uc3_038_pcb_output ( &s_f.cpcb );
        uc3_038_pcb_close ( &s_f.cpcb );
    }
}

static int net_up ( void ) {
    return s_net.link;
}

/* split() - "ftp:/name/dir/file": the server's name and the path on it ("/" its root). 0 = no server in the path */
static int split ( const char *p, char *name, char *out ) {
    size_t n = 0, len;
    p += 4;                                     /* "ftp:" */
    while ( *p == '/' ) p++;
    while ( *p && ( *p != '/' ) ) {
        if ( n >= FTPC_NAME - 1 ) return 0;
        name[n++] = *p++;
    }
    name[n] = 0;
    if ( !n ) return 0;
    while ( ( *p == '/' ) && ( p[1] == '/' ) ) p++;
    if ( !*p || !p[1] ) {
        strcpy ( out, "/" );
        return 1;
    }
    len = strlen ( p );
    while ( ( len > 1 ) && ( p[len - 1] == '/' ) ) len--;
    if ( len >= FTPC_PATH ) return 0;
    memcpy ( out, p, len );
    out[len] = 0;
    return 1;
}

static void c_connect ( void ) {
    s_f.st = F_CONNECT;
    s_f.t_last = local_time ( );
    if ( uc3_038_pcb_connect ( &s_f.cpcb, s_f.addr, s_f.port ) ) fail ( UC3_038_CLOUD_ERR_NOT_CONNECTED );
}

static int begin ( uint8_t o, const char *p ) {
    char name[FTPC_NAME];
    int r;
    if ( ( OP_NONE != s_f.op ) || uc3_038_cloud_busy ( ) ) return UC3_038_CLOUD_ERR_BUSY;
    if ( !split ( p, name, s_f.path ) ) return UC3_038_CLOUD_ERR_INVALID;
    if ( !cfg_find ( name ) ) return UC3_038_CLOUD_ERR_FAILED;    /* no such server in ftp.cfg */
    if ( !net_up ( ) ) return UC3_038_CLOUD_ERR_NOT_CONNECTED;
    s_buf = uc3_038_cloud_buffer ( );
    s_f.op = o;
    s_f.result = 0;
    s_f.fres = FR_OK;
    s_f.line_len = 0;
    s_f.multi = 0;
    s_f.got_150 = s_f.data_done = s_f.reply_done = s_f.put_eof = 0;
    s_f.total = s_f.moved = 0;
    s_f.list_len = 0;
    s_f.list_full = 0;
    s_f.tail_len = 0;
    s_f.put_len = s_f.put_off = 0;
    s_f.get_len = 0;
    s_f.st = F_RESOLVE;
    s_f.t_last = local_time ( );
    r = uc3_038_dns_gethostbyname ( s_f.host, s_f.addr, UC3_038_DNS_OWNER_FTP );
    if ( 0 == r ) c_connect ( );
    else if ( 1 != r ) fail ( UC3_038_CLOUD_ERR_NOT_CONNECTED );
    return 0;
}


/* ---------------- the interface ---------------- */

int uc3_038_ftpc_is_path ( const char *path ) {
    return ( ( path[0] | 0x20 ) == 'f' ) && !strncasecmp ( path, "ftp:", 4 );
}

int uc3_038_ftpc_available ( void ) {
    uc3_038_net_sync ( );
    if ( !net_up ( ) ) return 0;
    s_found = 0;
    cfg_scan ( count_fn );
    return s_found;
}

int uc3_038_ftpc_busy ( void ) {
    return ( OP_NONE != s_f.op ) && ( F_DONE != s_f.st );
}

int uc3_038_ftpc_list ( const char *p ) {
    const char *s = p + 4;
    uc3_038_net_sync ( );
    while ( *s == '/' ) s++;
    if ( !*s ) {                                /* "ftp:/": the servers, from ftp.cfg */
        if ( ( OP_NONE != s_f.op ) || uc3_038_cloud_busy ( ) ) return UC3_038_CLOUD_ERR_BUSY;
        s_buf = uc3_038_cloud_buffer ( );
        s_f.list_len = 0;
        s_f.list_full = 0;
        cfg_scan ( server_fn );
        s_f.op = OP_LIST;
        s_f.result = 0;
        s_f.st = F_DONE;
        return 0;
    }
    return begin ( OP_LIST, p );
}

int uc3_038_ftpc_get ( const char *p, st_UNICARD_FF_FIL *out ) {
    uc3_038_net_sync ( );
    s_file = out;
    s_f.get_len = 0;
    return begin ( OP_GET, p );
}

int uc3_038_ftpc_put ( const char *p, st_UNICARD_FF_FIL *in ) {
    int r;
    uc3_038_net_sync ( );
    s_file = in;
    r = begin ( OP_PUT, p );
    if ( !r ) s_f.total = in->objsize;
    return r;
}

int uc3_038_ftpc_cmd ( uint8_t w, const char *p, const char *p2 ) {
    char n1[FTPC_NAME], n2[FTPC_NAME];
    uc3_038_net_sync ( );
    if ( UC3_038_FTPC_REN == w ) {              /* the same server; the new path into the tail of the buffer */
        char *tail = &uc3_038_cloud_buffer ( )[UC3_038_CLOUD_LIST_MAX - FTPC_TAIL];
        if ( ( OP_NONE != s_f.op ) || uc3_038_cloud_busy ( ) ) return UC3_038_CLOUD_ERR_BUSY;
        if ( !uc3_038_ftpc_is_path ( p2 ) || !split ( p, n1, s_f.path ) || !split ( p2, n2, tail ) || strcasecmp ( n1, n2 ) )
            return UC3_038_CLOUD_ERR_INVALID;
    }
    s_f.what = w;
    return begin ( OP_CMD, p );
}

int uc3_038_ftpc_result ( void ) {
    int r;
    uc3_038_net_sync ( );
    if ( OP_NONE == s_f.op ) return UC3_038_CLOUD_ERR_FAILED;
    if ( F_DONE != s_f.st ) return UC3_038_CLOUD_RUNNING;
    r = s_f.result;
    close_all ( !r );
    s_f.get_len = 0;
    s_f.op = OP_NONE;
    s_f.st = F_IDLE;
    return r;
}

FRESULT uc3_038_ftpc_fresult ( void ) {
    return (FRESULT) s_f.fres;
}

uint8_t uc3_038_ftpc_percent ( void ) {
    uint32_t p;
    if ( ( ( OP_GET != s_f.op ) && ( OP_PUT != s_f.op ) ) || !s_f.total ) return 0;
    p = (uint32_t) ( ( (uint64_t) s_f.moved * 100 ) / s_f.total );
    return ( p > 99 ) ? 99 : (uint8_t) p;
}

void uc3_038_ftpc_cancel ( void ) {
    close_all ( 0 );
    s_f.get_len = 0;
    s_f.op = OP_NONE;
    s_f.st = F_IDLE;
}

const char* uc3_038_ftpc_list_text ( uint16_t *len ) {
    *len = s_f.list_len;
    return s_buf ? s_buf : uc3_038_cloud_buffer ( );
}


/* ---------------- the network of the module ---------------- */

void uc3_038_ftpc_power_on ( st_UNICARD_FF *vol ) {
    /* emuFTPC_init: the pcbs NULL without closing (the card's memory after its power on) */
    if ( s_f.cpcb.id ) s_orphan[0] = s_f.cpcb.id;
    if ( s_f.dpcb.id ) s_orphan[1] = s_f.dpcb.id;
    memset ( &s_f, 0, sizeof ( s_f ) );
    uc3_038_pcb_init ( &s_f.cpcb );
    uc3_038_pcb_init ( &s_f.dpcb );
    s_f.op = OP_NONE;
    s_f.st = F_IDLE;
    s_vol = vol;
    s_buf = NULL;
    s_file = NULL;
}

void uc3_038_ftpc_detach ( void ) {
    if ( s_f.cpcb.id ) unicard_net_host_tcp_abort ( s_f.cpcb.id );
    if ( s_f.dpcb.id ) unicard_net_host_tcp_abort ( s_f.dpcb.id );
    for ( int i = 0; i < 2; i++ ) {
        if ( s_orphan[i] && ( s_orphan[i] != s_f.cpcb.id ) && ( s_orphan[i] != s_f.dpcb.id ) ) unicard_net_host_tcp_abort ( s_orphan[i] );
        s_orphan[i] = 0;
    }
    s_f.cpcb.id = 0;
    s_f.dpcb.id = 0;
}

/* a pcb failed (lwIP freed it): c_err, d_err */
static void c_err ( void ) {
    fail ( ( F_CONNECT == s_f.st ) ? UC3_038_CLOUD_ERR_NOT_CONNECTED : UC3_038_CLOUD_ERR_FAILED );
}

static void d_err ( void ) {
    if ( ( F_DONE != s_f.st ) && !s_f.data_done ) fail ( UC3_038_CLOUD_ERR_FAILED );     /* reset in the middle */
}

void uc3_038_ftpc_verify ( int check_host ) {
    for ( int i = 0; i < 2; i++ ) {
        if ( s_orphan[i] ) {
            if ( ( s_orphan[i] != s_f.cpcb.id ) && ( s_orphan[i] != s_f.dpcb.id ) ) unicard_net_host_tcp_abort ( s_orphan[i] );
            s_orphan[i] = 0;
        }
    }
    if ( !check_host ) return;
    if ( uc3_038_pcb_check_host ( &s_f.cpcb ) == UC3_038_PCB_EV_ERROR ) c_err ( );
    if ( uc3_038_pcb_check_host ( &s_f.dpcb ) == UC3_038_PCB_EV_ERROR ) d_err ( );
}

void uc3_038_ftpc_on_fact ( const st_UNICARD_NET_FACT *f ) {
    switch ( uc3_038_pcb_on_fact ( &s_f.cpcb, f ) ) {
        case UC3_038_PCB_EV_CONNECTED:
            if ( F_CONNECT == s_f.st ) {
                s_f.st = F_GREET;
                s_f.t_last = local_time ( );
            }
            return;
        case UC3_038_PCB_EV_ERROR:
            c_err ( );
            return;
        case UC3_038_PCB_EV_DATA:
            c_recv ( f->data, f->len );
            return;
        case UC3_038_PCB_EV_PEER_CLOSED:          /* the server closed it */
            if ( F_DONE != s_f.st ) fail ( UC3_038_CLOUD_ERR_FAILED );
            uc3_038_pcb_close ( &s_f.cpcb );
            return;
        default:
            break;
    }
    switch ( uc3_038_pcb_on_fact ( &s_f.dpcb, f ) ) {
        case UC3_038_PCB_EV_CONNECTED:
            if ( F_DCONNECT != s_f.st ) return;
            s_f.st = F_XFER;
            send_cmd ( ( OP_LIST == s_f.op ) ? "LIST" : ( OP_GET == s_f.op ) ? "RETR" : "STOR", s_f.path );
            return;
        case UC3_038_PCB_EV_ERROR:
            d_err ( );
            return;
        case UC3_038_PCB_EV_DATA:
            d_recv ( f->data, f->len );
            return;
        case UC3_038_PCB_EV_PEER_CLOSED:
            d_closed ( );
            return;
        default:
            break;
    }
}

void uc3_038_ftpc_slow_tick ( uint64_t t ) {
    if ( uc3_038_pcb_slow_tick ( &s_f.cpcb, t ) == UC3_038_PCB_EV_ERROR ) c_err ( );
    if ( uc3_038_pcb_slow_tick ( &s_f.dpcb, t ) == UC3_038_PCB_EV_ERROR ) d_err ( );
}

void uc3_038_ftpc_addr_changed ( const uint8_t old_ip[4] ) {
    if ( uc3_038_pcb_addr_changed ( &s_f.cpcb, old_ip ) == UC3_038_PCB_EV_ERROR ) c_err ( );
    if ( uc3_038_pcb_addr_changed ( &s_f.dpcb, old_ip ) == UC3_038_PCB_EV_ERROR ) d_err ( );
}

void uc3_038_ftpc_dns_found ( const uint8_t *addr ) {
    if ( F_RESOLVE != s_f.st ) return;         /* cancelled meanwhile */
    if ( !addr ) {
        fail ( UC3_038_CLOUD_ERR_NOT_CONNECTED );
        return;
    }
    memcpy ( s_f.addr, addr, 4 );
    c_connect ( );
}

/* emuFTPC_poll: the main loop: the upload, the time limit, the ends */
void uc3_038_ftpc_poll ( void ) {
    if ( OP_NONE == s_f.op ) return;
    if ( ( F_DONE != s_f.st ) && ( ( local_time ( ) - s_f.t_last ) > FTPC_TIMEOUT ) ) fail ( UC3_038_CLOUD_ERR_TIMEOUT );
    if ( F_DONE == s_f.st ) {
        if ( s_f.cpcb.used || s_f.dpcb.used ) close_all ( !s_f.result );    /* (the result waits for the MZ) */
        return;
    }
    if ( ( OP_PUT == s_f.op ) && ( F_XFER == s_f.st ) ) put_step ( );
    if ( ( OP_GET == s_f.op ) && ( F_XFER == s_f.st ) && s_f.get_len ) {
        get_step ( 0 );
        check_done ( );                         /* (the data and 226 may have come before the rest was written) */
    }
}


/* ---------------- the state for a snapshot ---------------- */

void uc3_038_ftpc_state_save ( GByteArray *out ) {
    unicard_state_put_u8 ( out, s_f.op );
    unicard_state_put_u8 ( out, s_f.st );
    unicard_state_put_u8 ( out, s_f.what );
    unicard_state_put_u32 ( out, (uint32_t) s_f.result );
    unicard_state_put_u8 ( out, s_f.fres );
    uc3_038_pcb_state_save ( &s_f.cpcb, out );
    uc3_038_pcb_state_save ( &s_f.dpcb, out );
    unicard_state_put_bytes ( out, s_f.addr, 4 );
    unicard_state_put_u16 ( out, s_f.port );
    unicard_state_put_u16 ( out, s_f.dport );
    unicard_state_put_u32 ( out, s_f.t_last );
    unicard_state_put_bytes ( out, s_f.host, sizeof ( s_f.host ) );
    unicard_state_put_bytes ( out, s_f.user, sizeof ( s_f.user ) );
    unicard_state_put_bytes ( out, s_f.pass, sizeof ( s_f.pass ) );
    unicard_state_put_bytes ( out, s_f.path, sizeof ( s_f.path ) );
    unicard_state_put_bytes ( out, s_f.line, sizeof ( s_f.line ) );
    unicard_state_put_u8 ( out, s_f.line_len );
    unicard_state_put_u16 ( out, s_f.multi );
    unicard_state_put_u8 ( out, s_f.got_150 );
    unicard_state_put_u8 ( out, s_f.data_done );
    unicard_state_put_u8 ( out, s_f.reply_done );
    unicard_state_put_u8 ( out, s_f.put_eof );
    unicard_state_put_u32 ( out, s_f.total );
    unicard_state_put_u32 ( out, s_f.moved );
    unicard_state_put_u16 ( out, s_f.list_len );
    unicard_state_put_u8 ( out, s_f.list_full );
    unicard_state_put_u16 ( out, s_f.tail_len );
    unicard_state_put_u16 ( out, s_f.put_len );
    unicard_state_put_u16 ( out, s_f.put_off );
    unicard_state_put_u16 ( out, s_f.get_len );
    unicard_state_put_bytes ( out, s_gbuf, s_f.get_len );
    /* the listing buffer of the cloud: a listing of FTP, a LIST line or RNTO in its tail, an upload's piece */
    unicard_state_put_u8 ( out, ( OP_NONE != s_f.op ) ? 1 : 0 );
    if ( OP_NONE != s_f.op ) unicard_state_put_bytes ( out, uc3_038_cloud_buffer ( ), UC3_038_CLOUD_LIST_MAX );
}

void uc3_038_ftpc_state_load ( st_UNICARD_STATE_R *r ) {
    s_f.op = unicard_state_get_u8 ( r );
    s_f.st = unicard_state_get_u8 ( r );
    s_f.what = unicard_state_get_u8 ( r );
    s_f.result = (int) unicard_state_get_u32 ( r );
    s_f.fres = unicard_state_get_u8 ( r );
    uc3_038_pcb_state_load ( &s_f.cpcb, r );
    uc3_038_pcb_state_load ( &s_f.dpcb, r );
    unicard_state_get_bytes ( r, s_f.addr, 4 );
    s_f.port = unicard_state_get_u16 ( r );
    s_f.dport = unicard_state_get_u16 ( r );
    s_f.t_last = unicard_state_get_u32 ( r );
    unicard_state_get_bytes ( r, s_f.host, sizeof ( s_f.host ) );
    unicard_state_get_bytes ( r, s_f.user, sizeof ( s_f.user ) );
    unicard_state_get_bytes ( r, s_f.pass, sizeof ( s_f.pass ) );
    unicard_state_get_bytes ( r, s_f.path, sizeof ( s_f.path ) );
    unicard_state_get_bytes ( r, s_f.line, sizeof ( s_f.line ) );
    s_f.host[sizeof ( s_f.host ) - 1] = 0;
    s_f.user[sizeof ( s_f.user ) - 1] = 0;
    s_f.pass[sizeof ( s_f.pass ) - 1] = 0;
    s_f.path[sizeof ( s_f.path ) - 1] = 0;
    s_f.line_len = unicard_state_get_u8 ( r );
    if ( s_f.line_len >= FTPC_LINE ) s_f.line_len = FTPC_LINE - 1;
    s_f.multi = unicard_state_get_u16 ( r );
    s_f.got_150 = unicard_state_get_u8 ( r );
    s_f.data_done = unicard_state_get_u8 ( r );
    s_f.reply_done = unicard_state_get_u8 ( r );
    s_f.put_eof = unicard_state_get_u8 ( r );
    s_f.total = unicard_state_get_u32 ( r );
    s_f.moved = unicard_state_get_u32 ( r );
    s_f.list_len = unicard_state_get_u16 ( r );
    s_f.list_full = unicard_state_get_u8 ( r );
    s_f.tail_len = unicard_state_get_u16 ( r );
    s_f.put_len = unicard_state_get_u16 ( r );
    s_f.put_off = unicard_state_get_u16 ( r );
    s_f.get_len = unicard_state_get_u16 ( r );
    if ( s_f.get_len > FTPC_GET_BUF ) {
        s_f.get_len = 0;
        r->err = 1;
    }
    unicard_state_get_bytes ( r, s_gbuf, s_f.get_len );
    if ( unicard_state_get_u8 ( r ) ) unicard_state_get_bytes ( r, uc3_038_cloud_buffer ( ), UC3_038_CLOUD_LIST_MAX );
    if ( ( s_f.list_len > UC3_038_CLOUD_LIST_MAX ) || ( s_f.tail_len > FTPC_TAIL ) || ( s_f.put_len > FTPC_PUT_STEP )
         || ( s_f.put_off > s_f.put_len ) || ( s_f.st > F_DONE ) || ( s_f.op > OP_CMD ) ) r->err = 1;
    s_buf = uc3_038_cloud_buffer ( );
    s_file = NULL;
    if ( OP_GET == s_f.op ) s_file = uc3_038_repo_cloud_fil ( );
    else if ( OP_PUT == s_f.op ) s_file = uc3_038_repo_copy_in_fil ( );
    if ( ( OP_GET == s_f.op || OP_PUT == s_f.op ) && !s_file ) r->err = 1;
}
