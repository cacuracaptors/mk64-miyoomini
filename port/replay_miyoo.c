/*
 * replay_miyoo.c -- a race recorded and played back frame by frame, to measure the drawing with the
 * same frames every time (the idea of the Ocarina of Time port's replay.c).
 *
 *   -gravar=FILE    records the buttons of a race, then closes the game
 *   -repetir=FILE   plays them back in place of the real ones, then closes the game
 *   -pista=N        (-gravar) the course (18 = D.K.'s Jungle Parkway, 4 = Yoshi Valley); kept in the file
 *   -quadros=N      (-gravar) how many frames (default 3600: 60 s of race)
 *   -fotos=N        (-repetir) a picture (foto_NNNN.png) every N frames, to compare two runs
 *   -cerimonia=N    the podium ceremony instead of a race: N frames measured (-fotos too)
 *
 * With either, the game goes from the title screen straight to a 100cc Grand Prix race, always
 * from the same random seed, and every frame is one 60 Hz step of the race however long it takes
 * to draw: a slow frame slows the race down instead of skipping steps, so every run draws exactly
 * the same frames. No save state is written. The log gets the state of the race every 300 frames
 * ("[pad]" lines: the same in every run, or the run went astray) and a "[replay]" line at the end.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <sys/syscall.h>

#include <ultra64.h>
#include <macros.h>
#include <common_structs.h>
#include "main.h"
#include <defines.h>
#include <course.h>
#include "menus.h"
#include "menu_items.h"
#include "port_miyoo.h"

extern u16 gRandomSeed16;
void func_800CA330(u8);   /* src/audio/external.c */

int port_replay_mode;   /* 0 off, 1 recording, 2 playing back */

typedef struct { u16 buttons, stick; s8 sx, sy; } PadRec;
typedef struct { char magic[8]; int32_t course, character, frames; } PadHeader;
static const char kMagic[8] = { 'M', 'K', '6', '4', 'P', 'A', 'D', '1' };

static FILE *sFile;
static PadRec *sPlay;
static PadHeader sHead = { { 0 }, COURSE_DK_JUNGLE, 0, 3600 };
static int sFrame, sTitleFrames, sJumped, sDone, sShots;
static unsigned sSteps;

/* ---- measurements, from frame SKIP on (the race's loading left out) ---- */
#define SKIP 30
#define BINS 400   /* 0.25 ms each */
static struct {
    volatile int on;
    unsigned n, over, bins[BINS], widths[4], mhz[4];
    double sum, max, wsum, t0;
    unsigned shown, gaps[4];
    double copy;
} sSt;

/* the frames over 20 ms and the late ones on the screen, listed at the end ("[lento]", "[atraso]") */
#define SLOW_MAX 400
static struct { int frame, w; float work; SwFrameStats fs; } sSlow[SLOW_MAX];
static int sSlowN, sLate[SLOW_MAX], sLateN;

/* gfx_wm_miyoo.c: a frame's own work (without waiting for the screen), its width and its parts */
static void finish(void);
void port_replay_frame(double work, int w, const SwFrameStats *fs) {
    if (port_opt_ceremony > 1 && gGamestate == ENDING && !sDone) {   /* (-cerimonia=N) */
        if (sFrame == 0)
            gRandomSeed16 = 0x4D4B;
        if (sFrame == SKIP) {
            sSt.t0 = port_now_ms();
            sSt.on = 1;
        }
        if (sShots > 0 && sFrame && sFrame % sShots == 0) {
            char path[32];
            snprintf(path, sizeof path, "foto_%04d.png", sFrame);
            port_frame_png(path);
        }
        if (++sFrame > port_opt_ceremony)
            finish();
    }
    if (!sSt.on)
        return;
    if (work > 20.0 && sSlowN < SLOW_MAX) {
        sSlow[sSlowN].frame = sFrame;
        sSlow[sSlowN].w = w;
        sSlow[sSlowN].work = (float) work;
        sSlow[sSlowN++].fs = *fs;
    }
    int b = (int) (work * 4.0);
    sSt.bins[b < 0 ? 0 : b >= BINS ? BINS - 1 : b]++;
    sSt.n++;
    sSt.sum += work;
    sSt.wsum += w;
    if (work > sSt.max)
        sSt.max = work;
    if (work > 16.7)
        sSt.over++;
    sSt.mhz[port_clock_mhz <= 1200 ? 0 : port_clock_mhz >= 1500 ? 3 : (port_clock_mhz - 1200) / 100]++;
    sSt.widths[w >= 640 ? 0 : w >= 576 ? 1 : w >= 512 ? 2 : 3]++;
}

