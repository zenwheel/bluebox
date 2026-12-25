/* An AppleShare (AFP 2.x) client: sessions over TCP (DSI) or AppleTalk
 * (ASP over ATP), and the calls a mirrored volume needs (afp.c, asp.c). */
#ifndef AFP_H
#define AFP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct afp_session afp_session;

/* AFP result codes are negative (kFPAccessDenied -5000 ...); 0 is noErr.
 * Transport failures are -5014 (kFPMiscErr) unless a better one fits:
 * -5016 kFPNoServer (no connection), -5022 kFPSessClosed (a session lost
 * and not opened again). */

/* Connect and log in: user NULL or "" for a guest ("No User Authent"),
 * else "Cleartxt Passwrd".  host "name" or "name:port" for TCP. */
afp_session *afp_connect_tcp(const char *host, const char *user, const char *password, char *err, size_t errlen);
/* Over AppleTalk: the server's NBP name ("Appleshare:AFPServer@*"), looked
 * up and reached with the machine's AppleTalk (which must be on). */
afp_session *afp_connect_atalk(const char *nbp_name, const char *user, const char *password, char *err,
                               size_t errlen);
void afp_close(afp_session *s);
/* Tell the server the client is going to sleep (FPZzzzz, AFP 2.3 and on):
 * the server keeps the session (and any forks it is holding) alive for a
 * while, so a client that suspends and resumes need not log in again.
 * flags: 1 to ask for the longer time-out AFP 3 allows (SleepState), 0 the
 * plain notice.  -5024 kFPCallNotSupported where the server has none. */
int afp_sleep(afp_session *s, uint32_t flags);
/* Keep an idle session open: call every few seconds (it sends a tickle
 * when nothing has gone to the server for 30 seconds); servers close
 * sessions not heard from in about two minutes.  A lost session is opened
 * again by the next call anyway (its volumes too, by name), but not its
 * open forks, which no call here leaves open. */
void afp_idle(afp_session *s);
/* After resuming: the session's connection is the old process's; it is
 * opened again, logged in and its volumes opened again, on its next call,
 * as for a server's restart. */
void afp_after_resume(afp_session *s);

/* The server's attention codes (AFP 2.1: bit 15 a shutdown and bit 14 a
 * crash, the low 12 bits the minutes left; bit 13 a message waiting, for
 * afp_server_message; bit 12 "don't reconnect".  Bits 13 and 12 together
 * are AFP 2.2/3's server notification, its low bits what changed: 1 a
 * volume, whose date afp_volume_date then gives).  What the server sent
 * since the last call is read without waiting; up to max codes taken, in
 * the order they came; the count returned. */
enum { AFP_ATTN_SHUTDOWN = 0x8000, AFP_ATTN_CRASH = 0x4000, AFP_ATTN_MESSAGE = 0x2000, AFP_ATTN_NO_RECONNECT = 0x1000,
       AFP_ATTN_NOTIFY = 0x3000, AFP_ATTN_VOLUME_CHANGED = 0x0001, AFP_ATTN_MINUTES = 0x0FFF };
int afp_attentions(afp_session *s, uint16_t *codes, int max);
/* The server's message (FPGetSrvrMsg), MacRoman, NUL-terminated ("" for none). */
int afp_server_message(afp_session *s, char *out, size_t size);

/* The server's volumes (MacRoman Pascal-less names, NUL-terminated). */
int afp_volumes(afp_session *s, char (**names)[28], int *count);
int afp_open_volume(afp_session *s, const char *name, uint16_t *volid);
int afp_close_volume(afp_session *s, uint16_t vol);
/* A volume's modification date (FPGetVolParms; Mac time), which changes
 * with anything on it: an unchanged one, nothing to look at again. */
int afp_volume_date(afp_session *s, uint16_t vol, uint32_t *mod_date);

typedef struct {
    bool dir;
    uint32_t id;            /* directory ID, or file number */
    uint32_t parent;
    char name[32];          /* MacRoman, NUL-terminated */
    uint8_t finder_info[32];
    uint32_t data_len, rsrc_len; /* files */
    uint32_t create_date, modify_date; /* Mac times (seconds since 1904, local) */
} afp_entry;

/* A directory's contents (2 is a volume's root); *entries malloc'd. */
int afp_list(afp_session *s, uint16_t vol, uint32_t dir, afp_entry **entries, int *count);
/* Every file and directory on the whole volume whose long name matches
 * `name` (a substring of the name when partial, the whole name otherwise),
 * found by the server in one search (FPCatSearch, AFP 2.1 and on) rather
 * than by listing each folder.  *entries malloc'd; the search is paged
 * through for its whole result.  -5024 kFPCallNotSupported where the
 * server has no FPCatSearch. */
int afp_catsearch(afp_session *s, uint16_t vol, const char *name, bool partial, afp_entry **entries, int *count);
/* One file or directory by name in a directory. */
int afp_stat(afp_session *s, uint16_t vol, uint32_t dir, const char *name, afp_entry *out);
/* An object by its ID wherever it is now: a directory by its ID, a file by
 * its file number (FPResolveID, AFP 2.1; -5024 kFPCallNotSupported where
 * the server has none, -5034 kFPIDNotFound or -5018 when it is gone). */
int afp_stat_id(afp_session *s, uint16_t vol, uint32_t id, bool dir, afp_entry *out);
/* A whole fork read (*data malloc'd), or written (replacing it). */
int afp_read_fork(afp_session *s, uint16_t vol, uint32_t dir, const char *name, bool rsrc, uint8_t **data,
                  size_t *len);
int afp_write_fork(afp_session *s, uint16_t vol, uint32_t dir, const char *name, bool rsrc, const uint8_t *data,
                   size_t len);
int afp_set_finder_info(afp_session *s, uint16_t vol, uint32_t dir, const char *name, const uint8_t info[32]);
int afp_create_file(afp_session *s, uint16_t vol, uint32_t dir, const char *name);
int afp_create_dir(afp_session *s, uint16_t vol, uint32_t dir, const char *name, uint32_t *newid);
int afp_delete(afp_session *s, uint16_t vol, uint32_t dir, const char *name);
/* Rename and/or move (to another directory on the volume). */
int afp_move(afp_session *s, uint16_t vol, uint32_t dir, const char *name, uint32_t to_dir, const char *new_name);

#endif
