/* MHFU-Android -- sceUtility dialogs: savedata, system messages and the
 * on-screen keyboard.
 *
 * On a PSP these are system screens drawn over the game. Here there is no
 * screen: each request is carried out the moment it starts and the dialog
 * then reports itself finished. A message is printed to the log (and yes/no
 * questions are answered yes); savedata goes to the memory stick folder,
 * <root>/ms/PSP/SAVEDATA/<gameName><saveName>/.
 *
 * Saves are stored as the game hands them over, unencrypted: the PSP
 * encrypts savedata in the firmware, and the firmware is us (PPSSPP reads
 * plain saves too). A save from a real PSP or PPSSPP (encrypted) is decrypted
 * when it loads (chnnlsv.c, over libkirk); one that will not decrypt is set
 * aside whole. Before a save is replaced or deleted it is put aside as a backup,
 * and its files are written whole or not at all (savekeep.c).
 *
 * Every dialog follows the same status sequence the games poll for:
 * InitStart -> INITIALIZE -> RUNNING -> FINISHED, ShutdownStart -> SHUTDOWN
 * -> NONE. Each GetStatus moves it one step, so a game that waits for any of
 * them sees it. Struct offsets follow PPSSPP's Core/Dialog. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "psprecomp/hle.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define mkdir_one(p) _mkdir(p)
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif
#else
#include <dirent.h>
#include <unistd.h>
#define mkdir_one(p) mkdir((p), 0777)
#endif

#include "savekeep.h"
#include "utility.h"
#include "window.h"
#include "chnnlsv.h"

enum { ST_NONE, ST_INIT, ST_RUNNING, ST_FINISHED, ST_SHUTDOWN };

#define SCE_ERROR_UTILITY_INVALID_STATUS 0x80110001u

#define SD_ERR_LOAD_NO_DATA      0x80110307u
#define SD_ERR_LOAD_PARAM        0x80110308u
#define SD_ERR_RW_NO_DATA        0x80110327u
#define SD_ERR_RW_FILE_NOT_FOUND 0x80110329u
#define SD_ERR_SAVE_ACCESS       0x80110385u
#define SD_ERR_SAVE_PARAM        0x80110388u
#define SD_ERR_DELETE_NO_DATA    0x80110347u
#define SD_ERR_SIZES_NO_DATA     0x801103C7u
#define SD_ERR_TYPE              0x80110300u

#define MS_CLUSTER   32768u
#define MS_FREE      (1024ull * 1024 * 1024)

/* SceUtilitySavedataParam */
enum {
    P_RESULT = 28, P_MODE = 48, P_OVERWRITE = 56, P_GAME = 60, P_SAVE = 76, P_SAVELIST = 96,
    P_FILE = 100, P_DATABUF = 116, P_DATABUFSIZE = 120, P_DATASIZE = 124,
    P_SFO_TITLE = 128, P_SFO_SAVETITLE = 256, P_SFO_DETAIL = 384, P_SFO_PARENTAL = 1408,
    P_ICON0 = 1412, P_ICON1 = 1428, P_PIC1 = 1444, P_SND0 = 1460,
    P_FOCUS = 1480, P_MSFREE = 1488, P_MSDATA = 1492, P_UTILDATA = 1496, P_KEY = 1500,
    P_IDLIST = 1524, P_FILELIST = 1528, P_SIZEINFO = 1532
};

static const char *const k_mode_name[] = {
    "AUTOLOAD", "AUTOSAVE", "LOAD", "SAVE", "LISTLOAD", "LISTSAVE", "LISTDELETE",
    "LISTALLDELETE", "SIZES", "AUTODELETE", "DELETE", "LIST", "FILES", "MAKEDATASECURE",
    "MAKEDATA", "READDATASECURE", "READDATA", "WRITEDATASECURE", "WRITEDATA",
    "ERASESECURE", "ERASE", "DELETEDATA", "GETSIZE",
};

static char g_ms[600];          /* <root>/ms */
static char g_ms_root[600] = "."; /* <root> */
static char g_save_name[48];    /* the save last read or written: its folder's name */

typedef struct { int status; uint32_t param; } dialog;
static dialog g_save, g_msg, g_osk;
static char g_osk_text[64] = "Hunter";

/* ---- helpers --------------------------------------------------------------- */

static void guest_str(uint32_t at, char *out, size_t cap) {
    size_t i = 0;
    for (; i + 1 < cap; i++) {
        out[i] = (char)psp_read8(at + (uint32_t)i);
        if (!out[i]) break;
    }
    out[i] = 0;
}

static void put_str(uint32_t at, const char *s, size_t cap) {
    size_t i = 0;
    for (; i + 1 < cap && s[i]; i++) psp_write8(at + (uint32_t)i, (uint8_t)s[i]);
    for (; i < cap; i++) psp_write8(at + (uint32_t)i, 0);
}

static void mkdirs(const char *path) {
    char tmp[800];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char c = *p;
            *p = 0;
            mkdir_one(tmp);
            *p = c;
        }
    }
    mkdir_one(tmp);
}

static int dir_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static long file_size(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && !S_ISDIR(st.st_mode) ? (long)st.st_size : -1;
}

static int write_file(const char *path, uint32_t buf, uint32_t size) {
    const void *p = size ? psp_mem_ptr(buf, size) : NULL;
    return size && !p ? -1 : mhfu_file_put(path, p, size);
}

/* The file already holds exactly this. */
static int file_is(const char *path, uint32_t buf, uint32_t size) {
    const uint8_t *p = size ? (const uint8_t *)psp_mem_ptr(buf, size) : NULL;
    FILE *f = p && file_size(path) == (long)size ? fopen(path, "rb") : NULL;
    if (!f) return 0;
    char x[4096];
    uint32_t at = 0;
    for (size_t n; at < size && (n = fread(x, 1, sizeof x, f)) > 0 && n <= size - at && !memcmp(x, p + at, n);) at += (uint32_t)n;
    fclose(f);
    return at == size;
}

static const char *last_part(const char *dir) {
    const char *s = strrchr(dir, '/');
    return s ? s + 1 : dir;
}