/* video_miyoo.c (flip thread): refreshes since the last frame shown, and the copy to the screen */
void port_replay_shown(int refreshes, double copy_ms) {
    if (!sSt.on)
        return;
    sSt.shown++;
    if (refreshes >= 2 && sLateN < SLOW_MAX)
        sLate[sLateN++] = sFrame;   /* (the frame being made: the one shown is a frame or two older) */
    sSt.gaps[refreshes <= 1 ? 0 : refreshes >= 4 ? 3 : refreshes - 1]++;
    sSt.copy += copy_ms;
}

/* -perfil=FILE: where the two drawing threads spend their processor time, sampled at each tick
   of the kernel's clock: "core address samples" lines, 32 bytes of code each (the names are in
   build/us/mario-kart.elf.map); "fora": outside the executable, by the address that called it */
#define PROF_BASE 0x20000000u
#define PROF_SPAN (8u << 20)
static const char *sProfPath;
static uint32_t *sProf[2], *sProfOut[2];
static __thread int tlProfCore = -1;
static void prof_tick(int sig, siginfo_t *si, void *uc) {
    (void) sig; (void) si;
    if (!sSt.on || tlProfCore < 0)
        return;
#ifdef __arm__
    const mcontext_t *m = &((ucontext_t *) uc)->uc_mcontext;
    const uint32_t pc = m->arm_pc - PROF_BASE, lr = m->arm_lr - PROF_BASE;
    if (pc < PROF_SPAN)
        sProf[tlProfCore][pc >> 5]++;
    else
        sProfOut[tlProfCore][(lr < PROF_SPAN ? lr : 0) >> 5]++;
#endif
}
/* called by each of the two threads, for itself */
void port_replay_profile(int core) {
    if (!sProfPath)
        return;
    sProf[core] = calloc(PROF_SPAN >> 5, 4);
    sProfOut[core] = calloc(PROF_SPAN >> 5, 4);
    if (!sProf[core] || !sProfOut[core])
        return;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = prof_tick;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, NULL);
    tlProfCore = core;
    struct sigevent ev;
    memset(&ev, 0, sizeof ev);
    ev.sigev_notify = 4;   /* SIGEV_THREAD_ID */
    ev.sigev_signo = SIGPROF;
    ((int *) &ev)[3] = (int) syscall(SYS_gettid);
    int id = 0;
    struct itimerspec it = { { 0, 1000000 }, { 0, 1000000 } };
    if (syscall(SYS_timer_create, CLOCK_THREAD_CPUTIME_ID, &ev, &id) != 0 ||
        syscall(SYS_timer_settime, id, 0, &it, NULL) != 0)
        printf("[perfil] nucleo %d: sem relogio\n", core);
}
static void prof_write(void) {
    FILE *f = sProfPath ? fopen(sProfPath, "w") : NULL;
    if (!f)
        return;
    for (int c = 0; c < 2; c++)
        for (uint32_t i = 0; sProf[c] && sProfOut[c] && i < PROF_SPAN >> 5; i++) {
            if (sProf[c][i])
                fprintf(f, "%d %08x %u\n", c, PROF_BASE + (i << 5), sProf[c][i]);
            if (sProfOut[c][i])
                fprintf(f, "%d %08x %u fora\n", c, PROF_BASE + (i << 5), sProfOut[c][i]);
        }
    fclose(f);
}

static double percentile(double p) {
    const unsigned want = (unsigned) (p * sSt.n);
    unsigned acc = 0;
    for (int i = 0; i < BINS; i++) {
        acc += sSt.bins[i];
        if (acc > want)
            return (i + 0.5) / 4.0;
    }
    return BINS / 4.0;
}

static uint32_t race_hash(void) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 8; i++) {
        uint32_t w[3];
        memcpy(w, gPlayers[i].pos, sizeof w);
        for (int k = 0; k < 3; k++)
            h = (h ^ w[k]) * 16777619u;
    }
    return h;
}

