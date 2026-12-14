/* PS4 entry point (ld --wrap=main): prepare /data, log to a file, run the
 * game's own main() with the ROM from the package on a large stack. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int sceSystemServiceParamGetInt(int id, int *value);
extern int orbis_log_fd;                        /* orbis_fixes.c */
void orbis_menu_load(void);                     /* orbis_pad.c */
int __real_main(int argc, char **argv);         /* the project's src/main.c */

#define DATA ORBIS_DATA
#define ROM  "/app0/assets/rom/game.sfc"

/* Start-up markers: shows how far the app got even if the log stays empty. */
static void mark(const char *what)
{
    FILE *f = fopen(DATA "/boot.txt", "a");
    if (f) { fprintf(f, "%s\n", what); fclose(f); }
    printf("orbis: %s\n", what);
}

static void make_parents(char *path)
{
    for (char *p = strchr(path + 1, '/'); p; p = strchr(p + 1, '/')) {
        *p = 0;
        mkdir(path, 0777);
        *p = '/';
    }
}

static int copy_file(const char *from, char *to)
{
    static char buf[1 << 16];
    FILE *in = fopen(from, "rb");
    if (!in) { printf("orbis: cannot read %s\n", from); return 0; }
    make_parents(to);
    FILE *out = fopen(to, "wb");
    if (!out) { printf("orbis: cannot write %s\n", to); fclose(in); return 0; }
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, n, out);
    fclose(in);
    fclose(out);
    return 1;
}

/* Packaged files go to /data; the settings file is kept once it exists. */
static void install_files(void)
{
    FILE *list = fopen("/app0/assets/files.txt", "r");
    if (!list) { mark("files.txt missing"); return; }
    char line[512], from[640], to[640];
    int ok = 0, bad = 0;
    while (fgets(line, sizeof line, list)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0]) continue;
        snprintf(from, sizeof from, "/app0/assets/data/%s", line);
        snprintf(to, sizeof to, DATA "/%s", line);
        if (!strcmp(line, "config.ini") && !access(to, F_OK)) continue;
        if (copy_file(from, to)) ok++; else bad++;
    }
    fclose(list);
    char msg[64];
    snprintf(msg, sizeof msg, "files installed %d, failed %d", ok, bad);
    mark(msg);
}

/* The C library knows no time zone by itself: take it from the console's
 * settings (minutes east of UTC plus summer time). */
static void set_time_zone(void)
{
    int zone = 0, summer = 0;
    if (sceSystemServiceParamGetInt(4, &zone)) zone = 0;
    if (sceSystemServiceParamGetInt(5, &summer)) summer = 0;
    int minutes = zone + (summer ? 60 : 0), a = minutes < 0 ? -minutes : minutes;
    char tz[32];
    snprintf(tz, sizeof tz, "LOC%c%d:%02d", minutes < 0 ? '+' : '-', a / 60, a % 60);   /* POSIX: inverted */
    setenv("TZ", tz, 1);
    tzset();
}

static void on_exit_called(void) { mark("exit() was called"); }

static void *run_game(void *unused)
{
    (void)unused;
    static char *args[] = { DATA "/" ORBIS_NAME, ROM, "--no-launcher", "--config", DATA "/config.ini", NULL };
    mark("game main");
    int rc = __real_main(5, args);
    char msg[64];
    snprintf(msg, sizeof msg, "game returned %d", rc);
    mark(msg);
    for (;;) sleep(1);
    return NULL;
}

int __wrap_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    char saves[] = DATA "/saves/";
    make_parents(saves);             /* creates every folder on the way */
    unlink(DATA "/boot.txt");

    /* stdout/stderr -> log file, see orbis_fixes.c */
    orbis_log_fd = open(DATA "/log.txt", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    mark(orbis_log_fd >= 0 ? "main reached, log open" : "main reached, log FAILED");
    atexit(on_exit_called);

    set_time_zone();
    install_files();
    chdir(DATA);
    mkdir(DATA "/tmp", 0777);        /* no /tmp on the console */
    setenv("TMPDIR", DATA "/tmp", 1);
    setenv("HOME", DATA, 1);
    /* rewind copies the whole machine (1.2 MB) ten times a second: too much
     * for the console's CPU */
    setenv("SNESRECOMP_REWIND", "0", 1);
    /* Threaded PPU drawing: print the draw time to the log. A file
     * DATA/threads.txt (one number, 1 = single-threaded) overrides the count,
     * to compare on the console. */
    setenv("SNESRECOMP_PPU_STATS", "1", 1);
    FILE *tf = fopen(DATA "/threads.txt", "r");
    if (tf) {
        char n[8] = "";
        if (fscanf(tf, "%7[0-9]", n) == 1) setenv("SNESRECOMP_RENDER_WORKERS", n, 1);
        fclose(tf);
    }
    orbis_menu_load();

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 32u << 20);
    pthread_t t;
    if (pthread_create(&t, &attr, run_game, NULL)) { mark("no memory for the game thread"); for (;;) sleep(1); }
    for (;;) sleep(1);
}