/* Reads up to `cap` bytes into guest memory; the file's size, or -1. */
static long read_file(const char *path, uint32_t buf, uint32_t cap) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint32_t take = (uint32_t)n < cap ? (uint32_t)n : cap;
    void *p = take ? psp_mem_ptr(buf, take) : NULL;
    if (take && (!p || fread(p, 1, take, f) != take)) n = -1;
    fclose(f);
    return n;
}

/* Callback per file name in a directory; nonzero from fn stops. */
static void each_entry(const char *dir, int want_dirs, void (*fn)(const char *name, void *ctx), void *ctx) {
#ifdef _WIN32
    char pat[800];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (is_dir == want_dirs) fn(fd.cFileName, ctx);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[1100];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (dir_exists(p) == want_dirs) fn(e->d_name, ctx);
    }
    closedir(d);
#endif
}

static void space_text(uint64_t bytes, char out[8]) {
    char t[32];
    if (bytes < 1024ull * 1024) snprintf(t, sizeof t, "%u KB", (unsigned)(bytes / 1024));
    else snprintf(t, sizeof t, "%u MB", (unsigned)(bytes / (1024 * 1024)));
    memcpy(out, t, 7);
    out[7] = 0;
}

static uint32_t clusters(uint64_t bytes) { return (uint32_t)((bytes + MS_CLUSTER - 1) / MS_CLUSTER); }

/* ScePspDateTime: u16 year, month, day, hour, minute, second; u32 us. */
static void put_time(uint32_t at, time_t t) {
    struct tm *tm = localtime(&t);
    if (!tm) return;
    psp_write16(at,      (uint16_t)(tm->tm_year + 1900));
    psp_write16(at + 2,  (uint16_t)(tm->tm_mon + 1));
    psp_write16(at + 4,  (uint16_t)tm->tm_mday);
    psp_write16(at + 6,  (uint16_t)tm->tm_hour);
    psp_write16(at + 8,  (uint16_t)tm->tm_min);
    psp_write16(at + 10, (uint16_t)tm->tm_sec);
    psp_write32(at + 12, 0);
}

/* ---- PARAM.SFO ------------------------------------------------------------- */

/* The save's description, in the PSP's own SFO format, so a save folder looks
 * like one: TITLE, SAVEDATA_TITLE, SAVEDATA_DETAIL, SAVEDATA_DIRECTORY,
 * PARENTAL_LEVEL and CATEGORY. */
static void write_sfo(const char *path, uint32_t p, const char *dirname) {
    char title[129], stitle[129], detail[1025];
    guest_str(p + P_SFO_TITLE, title, sizeof title);
    guest_str(p + P_SFO_SAVETITLE, stitle, sizeof stitle);
    guest_str(p + P_SFO_DETAIL, detail, sizeof detail);
    struct { const char *key; const char *s; uint32_t num; uint32_t max; } k[] = {
        { "CATEGORY", "MS", 0, 4 },
        { "PARENTAL_LEVEL", NULL, psp_read8(p + P_SFO_PARENTAL), 4 },
        { "SAVEDATA_DETAIL", detail, 0, 1024 },
        { "SAVEDATA_DIRECTORY", dirname, 0, 64 },
        { "SAVEDATA_TITLE", stitle, 0, 128 },
        { "TITLE", title, 0, 128 },
    };
    const int n = (int)(sizeof k / sizeof k[0]);
    uint8_t buf[4096];
    memset(buf, 0, sizeof buf);
    uint32_t keys = 20 + 16 * (uint32_t)n, klen = 0;
    for (int i = 0; i < n; i++) klen += (uint32_t)strlen(k[i].key) + 1;
    uint32_t data = (keys + klen + 3) & ~3u, koff = 0, doff = 0;
    for (int i = 0; i < n; i++) {
        uint8_t *e = buf + 20 + 16 * i;
        uint32_t len = k[i].s ? (uint32_t)strlen(k[i].s) + 1 : 4;
        e[0] = (uint8_t)koff; e[1] = (uint8_t)(koff >> 8);
        e[2] = 4; e[3] = k[i].s ? 2 : 4;                  /* utf-8 string / u32 */
        memcpy(e + 4, &len, 4);
        memcpy(e + 8, &k[i].max, 4);
        memcpy(e + 12, &doff, 4);
        strcpy((char *)buf + keys + koff, k[i].key);
        if (k[i].s) memcpy(buf + data + doff, k[i].s, len - 1);
        else memcpy(buf + data + doff, &k[i].num, 4);
        koff += (uint32_t)strlen(k[i].key) + 1;
        doff += k[i].max;
    }
    memcpy(buf, "\0PSF", 4);
    uint32_t ver = 0x0101, cnt = (uint32_t)n;
    memcpy(buf + 4, &ver, 4);
    memcpy(buf + 8, &keys, 4);
    memcpy(buf + 12, &data, 4);
    memcpy(buf + 16, &cnt, 4);
    if (mhfu_file_put(path, buf, data + doff) != 0) printf("savedata: %s was not written\n", path);
}

/* ---- savedata ---------------------------------------------------------------- */

/* A save name of exactly "<>" means no name: the folder is the game ID alone,
 * as in PPSSPP's SavedataParam::GetSaveName. MHFU saves as ULES01213 this way;
 * taken literally, "<>" is not a valid Windows file name and every save failed. */
static void save_dir(uint32_t p, const char *save_name, char *out, size_t cap) {
    char game[14];
    guest_str(p + P_GAME, game, sizeof game);
    if (strcmp(save_name, "<>") == 0) save_name = "";
    snprintf(out, cap, "%s/PSP/SAVEDATA/%s%s", g_ms, game, save_name);
}

/* LISTLOAD and friends name the saves to choose from; with no screen to
 * choose on, the focus decides, and the default is the first that exists
 * (or, to save, the first that does not). */