static void finish(void) {
    if (sDone)
        return;
    sDone = 1;
    sSt.on = 0;
    if (sFile) {
        sHead.frames = sFrame;
        fseek(sFile, 0, SEEK_SET);
        fwrite(&sHead, sizeof sHead, 1, sFile);
        fclose(sFile);
        sFile = NULL;
    }
    const unsigned n = sSt.n ? sSt.n : 1, s = sSt.shown ? sSt.shown : 1;
    const double wall = port_now_ms() - sSt.t0;
    printf("[pad] fim: quadro %d rng %04x corrida %08x\n", sFrame, gRandomSeed16, (unsigned) race_hash());
    printf("[replay] %s: %u quadros em %.1f s (%.2f fps) | trabalho: media %.2f ms, p50 %.2f, p90 %.2f, p99 %.2f, pior %.1f, "
           "acima de 16,7 ms: %u | largura media %.0f (640: %u, 576: %u, 512: %u, 448: %u) | na tela %u: 1 vsync %u, 2: %u, "
           "3: %u, 4+: %u | copia %.2f ms\n",
           port_replay_mode == 2 ? "repeticao" : "gravacao", sSt.n, wall / 1000.0, sSt.n * 1000.0 / (wall > 1 ? wall : 1),
           sSt.sum / n, percentile(0.50), percentile(0.90), percentile(0.99), sSt.max, sSt.over, sSt.wsum / n,
           sSt.widths[0], sSt.widths[1], sSt.widths[2], sSt.widths[3], sSt.shown, sSt.gaps[0], sSt.gaps[1], sSt.gaps[2],
           sSt.gaps[3], sSt.copy / s);
    printf("[clock] quadros em 1200: %u, 1300: %u, 1400: %u, 1500: %u | %u mudancas\n", sSt.mhz[0], sSt.mhz[1], sSt.mhz[2],
           sSt.mhz[3], port_clock_changes);
    if (port_opt_ceremony > 1) {
        unsigned late = 0;
        for (int i = 134; i < BINS; i++)
            late += sSt.bins[i];
        printf("[cerimonia] acima de 33,4 ms: %u de %u\n", late, sSt.n);
    }
    for (int i = 0; i < sSlowN; i++) {
        const SwFrameStats *f = &sSlow[i].fs;
        printf("[lento] quadro %d: %.1f ms em %d | lista %.1f (texturas %d: %.1f) nucleo0 %.1f espera nucleo1 %.1f entrega %.1f (filtro %.1f)\n",
               sSlow[i].frame, sSlow[i].work, sSlow[i].w, f->walk, f->upn, f->up, f->band, f->wait, f->hand, f->pf);
    }
    prof_write();
    printf("[atraso] %d:", sLateN);
    for (int i = 0; i < sLateN; i++)
        printf(" %d", sLate[i]);
    printf("\n");
    fflush(stdout);
}

/* (port_init, before the save states) one command line argument: 1 = it was one of these */
static const char *sRecPath, *sPlayPath;
int port_replay_arg(const char *arg) {
    if (!strncmp(arg, "-gravar=", 8))
        sRecPath = arg + 8;
    else if (!strncmp(arg, "-repetir=", 9))
        sPlayPath = arg + 9;
    else if (!strncmp(arg, "-pista=", 7) && atoi(arg + 7) >= 0 && atoi(arg + 7) <= COURSE_DK_JUNGLE)
        sHead.course = atoi(arg + 7);
    else if (!strncmp(arg, "-perfil=", 8))
        sProfPath = arg + 8;
    else if (!strncmp(arg, "-fotos=", 7))
        sShots = atoi(arg + 7);
    else if (!strncmp(arg, "-quadros=", 9) && atoi(arg + 9) > SKIP)
        sHead.frames = atoi(arg + 9);
    else
        return 0;
    return 1;
}

