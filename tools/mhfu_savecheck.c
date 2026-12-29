/* Checks host/savekeep.c without the game: mhfu_savecheck DIR (an empty folder to work in). */
#include "savekeep.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define make_dir(p) _mkdir(p)
#define change_dir(p) _chdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define make_dir(p) mkdir((p), 0777)
#define change_dir(p) chdir(p)
#endif

static int g_bad;
#define CHECK(ok, what) do { const int ok_ = (ok); printf("%s: %s\n", ok_ ? "ok" : "FAIL", what); if (!ok_) g_bad++; } while (0)

#define SAVE "ULUS10391"
#define LIVE "ms/PSP/SAVEDATA/" SAVE "/"
#define BIG  (1483008)

/* A save as the game's: number i, everywhere in it. */
static int put(int i) {
    static char big[BIG];
    char small[64];
    memset(big, 'a' + i % 26, sizeof big);
    snprintf(small, sizeof small, "save %d", i);
    memcpy(big, small, strlen(small) + 1);
    return mhfu_file_put(LIVE "MHP2NDG.BIN", big, sizeof big) == 0 && mhfu_file_put(LIVE "PARAM.SFO", small, strlen(small)) == 0;
}
static int number(const char *dir) {                 /* -1: not whole */
    static char b[BIG + 1];
    char p[300];
    int i = -1;
    snprintf(p, sizeof p, "%s/MHP2NDG.BIN", dir);
    FILE *f = fopen(p, "rb");
    if (!f) return -1;
    const size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    if (n != BIG || sscanf(b, "save %d", &i) != 1) return -1;
    for (size_t k = 64; k < n; k++) if (b[k] != 'a' + i % 26) return -1;
    return i;
}
static int exists(const char *p) { FILE *f = fopen(p, "rb"); if (f) fclose(f); return f != NULL; }
static int kept_number(const mhfu_save_backup *b) {
    char p[300];
    snprintf(p, sizeof p, "save-backups/%s/%s", b->save, b->id);
    return number(p);
}
/* As the game saves: the one there is put aside, then the new one written. */
static int save(int i) {
    if (!mhfu_saves_begin()) return -1;
    const int r = mhfu_saves_backup(".", SAVE), ok = put(i);
    mhfu_saves_end();
    return ok ? r : -1;
}