static int pick_save(uint32_t p, int want_existing, char *out, size_t cap) {
    uint32_t list = psp_read32(p + P_SAVELIST);
    char name[21], dir[800];
    guest_str(p + P_SAVE, name, sizeof name);
    if (!list) { snprintf(out, cap, "%s", name); return 0; }
    uint32_t focus = psp_read32(p + P_FOCUS);
    char first[21] = "";
    for (int i = 0; i < 256; i++) {
        char n[21];
        guest_str(list + 20 * (uint32_t)i, n, sizeof n);
        if (!n[0]) break;
        if (!first[0]) snprintf(first, sizeof first, "%s", n);
        if (focus == 0 && strcmp(n, name) == 0) { snprintf(out, cap, "%s", n); return 0; }
        save_dir(p, n, dir, sizeof dir);
        if (dir_exists(dir) == want_existing) { snprintf(out, cap, "%s", n); return 0; }
    }
    if (want_existing) return -1;
    snprintf(out, cap, "%s", first[0] ? first : name);
    return 0;
}

/* A save name with "<>" in it matches any save whose name starts with the
 * part before it; the first existing one is used. 0 if one was found. */
struct wild_ctx { char prefix[40]; size_t glen; char found[21]; };
static void wild_one(const char *name, void *ctx) {
    struct wild_ctx *c = (struct wild_ctx *)ctx;
    if (!c->found[0] && strncmp(name, c->prefix, strlen(c->prefix)) == 0)
        snprintf(c->found, sizeof c->found, "%s", name + c->glen);
}

static int resolve_wild(uint32_t p, char *name, size_t cap) {
    char *w = strstr(name, "<>");
    if (!w || strcmp(name, "<>") == 0) return 0;   /* "<>" alone is no name: see save_dir */
    struct wild_ctx c;
    memset(&c, 0, sizeof c);
    char game[14], base[700];
    guest_str(p + P_GAME, game, sizeof game);
    *w = 0;
    snprintf(c.prefix, sizeof c.prefix, "%s%s", game, name);
    c.glen = strlen(game);
    snprintf(base, sizeof base, "%s/PSP/SAVEDATA", g_ms);
    each_entry(base, 1, wild_one, &c);
    if (!c.found[0]) return -1;
    snprintf(name, cap, "%s", c.found);
    return 0;
}

/* One value of a save's PARAM.SFO, copied into out (up to cap bytes); its
 * length, or -1 when there is none. */
static int sfo_value(const char *dir, const char *want, uint8_t *out, int cap) {
    char path[900];
    snprintf(path, sizeof path, "%s/PARAM.SFO", dir);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    static uint8_t buf[16384];
    const size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    if (n < 20 || memcmp(buf, "\0PSF", 4)) return -1;
    uint32_t keys, data, cnt;
    memcpy(&keys, buf + 8, 4); memcpy(&data, buf + 12, 4); memcpy(&cnt, buf + 16, 4);
    for (uint32_t i = 0; i < cnt && 20 + 16 * i + 16 <= n; i++) {
        const uint8_t *e = buf + 20 + 16 * i;
        const uint32_t ko = (uint32_t)e[0] | (uint32_t)e[1] << 8;
        uint32_t len, off;
        memcpy(&len, e + 4, 4); memcpy(&off, e + 12, 4);
        if (keys + ko >= n || strcmp((const char *)buf + keys + ko, want)) continue;
        if (data + off >= n) return -1;
        if (len > n - (data + off)) len = (uint32_t)(n - (data + off));
        const int k = (int)len < cap ? (int)len : cap;
        memcpy(out, buf + data + off, (size_t)k);
        return (int)len;
    }
    return -1;
}

/* A save the PSP's firmware encrypted (a real PSP's, or PPSSPP's with its
 * default "encrypt savedata"): PARAM.SFO's SAVEDATA_PARAMS says so, and how,
 * in its first byte (PPSSPP's GetSaveCryptMode). 0 for a plain save. */
static int sfo_crypt_mode(const char *dir) {
    uint8_t p[128];
    if (sfo_value(dir, "SAVEDATA_PARAMS", p, sizeof p) <= 0) return 0;
    switch (p[0]) {
    case 0x00: return 0;
    case 0x21: return 3;
    case 0x41: return 5;
    default: return 1;
    }
}

/* The hash SAVEDATA_FILE_LIST keeps for a file (entries of 32 bytes: name
 * [13], hash [16], padding); 1 if there is one. */
static int sfo_file_hash(const char *dir, const char *file, uint8_t hash[16]) {
    static uint8_t list[3168];
    const int n = sfo_value(dir, "SAVEDATA_FILE_LIST", list, sizeof list);
    for (int i = 0; i + 32 <= n && i + 32 <= (int)sizeof list; i += 32)
        if (list[i] && strncmp((const char *)list + i, file, 13) == 0) { memcpy(hash, list + i + 13, 16); return 1; }
    return 0;
}

/* An encrypted save file, decrypted into the game's buffer (chnnlsv.c), with
 * the game's own key: the file's mode first, then the others, each checked
 * against the hash PARAM.SFO keeps (as PPSSPP's LoadCryptedSave does). The
 * plain length, or -1. */
static long load_encrypted(const char *dir, const char *file, int mode, uint32_t p) {
    char path[900];
    snprintf(path, sizeof path, "%s/%s", dir, file);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0x10 || size > 64L << 20) { fclose(f); return -1; }
    uint8_t *raw = (uint8_t *)malloc((size_t)size + 16), *work = (uint8_t *)malloc((size_t)size + 16);
    const size_t got = raw ? fread(raw, 1, (size_t)size, f) : 0;
    fclose(f);
    if (!raw || !work || got != (size_t)size) { free(raw); free(work); return -1; }
    uint8_t key[16], hash[16];
    for (int i = 0; i < 16; i++) key[i] = psp_read8(p + P_KEY + (uint32_t)i);
    const int has_hash = sfo_file_hash(dir, file, hash);
    const int modes[4] = { mode, 5, 3, 1 };
    long plain = -1;
    for (int pass = 0; pass < (has_hash ? 2 : 1) && plain < 0; pass++)
        for (int m = 0; m < 4 && plain < 0; m++) {
            if (m && modes[m] == mode) continue;
            memset(work, 0, (size_t)size + 16);
            memcpy(work, raw, (size_t)size);
            int len = (int)size;
            /* pass 0 checks the hash; pass 1 (only the file's mode) as PPSSPP: without */
            if (pass == 1 && m) break;
            if (mhfu_save_decrypt(modes[m], work, &len, modes[m] > 1 ? key : NULL,
                                  pass == 0 && has_hash ? hash : NULL) == 0) {
                const uint32_t buf = psp_read32(p + P_DATABUF), cap = psp_read32(p + P_DATABUFSIZE);
                if ((uint32_t)len <= cap && psp_mem_write_block(buf, work, (uint32_t)len) == 0) {
                    plain = len;
                    printf("savedata: %s decrypted (mode %d%s), %d bytes\n", path, modes[m],
                           pass == 0 && has_hash ? ", hash checked" : ", hash not checked", len);
                }
            }
        }
    free(raw);
    free(work);
    return plain;
}