void port_replay_init(void) {
    if (sPlayPath) {
        FILE *f = fopen(sPlayPath, "rb");
        if (f && fread(&sHead, sizeof sHead, 1, f) == 1 && !memcmp(sHead.magic, kMagic, 8) && sHead.frames > 0 &&
            sHead.frames < 1000000 && sHead.course >= 0 && sHead.course <= COURSE_DK_JUNGLE &&
            (sPlay = malloc((size_t) sHead.frames * sizeof(PadRec))) != NULL &&
            fread(sPlay, sizeof(PadRec), (size_t) sHead.frames, f) == (size_t) sHead.frames)
            port_replay_mode = 2;
        if (f)
            fclose(f);
    } else if (sRecPath) {
        memcpy(sHead.magic, kMagic, 8);
        sFile = fopen(sRecPath, "wb");
        if (sFile && fwrite(&sHead, sizeof sHead, 1, sFile) == 1)
            port_replay_mode = 1;
    } else {
        if (port_opt_ceremony > 1)
            port_state_disable("teste da cerimonia");
        return;
    }
    if (!port_replay_mode) {
        printf("[pad] nao consegui abrir a gravacao %s\n", sPlayPath ? sPlayPath : sRecPath);
        return;
    }
    port_state_disable("gravacao ou repeticao de uma corrida");
    printf("[pad] %s, pista %d, %d quadros\n", port_replay_mode == 2 ? "repetindo" : "gravando", (int) sHead.course,
           (int) sHead.frames);
    port_replay_profile(0);
}

/* (src/main.c, start of every frame) the 60 Hz steps so far: the game's clock while this is on */
unsigned port_replay_step(void) {
    return ++sSteps;
}

/* the title screen -> the race, as the title screen's own demo does it (menu_items.c) */
static void start_race(void) {
    gCCSelection = CC_100;
    gCurrentCourseId = (s16) sHead.course;
    gScreenModeSelection = 0;
    gPlayerCountSelection1 = 1;
    gPlayerCount = 1;
    gCharacterSelections[0] = (s8) sHead.character;
    gModeSelection = GRAND_PRIX;
    gDebugMenuSelection = DEBUG_MENU_OPTION_SELECTED;   /* (the grid as in a cup's first race) */
    gCupSelection = gCupSelectionByCourseId[gCurrentCourseId];
    D_800DC540 = (s32) gCupSelection;
    gCourseIndexInCup = (s8) gPerCupIndexByCourseId[gCurrentCourseId];
    gRandomSeed16 = 0x4D4B;
    gGlobalTimer = 0;
    sSteps = 0;
    sJumped = 1;
    gGamestateNext = RACING;
}

/* (input_miyoo.c, once a frame) the buttons the game is about to get */
void port_replay_pad(u16 *b, s16 *sx, s16 *sy, u16 *stick) {
    if (!port_replay_mode)
        return;
    if (gGamestate != RACING || sDone) {
        *b = *stick = 0;
        *sx = *sy = 0;
        if (!sJumped && gMenuSelection == START_MENU) {
            sTitleFrames++;
            if (sTitleFrames == 20)
                func_800CA330(0x19);   /* the title's music fades out, as when START is pressed there */
            if (sTitleFrames >= 60)
                start_race();
        }
        return;
    }
    if (sFrame == 0)
        gRandomSeed16 = 0x4D4B;
    if (sFrame == SKIP) {
        sSt.t0 = port_now_ms();
        sSt.on = 1;
    }
    if (sFrame >= sHead.frames) {
        finish();
        *b = *stick = 0;
        *sx = *sy = 0;
        return;
    }
    if (port_replay_mode == 2) {
        const PadRec *r = &sPlay[sFrame];
        *b = r->buttons;
        *stick = r->stick;
        *sx = r->sx;
        *sy = r->sy;
    } else {
        const PadRec r = { *b, *stick, (s8) *sx, (s8) *sy };
        fwrite(&r, sizeof r, 1, sFile);
    }
    if (sShots > 0 && sFrame && sFrame % sShots == 0) {
        char path[32];
        snprintf(path, sizeof path, "foto_%04d.png", sFrame);
        port_frame_png(path);
    }
    if (sFrame % 300 == 0)
        printf("[pad] quadro %d rng %04x corrida %08x\n", sFrame, gRandomSeed16, (unsigned) race_hash());
    sFrame++;
}

/* (between two frames) 1 = over: close the game */
int port_replay_over(void) {
    return sDone;
}

/* closing before the end (MENU, SELECT + START): what there is so far is kept */
void port_replay_close(void) {
    if (port_replay_mode && sFrame > SKIP)
        finish();
}
