/* MHFU-Android -- keeping the saves safe: files written whole or not at all, the
 * last MHFU_SAVES_KEPT saves kept as backups, and going back to one of them.
 * Shared by the game (utility.c, the windows' menus) and the launcher.
 *
 * `root` is a profile's folder. Its saves are root/ms/PSP/SAVEDATA/<save>/, their
 * backups root/save-backups/<save>/<number>-<when it was saved>/, where neither the
 * game nor Android's save folder (SaveSync) looks. */
#ifndef MHFU_SAVEKEEP_H
#define MHFU_SAVEKEEP_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MHFU_SAVES_KEPT 6           /* backups of each save */
#define MHFU_SAVES_LIST 24          /* enough for mhfu_saves_list: more saves than the game has */

typedef struct {
    char save[48];                  /* the save's folder name (ULUS10391) */
    char id[48];                    /* the backup's folder name */
    long long seq;                  /* counts up: a higher one was put aside later */
    int year, month, day, hour, minute, second;     /* when it was saved, local time */
} mhfu_save_backup;

/* Paths are UTF-8 (the launcher). By default Windows' own code page, as argv has them. */
void mhfu_saves_paths_utf8(void);

/* Held around writing or deleting a save. 0: not held, a save was restored and this
 * game still has the other one in memory, so nothing more may be written. */
int  mhfu_saves_begin(void);
void mhfu_saves_end(void);

/* The file, through a ".part" beside it that takes its place once it is on the disk.
 * -1: the file is as it was. */
int  mhfu_file_put(const char *path, const void *data, size_t n);

/* Puts the save's files aside as its newest backup, then drops the oldest ones over
 * MHFU_SAVES_KEPT. 1 done, 0 nothing to do (no save, or the newest is the same), -1 failed. */
int  mhfu_saves_backup(const char *root, const char *save);

/* The backups, newest first; how many. */
int  mhfu_saves_list(const char *root, mhfu_save_backup *out, int max);

/* When the save there is now was saved, in *out; 0 if there is none. */
int  mhfu_saves_current(const char *root, const char *save, mhfu_save_backup *out);

/* Back to a backup. The save there is now becomes a backup first, or nothing is changed.
 * freeze: the caller is the running game, which must end now (see mhfu_saves_begin).
 * 0 done; -1 failed, `err` says why. */
int  mhfu_saves_restore(const char *root, const mhfu_save_backup *b, int freeze, char *err, size_t cap);

/* A save from elsewhere (the cloud), whole in memory, takes the place of the one there
 * is now, which becomes a backup first, or nothing is changed. 0 done; -1: `err`. */
typedef struct { const char *name; const void *data; size_t size; } mhfu_save_file;
int  mhfu_saves_take(const char *root, const char *save, const mhfu_save_file *f, int n, char *err, size_t cap);
/* ... or only becomes the newest backup, saved at `when`. 0 done, -1 failed. */
int  mhfu_saves_take_aside(const char *root, const char *save, const mhfu_save_file *f, int n, const mhfu_save_backup *when);

/* "28 Dec 2026, 17:40:05" */
void mhfu_saves_when(const mhfu_save_backup *b, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