/* Same files, same bytes, in two save folders (no subfolders in a save). */
struct same_ctx { const char *a, *b; int same, n; };
static void same_one(const char *name, void *ctx) {
    struct same_ctx *c = (struct same_ctx *)ctx;
    if (!c->same) return;
    char pa[900], pb[900];
    snprintf(pa, sizeof pa, "%s/%s", c->a, name);
    snprintf(pb, sizeof pb, "%s/%s", c->b, name);
    FILE *fa = fopen(pa, "rb"), *fb = fopen(pb, "rb");
    if (!fa || !fb) c->same = 0;
    while (c->same) {
        char x[4096], y[4096];
        const size_t na = fread(x, 1, sizeof x, fa), nb = fread(y, 1, sizeof y, fb);
        if (na != nb || memcmp(x, y, na)) c->same = 0;
        if (!na) break;
    }
    if (fa) fclose(fa);
    if (fb) fclose(fb);
    c->n++;
}
static int same_save(const char *a, const char *b) {
    struct same_ctx c = { a, b, 1, 0 }, d = { b, a, 1, 0 };
    each_entry(a, 0, same_one, &c);
    each_entry(b, 0, same_one, &d);
    return c.same && d.same && c.n == d.n;
}
static void rm_one(const char *name, void *ctx) {
    char p[900];
    snprintf(p, sizeof p, "%s/%s", (const char *)ctx, name);
    remove(p);
}

/* Out of the game's way, kept whole (renamed, never deleted), so that a new
 * save does not overwrite it, with a word on the screen. Android's save folder
 * (SaveSync) brings the same save back at every start: a copy identical to
 * one already set aside goes (the original is still in that folder). */
static void set_aside_encrypted(const char *dir) {
    char to[900];
    for (int i = 0; i < 100; i++) {
        snprintf(to, sizeof to, i ? "%s.encrypted-%d" : "%s.encrypted", dir, i);
        if (dir_exists(to) && same_save(dir, to)) {
            each_entry(dir, 0, rm_one, (void *)dir);
#ifdef _WIN32
            _rmdir(dir);
#else
            rmdir(dir);
#endif
            break;
        }
        if (!dir_exists(to) && rename(dir, to) == 0) break;
    }
    printf("savedata: %s is encrypted (from a PSP or PPSSPP) and did not decrypt with this game's key; "
           "moved to %s\n", dir, to);
    mhfu_window_notify("SAVE DATA", "This save could not be read",
                       "It is encrypted (from a PSP or PPSSPP) and did not decrypt. It was kept, set aside.", NULL);
}

static uint32_t sd_load(uint32_t p, int list_mode) {
    char name[21], dir[800], file[14], path[900];
    if (list_mode ? pick_save(p, 1, name, sizeof name) != 0 : (guest_str(p + P_SAVE, name, sizeof name), 0))
        return SD_ERR_LOAD_NO_DATA;
    if (resolve_wild(p, name, sizeof name) != 0) return SD_ERR_LOAD_NO_DATA;
    put_str(p + P_SAVE, name, 20);
    save_dir(p, name, dir, sizeof dir);
    if (!dir_exists(dir)) return SD_ERR_LOAD_NO_DATA;
    snprintf(g_save_name, sizeof g_save_name, "%s", last_part(dir));
    guest_str(p + P_FILE, file, sizeof file);
    const int crypt = sfo_crypt_mode(dir);
    if (crypt && file[0]) {
        /* From a PSP or PPSSPP: decrypted as the firmware would. The next save
         * writes it plain, which PPSSPP reads as well. */
        const long n = load_encrypted(dir, file, crypt, p);
        if (n < 0) { set_aside_encrypted(dir); return SD_ERR_LOAD_NO_DATA; }
        psp_write32(p + P_DATASIZE, (uint32_t)n);
        printf("savedata: loaded %s\n", dir);
        return 0;
    }
    if (file[0]) {
        snprintf(path, sizeof path, "%s/%s", dir, file);
        long n = read_file(path, psp_read32(p + P_DATABUF), psp_read32(p + P_DATABUFSIZE));
        if (n < 0) return SD_ERR_LOAD_NO_DATA;
        psp_write32(p + P_DATASIZE, (uint32_t)n);
    }
    printf("savedata: loaded %s\n", dir);
    return 0;
}