int main(int argc, char **argv) {
    mhfu_save_backup l[MHFU_SAVES_LIST], now;
    char err[300], when[64];
    if (argc < 2 || change_dir(argv[1]) != 0) { printf("usage: mhfu_savecheck EMPTY_DIR [write]\n"); return 2; }
    if (argc > 2) for (int i = 0;; i++) if (!put(i)) return 1;       /* until it is killed */
    make_dir("ms"); make_dir("ms/PSP"); make_dir("ms/PSP/SAVEDATA");

    CHECK(mhfu_saves_list(".", l, MHFU_SAVES_LIST) == 0 && !mhfu_saves_current(".", SAVE, &now), "nothing there yet");
    CHECK(mhfu_saves_backup(".", SAVE) == 0, "no save: nothing to put aside");
    make_dir("ms/PSP/SAVEDATA/" SAVE);
    CHECK(mhfu_saves_backup(".", SAVE) == 0, "an empty save folder is none");
    CHECK(save(1) == 0 && number(LIVE) == 1, "the first save");
    CHECK(save(2) == 1 && number(LIVE) == 2, "the second: the first is put aside");
    int n = mhfu_saves_list(".", l, MHFU_SAVES_LIST);
    CHECK(n == 1 && kept_number(&l[0]) == 1, "and is whole");
    for (int i = 3; i <= 12; i++) if (save(i) != 1) g_bad++;
    n = mhfu_saves_list(".", l, MHFU_SAVES_LIST);
    int right = n == MHFU_SAVES_KEPT;
    for (int i = 0; right && i < n; i++) right = kept_number(&l[i]) == 11 - i;
    CHECK(right, "after twelve saves: the six before the last, newest first");
    CHECK(mhfu_saves_backup(".", SAVE) == 1 && mhfu_saves_backup(".", SAVE) == 0, "the same save is put aside once");
    CHECK(mhfu_saves_current(".", SAVE, &now) && now.year > 2000, "when the save there is now was saved");
    mhfu_saves_when(&now, when, sizeof when);
    CHECK(strlen(when) > 12, when);

    /* going back */
    n = mhfu_saves_list(".", l, MHFU_SAVES_LIST);
    const mhfu_save_backup oldest = l[n - 1];
    const int was = kept_number(&oldest);
    CHECK(save(13) != -1, "a newer save");           /* 12 is there already: nothing new put aside */
    CHECK(mhfu_file_put(LIVE "ICON0.PNG", "x", 1) == 0, "with a file the older ones do not have");
    CHECK(mhfu_saves_restore(".", &oldest, 0, err, sizeof err) == 0 && number(LIVE) == was, "back to the oldest");
    CHECK(!exists(LIVE "ICON0.PNG") && !exists(LIVE "MHP2NDG.BIN.part"), "without the other save's files");
    n = mhfu_saves_list(".", l, MHFU_SAVES_LIST);
    CHECK(n == MHFU_SAVES_KEPT && kept_number(&l[0]) == 13, "the save there was is the newest backup");
    CHECK(mhfu_saves_restore(".", &l[0], 0, err, sizeof err) == 0 && number(LIVE) == 13 && exists(LIVE "ICON0.PNG"), "and back again");
    CHECK(mhfu_saves_restore(".", &oldest, 0, err, sizeof err) == -1 && number(LIVE) == 13, "one that is gone: nothing changes");
    printf("    \"%s\"\n", err);
    mhfu_save_backup odd = l[0];
    snprintf(odd.id, sizeof odd.id, "../../ms");
    CHECK(mhfu_saves_restore(".", &odd, 0, err, sizeof err) == -1 && number(LIVE) == 13, "a made-up name: nothing changes");

    /* files left over from a copy that was cut off */
    make_dir("save-backups/" SAVE "/9000-20260101-000000.part");
    FILE *f = fopen("save-backups/" SAVE "/9000-20260101-000000.part/MHP2NDG.BIN", "wb");
    if (f) { fputs("half", f); fclose(f); }
    f = fopen(LIVE "MHP2NDG.BIN.part", "wb");
    if (f) { fputs("half", f); fclose(f); }
    CHECK(mhfu_saves_list(".", l, MHFU_SAVES_LIST) == MHFU_SAVES_KEPT, "half a backup is not listed");
    CHECK(save(14) != -1 && save(15) == 1 && !exists("save-backups/" SAVE "/9000-20260101-000000.part/MHP2NDG.BIN"), "and goes at the next save");
    CHECK(number(LIVE) == 15 && !exists(LIVE "MHP2NDG.BIN.part"), "half a save does not count either");

    /* the disk (or the folder) refuses */
    make_dir(LIVE "PARAM.SFO.part");                 /* its .part cannot be made */
    CHECK(mhfu_file_put(LIVE "PARAM.SFO", "new", 3) == -1, "a file that cannot be written says so");
    n = mhfu_saves_list(".", l, MHFU_SAVES_LIST);
    CHECK(mhfu_saves_restore(".", &l[2], 0, err, sizeof err) == -1 && number(LIVE) == 15, "going back then changes nothing");
    printf("    \"%s\"\n", err);
#ifdef _WIN32
    _rmdir(LIVE "PARAM.SFO.part");
#else
    rmdir(LIVE "PARAM.SFO.part");
#endif

    /* one from elsewhere (the cloud) */
    static char big[BIG];
    memset(big, 'a' + 50 % 26, sizeof big);
    snprintf(big, sizeof big, "save 50");
    mhfu_save_file cloud[2] = { { "MHP2NDG.BIN", big, sizeof big }, { "PARAM.SFO", "save 50", 7 } };
    const mhfu_save_backup at = { "", "", 0, 2026, 12, 28, 17, 40, 5 };
    CHECK(mhfu_saves_take(".", SAVE, cloud, 2, err, sizeof err) == 0 && number(LIVE) == 50, "a save from elsewhere takes its place");
    n = mhfu_saves_list(".", l, MHFU_SAVES_LIST);
    CHECK(n == MHFU_SAVES_KEPT && kept_number(&l[0]) == 15, "the one there was is the newest backup");
    snprintf(big, sizeof big, "save 76");            /* the same letters: 76 % 26 == 50 % 26 */
    CHECK(mhfu_saves_take_aside(".", SAVE, cloud, 2, &at) == 0 && number(LIVE) == 50, "or it is only put aside");
    n = mhfu_saves_list(".", l, MHFU_SAVES_LIST);
    CHECK(n == MHFU_SAVES_KEPT && kept_number(&l[0]) == 76 && l[0].hour == 17 && l[0].second == 5, "as the newest backup, with its time");
    make_dir(LIVE "PARAM.SFO.part");
    CHECK(mhfu_saves_take(".", SAVE, cloud, 2, err, sizeof err) == -1 && number(LIVE) == 50 && !exists(LIVE "MHP2NDG.BIN.part"), "one that cannot be written changes nothing");
#ifdef _WIN32
    _rmdir(LIVE "PARAM.SFO.part");
#else
    rmdir(LIVE "PARAM.SFO.part");
#endif
    cloud[1].name = "../PARAM.SFO";
    CHECK(mhfu_saves_take(".", SAVE, cloud, 2, err, sizeof err) == -1 && number(LIVE) == 50, "nor one with a path in it");
    cloud[1].name = "mhp2ndg.bin";
    CHECK(mhfu_saves_take(".", SAVE, cloud, 2, err, sizeof err) == -1 && number(LIVE) == 50, "nor one with a file twice");

    n = mhfu_saves_list(".", l, MHFU_SAVES_LIST);
    const int back = kept_number(&l[1]);
    CHECK(mhfu_saves_restore(".", &l[1], 1, err, sizeof err) == 0 && number(LIVE) == back, "back, from the running game");
    CHECK(save(99) == -1 && number(LIVE) == back, "which then saves no more");
    cloud[1].name = "PARAM.SFO";
    CHECK(mhfu_saves_take(".", SAVE, cloud, 2, err, sizeof err) == -1 && number(LIVE) == back, "and takes none from elsewhere");
    printf(g_bad ? "FAILED: %d\n" : "PASS\n", g_bad);
    return g_bad != 0;
}