static uint32_t save_files(uint32_t p, int list_mode) {
    char name[21], dir[800], file[14], path[900], game[14];
    if (list_mode) pick_save(p, 0, name, sizeof name);
    else guest_str(p + P_SAVE, name, sizeof name);
    put_str(p + P_SAVE, name, 20);
    save_dir(p, name, dir, sizeof dir);
    mkdirs(dir);
    if (!dir_exists(dir)) return SD_ERR_SAVE_ACCESS;
    snprintf(g_save_name, sizeof g_save_name, "%s", last_part(dir));
    guest_str(p + P_FILE, file, sizeof file);
    if (file[0]) {
        const uint32_t buf = psp_read32(p + P_DATABUF), size = psp_read32(p + P_DATASIZE);
        snprintf(path, sizeof path, "%s/%s", dir, file);
        /* The one it replaces, first. Without a backup the game still saves. */
        if (!file_is(path, buf, size)) {
            const int r = mhfu_saves_backup(g_ms_root, g_save_name);
            if (r > 0) printf("savedata: the save before this one is kept as a backup\n");
            else if (r < 0) {
                printf("savedata: no backup could be made\n");
                mhfu_window_notify("SAVE DATA", "No backup was made", "The game saved, but the save before it could not be kept. "
                                   "Is the disk full?", NULL);
            }
        }
        if (write_file(path, buf, size) != 0) {
            printf("savedata: %s could not be written; it is as it was\n", path);
            mhfu_window_notify("SAVE DATA", "Not saved", "The save could not be written. The one before it is still there.", NULL);
            return SD_ERR_SAVE_ACCESS;
        }
    }
    static const struct { uint32_t off; const char *name; } k_extra[] = {
        { P_ICON0, "ICON0.PNG" }, { P_ICON1, "ICON1.PMF" }, { P_PIC1, "PIC1.PNG" }, { P_SND0, "SND0.AT3" },
    };
    for (int i = 0; i < 4; i++) {
        uint32_t buf = psp_read32(p + k_extra[i].off), size = psp_read32(p + k_extra[i].off + 8);
        if (!buf || !size) continue;
        snprintf(path, sizeof path, "%s/%s", dir, k_extra[i].name);
        write_file(path, buf, size);
    }
    guest_str(p + P_GAME, game, sizeof game);
    char dirname[40];
    snprintf(dirname, sizeof dirname, "%s%s", game, name);
    snprintf(path, sizeof path, "%s/PARAM.SFO", dir);
    write_sfo(path, p, dirname);
    printf("savedata: saved %s\n", dir);
    return 0;
}

static uint32_t sd_save(uint32_t p, int list_mode) {
    if (!mhfu_saves_begin()) {               /* gone back to another save: this one's time is over */
        printf("savedata: not saved, the game is closing to go back to another save\n");
        return SD_ERR_SAVE_ACCESS;
    }
    const uint32_t r = save_files(p, list_mode);
    mhfu_saves_end();
    return r;
}

struct del_ctx { char dir[800]; };
static void del_one(const char *name, void *ctx) {
    char p[1100];
    snprintf(p, sizeof p, "%s/%s", ((struct del_ctx *)ctx)->dir, name);
    remove(p);
}

static uint32_t sd_delete(uint32_t p, int list_mode) {
    char name[21];
    if (list_mode) { if (pick_save(p, 1, name, sizeof name) != 0) return SD_ERR_DELETE_NO_DATA; }
    else guest_str(p + P_SAVE, name, sizeof name);
    struct del_ctx c;
    save_dir(p, name, c.dir, sizeof c.dir);
    if (!dir_exists(c.dir)) return SD_ERR_DELETE_NO_DATA;
    if (!mhfu_saves_begin()) return SD_ERR_DELETE_NO_DATA;
    mhfu_saves_backup(g_ms_root, last_part(c.dir));
    each_entry(c.dir, 0, del_one, &c);
#ifdef _WIN32
    _rmdir(c.dir);
#else
    rmdir(c.dir);
#endif
    mhfu_saves_end();
    printf("savedata: deleted %s\n", c.dir);
    return 0;
}

struct size_ctx { char dir[800]; uint64_t clusters; };
static void add_size(const char *name, void *ctx) {
    struct size_ctx *c = (struct size_ctx *)ctx;
    char p[1100];
    snprintf(p, sizeof p, "%s/%s", c->dir, name);
    long n = file_size(p);
    if (n > 0) c->clusters += clusters((uint64_t)n);
}

static uint32_t sd_sizes(uint32_t p) {
    uint32_t ret = 0;
    uint32_t fr = psp_read32(p + P_MSFREE);
    if (fr) {
        psp_write32(fr, MS_CLUSTER);
        psp_write32(fr + 4, (uint32_t)(MS_FREE / MS_CLUSTER));
        psp_write32(fr + 8, (uint32_t)(MS_FREE / 1024));
        char t[8]; space_text(MS_FREE, t);
        put_str(fr + 12, t, 8);
    }
    uint32_t md = psp_read32(p + P_MSDATA);
    if (md) {
        char game[14], name[21];
        guest_str(md, game, sizeof game);
        guest_str(md + 16, name, sizeof name);
        struct size_ctx c = { "", 0 };
        snprintf(c.dir, sizeof c.dir, "%s/PSP/SAVEDATA/%s%s", g_ms, game, strcmp(name, "<>") ? name : "");
        uint32_t info = md + 36;
        char t[8] = "";
        if (dir_exists(c.dir)) {
            each_entry(c.dir, 0, add_size, &c);
            space_text(c.clusters * MS_CLUSTER, t);
        } else {
            ret = SD_ERR_SIZES_NO_DATA;
        }
        psp_write32(info, (uint32_t)c.clusters);
        psp_write32(info + 4, (uint32_t)(c.clusters * MS_CLUSTER / 1024));
        put_str(info + 8, t, 8);
        psp_write32(info + 16, (uint32_t)(c.clusters * MS_CLUSTER / 1024));
        put_str(info + 20, t, 8);
    }
    uint32_t ud = psp_read32(p + P_UTILDATA);
    if (ud) {
        uint64_t total = 2 * (uint64_t)MS_CLUSTER;               /* directory + SFO */
        if (psp_read8(p + P_FILE)) total += (uint64_t)clusters(psp_read32(p + P_DATASIZE)) * MS_CLUSTER;
        const uint32_t extra[4] = { P_ICON0, P_ICON1, P_PIC1, P_SND0 };
        for (int i = 0; i < 4; i++) total += (uint64_t)clusters(psp_read32(p + extra[i] + 8)) * MS_CLUSTER;
        char t[8]; space_text(total, t);
        psp_write32(ud, (uint32_t)(total / MS_CLUSTER));
        psp_write32(ud + 4, (uint32_t)(total / 1024));
        put_str(ud + 8, t, 8);
        psp_write32(ud + 16, (uint32_t)(total / 1024));
        put_str(ud + 20, t, 8);
    }
    return ret;
}

/* LIST: the game's saves whose names start with gameName (and saveName,
 * unless it is "<>"). SceUtilitySavedataIdListEntry is 72 bytes. */
struct list_ctx { char prefix[40]; size_t glen; uint32_t entries, max, count; char base[800]; };
static void list_one(const char *name, void *ctx) {
    struct list_ctx *c = (struct list_ctx *)ctx;
    size_t pl = strlen(c->prefix);
    if (strncmp(name, c->prefix, pl) != 0 || c->count >= c->max) return;
    uint32_t e = c->entries + 72 * c->count++;
    char p[1100];
    snprintf(p, sizeof p, "%s/%s", c->base, name);
    struct stat st;
    time_t t = stat(p, &st) == 0 ? st.st_mtime : time(NULL);
    psp_write32(e, 0x11FF);
    put_time(e + 4, t); put_time(e + 20, t); put_time(e + 36, t);
    put_str(e + 52, name + c->glen, 20);                /* the save name, without the game's */
}

static uint32_t sd_list(uint32_t p) {
    uint32_t il = psp_read32(p + P_IDLIST);
    if (!il) return SD_ERR_LOAD_PARAM;
    char game[14], name[21];
    guest_str(p + P_GAME, game, sizeof game);
    guest_str(p + P_SAVE, name, sizeof name);
    struct list_ctx c;
    memset(&c, 0, sizeof c);
    snprintf(c.prefix, sizeof c.prefix, "%s", game);
    c.entries = psp_read32(il + 8);
    c.max = psp_read32(il);
    snprintf(c.base, sizeof c.base, "%s/PSP/SAVEDATA", g_ms);
    c.glen = strlen(game);
    /* "<>" in the save name matches anything from there on. */
    char *wild = strstr(name, "<>");
    if (wild) *wild = 0;
    strncat(c.prefix, name, sizeof c.prefix - strlen(c.prefix) - 1);
    if (c.entries) each_entry(c.base, 1, list_one, &c);
    psp_write32(il + 4, c.count);
    return 0;
}

/* FILES: the normal files of one save. SceUtilitySavedataFileListEntry is
 * 80 bytes. Secure files are listed as normal ones; nothing here encrypts. */
struct files_ctx { char dir[800]; uint32_t entries, max, count; };
static void files_one(const char *name, void *ctx) {
    struct files_ctx *c = (struct files_ctx *)ctx;
    if (!strcmp(name, "PARAM.SFO") || c->count >= c->max) return;
    uint32_t e = c->entries + 80 * c->count++;
    char p[1100];
    snprintf(p, sizeof p, "%s/%s", c->dir, name);
    long n = file_size(p);
    time_t t = time(NULL);
    psp_write32(e, 0x21FF);
    psp_write32(e + 4, 0);
    psp_write32(e + 8, (uint32_t)(n > 0 ? n : 0));
    psp_write32(e + 12, 0);
    put_time(e + 16, t); put_time(e + 32, t); put_time(e + 48, t);
    put_str(e + 64, name, 16);
}

static uint32_t sd_files(uint32_t p) {
    uint32_t fl = psp_read32(p + P_FILELIST);
    if (!fl) return SD_ERR_RW_FILE_NOT_FOUND;
    char name[21];
    guest_str(p + P_SAVE, name, sizeof name);
    struct files_ctx c;
    memset(&c, 0, sizeof c);
    save_dir(p, name, c.dir, sizeof c.dir);
    if (!dir_exists(c.dir)) return SD_ERR_RW_NO_DATA;
    c.entries = psp_read32(fl + 28);
    c.max = psp_read32(fl + 4);
    if (c.entries) each_entry(c.dir, 0, files_one, &c);
    psp_write32(fl + 12, 0);
    psp_write32(fl + 16, c.count);
    psp_write32(fl + 20, 0);
    return 0;
}

/* READDATA/WRITEDATA and the rest: one file of a save, no screens. */
static uint32_t sd_readdata(uint32_t p) {
    char name[21], dir[800], file[14], path[900];
    guest_str(p + P_SAVE, name, sizeof name);
    save_dir(p, name, dir, sizeof dir);
    if (!dir_exists(dir)) return SD_ERR_RW_NO_DATA;
    guest_str(p + P_FILE, file, sizeof file);
    snprintf(path, sizeof path, "%s/%s", dir, file);
    long n = read_file(path, psp_read32(p + P_DATABUF), psp_read32(p + P_DATABUFSIZE));
    if (n < 0) return SD_ERR_RW_FILE_NOT_FOUND;
    psp_write32(p + P_DATASIZE, (uint32_t)n);
    return 0;
}

static uint32_t sd_getsize(uint32_t p) {
    uint32_t si = psp_read32(p + P_SIZEINFO);
    char name[21], dir[800];
    guest_str(p + P_SAVE, name, sizeof name);
    save_dir(p, name, dir, sizeof dir);
    if (si) {
        psp_write32(si + 16, MS_CLUSTER);
        psp_write32(si + 20, (uint32_t)(MS_FREE / MS_CLUSTER));
        psp_write32(si + 24, (uint32_t)(MS_FREE / 1024));
        char t[8]; space_text(MS_FREE, t);
        put_str(si + 28, t, 8);
        uint64_t need = 0;
        uint32_t ns = psp_read32(si), nn = psp_read32(si + 4);
        uint32_t se = psp_read32(si + 8), ne = psp_read32(si + 12);
        for (uint32_t i = 0; i < ns && se; i++) need += (uint64_t)clusters(psp_read32(se + 24 * i)) * MS_CLUSTER;
        for (uint32_t i = 0; i < nn && ne; i++) need += (uint64_t)clusters(psp_read32(ne + 24 * i)) * MS_CLUSTER;
        need += MS_CLUSTER;
        psp_write32(si + 36, (uint32_t)(need / 1024));
        space_text(need, t); put_str(si + 40, t, 8);
        psp_write32(si + 48, (uint32_t)(need / 1024));
        put_str(si + 52, t, 8);
    }
    return dir_exists(dir) ? 0 : SD_ERR_RW_NO_DATA;
}

static uint32_t savedata_run(uint32_t p) {
    uint32_t mode = psp_read32(p + P_MODE);
    char game[14], name[21], file[14];
    guest_str(p + P_GAME, game, sizeof game);
    guest_str(p + P_SAVE, name, sizeof name);
    guest_str(p + P_FILE, file, sizeof file);
    uint32_t r;
    switch (mode) {
    case 0: case 2:   r = sd_load(p, 0); break;
    case 4:           r = sd_load(p, 1); break;
    case 1: case 3:   r = sd_save(p, 0); break;
    case 5:           r = sd_save(p, 1); break;
    case 6: case 7:   r = sd_delete(p, 1); break;
    case 9: case 10: case 21: r = sd_delete(p, 0); break;
    case 8:           r = sd_sizes(p); break;
    case 11:          r = sd_list(p); break;
    case 12:          r = sd_files(p); break;
    case 13: case 14: case 17: case 18: r = sd_save(p, 0); break;
    case 15: case 16: r = sd_readdata(p); break;
    case 19: case 20: r = sd_delete(p, 0); break;
    case 22:          r = sd_getsize(p); break;
    default:          r = SD_ERR_TYPE; break;
    }
    printf("savedata: %s game \"%s\" save \"%s\" file \"%s\" -> 0x%08X\n",
           mode < sizeof k_mode_name / sizeof k_mode_name[0] ? k_mode_name[mode] : "?",
           game, name, file, r);
    return r;
}

/* ---- the dialog state machine ---------------------------------------------------- */

static int start(dialog *d, uint32_t param) {
    if (d->status != ST_NONE) return -1;
    d->param = param;
    d->status = ST_INIT;
    return 0;
}

static uint32_t step(dialog *d) {
    int s = d->status;
    if (s == ST_INIT) d->status = ST_RUNNING;
    else if (s == ST_RUNNING) d->status = ST_FINISHED;
    else if (s == ST_SHUTDOWN) d->status = ST_NONE;
    return (uint32_t)s;
}

static void dlg_shutdown(dialog *d) {
    if (d->status == ST_FINISHED || d->status == ST_RUNNING) d->status = ST_SHUTDOWN;
}

static void hle_SavedataInitStart(void) {
    uint32_t p = psp_arg(0);
    if (start(&g_save, p) != 0) { psp_ret(SCE_ERROR_UTILITY_INVALID_STATUS); return; }
    psp_write32(p + P_RESULT, savedata_run(p));
    psp_ret(0);
}
static void hle_SavedataGetStatus(void)    { psp_ret(step(&g_save)); }
static void hle_SavedataUpdate(void)       { if (g_save.status == ST_RUNNING) g_save.status = ST_FINISHED; psp_ret(0); }
static void hle_SavedataShutdownStart(void) {
    if (g_save.status != ST_FINISHED && g_save.status != ST_RUNNING) { psp_ret(SCE_ERROR_UTILITY_INVALID_STATUS); return; }
    dlg_shutdown(&g_save);
    psp_ret(0);
}

/* pspMessageDialog: common (48), result, type (0 error code, 1 text),
 * errorNum, string[512], options, buttonPressed. */
#define MSG_OPTION_YESNO 0x10
static void hle_MsgDialogInitStart(void) {
    uint32_t p = psp_arg(0);
    if (start(&g_msg, p) != 0) { psp_ret(SCE_ERROR_UTILITY_INVALID_STATUS); return; }
    uint32_t size = psp_read32(p), type = psp_read32(p + 52);
    char text[513];
    guest_str(p + 60, text, sizeof text);
    uint32_t options = size >= 580 ? psp_read32(p + 572) : 0;
    if (type == 0) printf("message dialog: error 0x%08X\n", psp_read32(p + 56));
    else printf("message dialog: \"%s\"%s\n", text, (options & MSG_OPTION_YESNO) ? " [yes/no: answered yes]" : "");
    psp_write32(p + 28, 0);                    /* common.result */
    psp_write32(p + 48, 0);
    if (size >= 580) psp_write32(p + 576, 1);  /* buttonPressed: yes / OK */
    psp_ret(0);
}
static void hle_MsgDialogGetStatus(void)   { psp_ret(step(&g_msg)); }
static void hle_MsgDialogUpdate(void)      { if (g_msg.status == ST_RUNNING) g_msg.status = ST_FINISHED; psp_ret(0); }
static void hle_MsgDialogShutdownStart(void) {
    if (g_msg.status != ST_FINISHED && g_msg.status != ST_RUNNING) { psp_ret(SCE_ERROR_UTILITY_INVALID_STATUS); return; }
    dlg_shutdown(&g_msg);
    psp_ret(0);
}

/* The on-screen keyboard. SceUtilityOskParams: common (48), fieldCount,
 * fields -> SceUtilityOskData[]: language@8, inputtype@16, lines@20,
 * desc@28, intext@32, outtextlength@36, outtext@40, result@44,
 * outtextlimit@48 (52 bytes each). Strings are UTF-16. With the window, the
 * first field is typed into a text box (window.h) and the dialog stays
 * RUNNING until it is closed; otherwise (or with --name) every field is
 * answered with the text from --name. Cancel leaves the text as it was, as
 * on the PSP. */
#define OSK_RESULT_CANCELLED 1
#define OSK_RESULT_CHANGED   2
static int g_osk_fixed;         /* --name given: never ask */
static int g_osk_asking;        /* the window's text box is open */
static void utf16_to_ascii(uint32_t at, char *out, size_t cap) {
    size_t n = 0;
    if (at) for (uint32_t c; n + 1 < cap && (c = psp_read16(at + (uint32_t)n * 2)) != 0; n++)
        out[n] = c < 0x80 ? (char)c : '?';
    out[n] = 0;
}
static void utf16_read(uint32_t at, uint16_t *out, int cap) {
    int n = 0;
    if (at) for (uint16_t c; n + 1 < cap && (c = psp_read16(at + (uint32_t)n * 2)) != 0; n++) out[n] = c;
    out[n] = 0;
}
/* Room in a field's outtext, in characters with the NUL. */
static uint32_t osk_room(uint32_t f) {
    uint32_t room = psp_read32(f + 36), limit = psp_read32(f + 48);
    if (limit && limit < room) room = limit + 1;
    return room;
}
/* Answers every field: `text` (NULL keeps each field's intext), with `result`. */
static void osk_answer(const uint16_t *text, uint32_t result, int cancelled) {
    uint32_t p = g_osk.param;
    int32_t nfields = (int32_t)psp_read32(p + 48);
    uint32_t fields = psp_read32(p + 52);
    for (int32_t i = 0; i < nfields && i < 8 && fields; i++) {
        uint32_t f = fields + (uint32_t)i * 52;
        uint16_t in[128];
        utf16_read(psp_read32(f + 32), in, 128);
        const uint16_t *src = text ? text : in;
        uint32_t out = psp_read32(f + 40), room = osk_room(f), n = 0;
        if (out && room) {
            for (; src[n] && n + 1 < room; n++) psp_write16(out + n * 2, src[n]);
            psp_write16(out + n * 2, 0);
        }
        psp_write32(f + 44, result);
        char desc[64], got[128];
        utf16_to_ascii(psp_read32(f + 28), desc, sizeof desc);
        utf16_to_ascii(out, got, sizeof got);
        printf("keyboard: \"%s\" -> \"%s\"%s\n", desc, got, cancelled ? " (cancelled)" : "");
    }
    psp_write32(p + 28, cancelled ? 1 : 0);     /* common.result */
}
static void hle_OskInitStart(void) {
    uint32_t p = psp_arg(0);
    if (start(&g_osk, p) != 0) { psp_ret(SCE_ERROR_UTILITY_INVALID_STATUS); return; }
    int32_t nfields = (int32_t)psp_read32(p + 48);
    uint32_t fields = psp_read32(p + 52);
    g_osk_asking = 0;
    if (!g_osk_fixed && nfields > 0 && fields) {
        char desc[64];
        uint16_t in[128];
        utf16_to_ascii(psp_read32(fields + 28), desc, sizeof desc);
        utf16_read(psp_read32(fields + 32), in, 128);
        uint32_t room = osk_room(fields);
        g_osk_asking = mhfu_window_ask_text(desc, in, room > 1 ? (int)room - 1 : 0) == 0;
    }
    if (!g_osk_asking) {
        uint16_t text[64];
        int n = 0;
        for (; g_osk_text[n] && n < 63; n++) text[n] = (uint8_t)g_osk_text[n];
        text[n] = 0;
        osk_answer(text, OSK_RESULT_CHANGED, 0);
    }
    psp_ret(0);
}
/* While the text box is open the dialog stays RUNNING. */
static int osk_waiting(void) {
    if (!g_osk_asking) return 0;
    uint16_t text[128];
    int n = mhfu_window_text_result(text, 128);
    if (n == -1) return 1;
    g_osk_asking = 0;
    if (n < 0) osk_answer(NULL, OSK_RESULT_CANCELLED, 1);
    else osk_answer(text, OSK_RESULT_CHANGED, 0);
    return 0;
}
static void hle_OskGetStatus(void) {
    if (g_osk.status == ST_RUNNING && osk_waiting()) { psp_ret(ST_RUNNING); return; }
    psp_ret(step(&g_osk));
}
static void hle_OskUpdate(void) {
    if (g_osk.status == ST_RUNNING && !osk_waiting()) g_osk.status = ST_FINISHED;
    psp_ret(0);
}
static void hle_OskShutdownStart(void) {
    if (g_osk.status != ST_FINISHED && g_osk.status != ST_RUNNING) { psp_ret(SCE_ERROR_UTILITY_INVALID_STATUS); return; }
    dlg_shutdown(&g_osk);
    psp_ret(0);
}

void mhfu_utility_set_osk_text(const char *text) {
    if (text && *text) { snprintf(g_osk_text, sizeof g_osk_text, "%s", text); g_osk_fixed = 1; }
}

const char *mhfu_utility_save_root(void) { return g_ms_root; }
const char *mhfu_utility_save_name(void) { return g_save_name; }

void mhfu_utility_register(const char *ms_dir) {
    snprintf(g_ms, sizeof g_ms, "%s", ms_dir ? ms_dir : "ms");
    snprintf(g_ms_root, sizeof g_ms_root, "%s", g_ms);
    char *ms = strrchr(g_ms_root, '/');
    if (ms) *ms = 0;
    else snprintf(g_ms_root, sizeof g_ms_root, ".");
    memset(&g_save, 0, sizeof g_save);
    memset(&g_msg, 0, sizeof g_msg);
    memset(&g_osk, 0, sizeof g_osk);

    psp_hle_register(0x50C4CD57, "sceUtility", "sceUtilitySavedataInitStart",     hle_SavedataInitStart);
    psp_hle_register(0x8874DBE0, "sceUtility", "sceUtilitySavedataGetStatus",     hle_SavedataGetStatus);
    psp_hle_register(0xD4B95FFB, "sceUtility", "sceUtilitySavedataUpdate",        hle_SavedataUpdate);
    psp_hle_register(0x9790B33C, "sceUtility", "sceUtilitySavedataShutdownStart", hle_SavedataShutdownStart);
    psp_hle_register(0x2AD8E239, "sceUtility", "sceUtilityMsgDialogInitStart",     hle_MsgDialogInitStart);
    psp_hle_register(0x9A1C91D7, "sceUtility", "sceUtilityMsgDialogGetStatus",     hle_MsgDialogGetStatus);
    psp_hle_register(0x95FC253B, "sceUtility", "sceUtilityMsgDialogUpdate",        hle_MsgDialogUpdate);
    psp_hle_register(0x67AF3428, "sceUtility", "sceUtilityMsgDialogShutdownStart", hle_MsgDialogShutdownStart);
    psp_hle_register(0xF6269B82, "sceUtility", "sceUtilityOskInitStart",           hle_OskInitStart);
    psp_hle_register(0xF3F76017, "sceUtility", "sceUtilityOskGetStatus",           hle_OskGetStatus);
    psp_hle_register(0x4B85C861, "sceUtility", "sceUtilityOskUpdate",              hle_OskUpdate);
    psp_hle_register(0x3DFAEBA9, "sceUtility", "sceUtilityOskShutdownStart",       hle_OskShutdownStart);
}
