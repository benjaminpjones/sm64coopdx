#include "couch_coop.h"

#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define GLEW_STATIC
#include <GL/glew.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>
#else
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <errno.h>
#define GL_GLEXT_PROTOTYPES 1
#include <SDL3/SDL.h>
#ifdef OSX_BUILD
#define GL_SILENCE_DEPRECATION
#include <SDL3/SDL_opengl.h>
#elif defined(USE_GLES)
#include <SDL3/SDL_opengles2.h>
#else
#include <SDL3/SDL_opengl.h>
#endif
#endif

#include "pc/platform.h"
#include "pc/configfile.h"
#include "pc/rom_checker.h"
#include "pc/fs/fs.h"
#include "pc/network/network.h"
#include "game/characters.h"

unsigned int gCouchCoopDesiredPlayers = 1; // 1 = Off (stock single-player/online), 2..4 = Couch Coop
unsigned int gCouchCoopTwoPlayerSplit = COUCH_SPLIT_HORIZONTAL;
unsigned int gCouchCoopClientAudio    = COUCH_AUDIO_SFX_ONLY;

typedef struct {
    int x, y;           // OpenGL bottom-left origin
    uint32_t w, h;
    int topY;           // Top-left origin (for SDL mouse hit-testing)
} CouchRect;

typedef struct {
    bool active;
    struct CouchSlotShm *shm;
    char shmPath[256];
#if defined(_WIN32)
    HANDLE shmHandle;
    HANDLE procHandle;
#else
    int shmFd;
    pid_t pid;
#endif
    GLuint glTex;
    uint32_t texW;
    uint32_t texH;
    uint32_t lastFrameSeq;
    uint32_t lastRumbleSeq;
} CouchWorkerSlot;

typedef struct {
    bool assigned;
    SDL_JoystickID instanceId;
    SDL_Gamepad *gamepad;
    SDL_Joystick *joystick;
    uint32_t prevButtons;
} CouchControllerSlot;

static CouchWorkerSlot sWorkers[COUCH_MAX_PLAYERS];          // slots 1..3 used
static CouchControllerSlot sControllers[COUCH_MAX_PLAYERS];  // slots 1..3 used (slot 0 is P1's controller_sdl)
static unsigned int sActivePlayers = 1;
static unsigned int sHostedPort = 0;
static bool sHostServerRunning = false;
static uint32_t sFullWinW = 1280;
static uint32_t sFullWinH = 720;

// OpenGL compositor resources
static bool sGlInited = false;
static GLuint sCompProgram = 0;
static GLuint sCompVbo = 0;
static GLint  sAttrPos = -1;
static GLint  sAttrUv  = -1;
static GLint  sUnifTex = -1;
static GLint  sUnifSolid = -1;
static GLint  sUnifColor = -1;

static const uint8_t kSlotLedRGB[COUCH_MAX_PLAYERS][3] = {
    { 235,  32,  32 }, // P1 Mario Red
    {  28, 200,  64 }, // P2 Luigi Green
    {  45, 115, 255 }, // P3 Toad Blue
    { 148,  56, 235 }, // P4 Waluigi Purple
};

static const unsigned int kDefaultSlotChars[COUCH_MAX_PLAYERS] = {
    CT_MARIO, CT_LUIGI, CT_TOAD, CT_WALUIGI
};

bool couch_coop_is_active(void) {
    return !couch_coop_is_worker() && sActivePlayers > 1;
}

unsigned int couch_coop_get_active_players(void) {
    return sActivePlayers;
}

unsigned int couch_coop_get_connected_extra_controllers(void) {
    unsigned int n = 0;
    for (int i = 1; i < COUCH_MAX_PLAYERS; i++) {
        if (sControllers[i].assigned) { n++; }
    }
    return n;
}

// ============================================================================
// Quadrant Layout Math
// ============================================================================

static void compute_slot_rect(unsigned int activeCount, int slot, uint32_t fullW, uint32_t fullH, CouchRect *out) {
    if (fullW < 64) { fullW = 64; }
    if (fullH < 64) { fullH = 64; }

    if (activeCount <= 1) {
        out->x = 0; out->y = 0; out->w = fullW; out->h = fullH; out->topY = 0;
        return;
    }

    const uint32_t gap = 2;
    if (activeCount == 2) {
        if (gCouchCoopTwoPlayerSplit == COUCH_SPLIT_VERTICAL) {
            uint32_t leftW = (fullW - gap) / 2;
            uint32_t rightW = fullW - gap - leftW;
            if (slot == 0) {
                out->x = 0; out->y = 0; out->w = leftW; out->h = fullH; out->topY = 0;
            } else {
                out->x = (int)(leftW + gap); out->y = 0; out->w = rightW; out->h = fullH; out->topY = 0;
            }
        } else {
            uint32_t topH = (fullH - gap) / 2;
            uint32_t botH = fullH - gap - topH;
            if (slot == 0) {
                out->x = 0; out->y = (int)(botH + gap); out->w = fullW; out->h = topH; out->topY = 0;
            } else {
                out->x = 0; out->y = 0; out->w = fullW; out->h = botH; out->topY = (int)(topH + gap);
            }
        }
        return;
    }

    // 3 or 4 players -> 2x2 quadrants
    uint32_t leftW  = (fullW - gap) / 2;
    uint32_t rightW = fullW - gap - leftW;
    uint32_t topH   = (fullH - gap) / 2;
    uint32_t botH   = fullH - gap - topH;

    switch (slot) {
        case 0: // Top-Left
            out->x = 0; out->y = (int)(botH + gap); out->w = leftW; out->h = topH; out->topY = 0;
            break;
        case 1: // Top-Right
            out->x = (int)(leftW + gap); out->y = (int)(botH + gap); out->w = rightW; out->h = topH; out->topY = 0;
            break;
        case 2: // Bottom-Left
            out->x = 0; out->y = 0; out->w = leftW; out->h = botH; out->topY = (int)(topH + gap);
            break;
        default: // Bottom-Right
            out->x = (int)(leftW + gap); out->y = 0; out->w = rightW; out->h = botH; out->topY = (int)(topH + gap);
            break;
    }
}

void couch_coop_host_get_p1_viewport(uint32_t fullW, uint32_t fullH, int *outX, int *outY, uint32_t *outW, uint32_t *outH) {
    CouchRect r;
    compute_slot_rect(sActivePlayers, 0, fullW, fullH, &r);
    if (outX) { *outX = r.x; }
    if (outY) { *outY = r.y; }
    if (outW) { *outW = r.w; }
    if (outH) { *outH = r.h; }
}

void couch_coop_host_notify_window_size(uint32_t fullW, uint32_t fullH) {
    if (fullW < 64 || fullH < 64) { return; }
    sFullWinW = fullW;
    sFullWinH = fullH;
    if (sActivePlayers <= 1) { return; }

    for (int slot = 1; slot < COUCH_MAX_PLAYERS; slot++) {
        if (!sWorkers[slot].active || !sWorkers[slot].shm) { continue; }
        CouchRect r;
        compute_slot_rect(sActivePlayers, slot, fullW, fullH, &r);
        uint32_t tw = r.w > COUCH_MAX_FRAME_W ? COUCH_MAX_FRAME_W : r.w;
        uint32_t th = r.h > COUCH_MAX_FRAME_H ? COUCH_MAX_FRAME_H : r.h;
        sWorkers[slot].shm->targetWidth = tw;
        sWorkers[slot].shm->targetHeight = th;
    }
}

void couch_coop_host_forward_mouse(float fullX, float fullY, uint32_t buttons, uint32_t fullW, uint32_t fullH) {
    if (sActivePlayers <= 1) { return; }
    int fx = (int)fullX;
    int fy = (int)fullY;
    for (int slot = 1; slot < COUCH_MAX_PLAYERS; slot++) {
        if (!sWorkers[slot].active || !sWorkers[slot].shm) { continue; }
        CouchRect r;
        compute_slot_rect(sActivePlayers, slot, fullW, fullH, &r);
        if (fx >= r.x && fx < r.x + (int)r.w && fy >= r.topY && fy < r.topY + (int)r.h) {
            sWorkers[slot].shm->mouseX = fx - r.x;
            sWorkers[slot].shm->mouseY = fy - r.topY;
            sWorkers[slot].shm->mouseButtons = buttons;
        } else {
            sWorkers[slot].shm->mouseButtons = 0;
        }
    }
}

// ============================================================================
// Worker Lifecycle (Spawn / Stop / Reap)
// ============================================================================

static void ensure_dir_exists(const char *path) {
#if defined(_WIN32)
    CreateDirectoryA(path, NULL);
#else
    mkdir(path, 0755);
#endif
}

static void stop_worker_slot(int slot) {
    if (slot < 1 || slot >= COUCH_MAX_PLAYERS) { return; }
    CouchWorkerSlot *w = &sWorkers[slot];
    if (!w->active && !w->shm) { return; }

    if (w->shm) {
        w->shm->hostAlive = 0;
        w->shm->shutdownRequested = 1;
    }

#if defined(_WIN32)
    if (w->procHandle) {
        if (WaitForSingleObject(w->procHandle, 600) == WAIT_TIMEOUT) {
            TerminateProcess(w->procHandle, 0);
        }
        CloseHandle(w->procHandle);
        w->procHandle = NULL;
    }
    if (w->shm) {
        UnmapViewOfFile(w->shm);
        w->shm = NULL;
    }
    if (w->shmHandle) {
        CloseHandle(w->shmHandle);
        w->shmHandle = NULL;
    }
#else
    if (w->pid > 0) {
        kill(w->pid, SIGTERM);
        int status = 0;
        for (int tries = 0; tries < 25; tries++) {
            pid_t res = waitpid(w->pid, &status, WNOHANG);
            if (res > 0 || (res < 0 && errno == ECHILD)) {
                w->pid = 0;
                break;
            }
            usleep(20000);
        }
        if (w->pid > 0) {
            kill(w->pid, SIGKILL);
            waitpid(w->pid, &status, 0);
            w->pid = 0;
        }
    }
    if (w->shm) {
        munmap(w->shm, sizeof(struct CouchSlotShm));
        w->shm = NULL;
    }
    if (w->shmFd >= 0) {
        close(w->shmFd);
        w->shmFd = -1;
    }
    if (w->shmPath[0]) {
        unlink(w->shmPath);
        w->shmPath[0] = '\0';
    }
#endif

    w->active = false;
    w->lastFrameSeq = 0;
    w->lastRumbleSeq = 0;
}

static bool spawn_worker_slot(int slot, unsigned int port) {
    if (slot < 1 || slot >= COUCH_MAX_PLAYERS) { return false; }
    if (sWorkers[slot].active) { return true; }

    CouchWorkerSlot *w = &sWorkers[slot];
    w->active = false;
    w->lastFrameSeq = 0;
    w->lastRumbleSeq = 0;

#if defined(_WIN32)
    snprintf(w->shmPath, sizeof(w->shmPath), "Local\\sm64cc_%lu_%d", (unsigned long)GetCurrentProcessId(), slot);
    w->shmHandle = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(struct CouchSlotShm), w->shmPath);
    if (!w->shmHandle) { return false; }
    w->shm = (struct CouchSlotShm *)MapViewOfFile(w->shmHandle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(struct CouchSlotShm));
    if (!w->shm) {
        CloseHandle(w->shmHandle);
        w->shmHandle = NULL;
        return false;
    }
#else
    w->shmFd = -1;
    snprintf(w->shmPath, sizeof(w->shmPath), "/tmp/sm64cc_%d_%d.shm", (int)getpid(), slot);
    unlink(w->shmPath);
    w->shmFd = open(w->shmPath, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (w->shmFd < 0) {
        perror("[couch_coop] open shm");
        return false;
    }
    if (ftruncate(w->shmFd, (off_t)sizeof(struct CouchSlotShm)) != 0) {
        perror("[couch_coop] ftruncate shm");
        close(w->shmFd);
        w->shmFd = -1;
        unlink(w->shmPath);
        return false;
    }
    void *ptr = mmap(NULL, sizeof(struct CouchSlotShm), PROT_READ | PROT_WRITE, MAP_SHARED, w->shmFd, 0);
    if (ptr == MAP_FAILED) {
        perror("[couch_coop] mmap shm");
        close(w->shmFd);
        w->shmFd = -1;
        unlink(w->shmPath);
        return false;
    }
    w->shm = (struct CouchSlotShm *)ptr;
#endif

    memset(w->shm, 0, offsetof(struct CouchSlotShm, pixels));
    w->shm->magic = COUCH_SHM_MAGIC;
    w->shm->hostAlive = 1;
    w->shm->workerReady = 0;
    w->shm->shutdownRequested = 0;
    w->shm->slot = (uint32_t)slot;
    w->shm->serverPort = port;
    w->shm->character = kDefaultSlotChars[slot];
    w->shm->audioMode = gCouchCoopClientAudio;
    snprintf(w->shm->playerName, sizeof(w->shm->playerName), "Player %d", slot + 1);
    snprintf(w->shm->romPath, sizeof(w->shm->romPath), "%s", gRomFilename);

    const char *baseDir = fs_get_write_path("");
    snprintf(w->shm->profilePath, sizeof(w->shm->profilePath), "%scouch_p%d", baseDir, slot + 1);
    ensure_dir_exists(w->shm->profilePath);

    CouchRect r;
    compute_slot_rect(sActivePlayers, slot, sFullWinW, sFullWinH, &r);
    w->shm->targetWidth  = r.w > COUCH_MAX_FRAME_W ? COUCH_MAX_FRAME_W : r.w;
    w->shm->targetHeight = r.h > COUCH_MAX_FRAME_H ? COUCH_MAX_FRAME_H : r.h;

    const char *exePath = sys_exe_path_file();
#if defined(_WIN32)
    char cmdLine[2048];
    snprintf(cmdLine, sizeof(cmdLine), "\"%s\" --couch-worker \"%s\"", exePath, w->shmPath);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    if (!CreateProcessA(exePath, cmdLine, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        stop_worker_slot(slot);
        return false;
    }
    CloseHandle(pi.hThread);
    w->procHandle = pi.hProcess;
#else
    pid_t pid = fork();
    if (pid < 0) {
        perror("[couch_coop] fork");
        stop_worker_slot(slot);
        return false;
    }
    if (pid == 0) {
        long maxFd = sysconf(_SC_OPEN_MAX);
        if (maxFd < 0 || maxFd > 4096) { maxFd = 4096; }
        for (int fd = 3; fd < (int)maxFd; fd++) {
            close(fd);
        }
        char *argv[] = { (char *)exePath, "--couch-worker", w->shmPath, NULL };
        execv(exePath, argv);
        _exit(127);
    }
    w->pid = pid;
#endif

    w->active = true;
    return true;
}

static void recompute_active_players(void) {
    unsigned int highest = 1;
    for (int slot = 1; slot < COUCH_MAX_PLAYERS; slot++) {
        if (sWorkers[slot].active) {
            highest = (unsigned int)(slot + 1);
        }
    }
    if (highest != sActivePlayers) {
        sActivePlayers = highest;
        couch_coop_host_notify_window_size(sFullWinW, sFullWinH);
    }
}

void couch_coop_host_on_server_started(unsigned int port) {
    if (couch_coop_is_worker()) { return; }

    sHostServerRunning = true;
    sHostedPort = port;

    unsigned int target = gCouchCoopDesiredPlayers;
    if (target < 1) { target = 1; }
    if (target > COUCH_MAX_PLAYERS) { target = COUCH_MAX_PLAYERS; }

    sActivePlayers = target;
    couch_coop_host_notify_window_size(sFullWinW, sFullWinH);

    if (target > 1) {
        configMuteFocusLoss = false;
        for (unsigned int slot = 1; slot < target; slot++) {
            spawn_worker_slot((int)slot, port);
        }
        recompute_active_players();
    }
}

void couch_coop_host_on_server_stopped(void) {
    if (couch_coop_is_worker()) { return; }

    sHostServerRunning = false;
    sHostedPort = 0;
    for (int slot = 1; slot < COUCH_MAX_PLAYERS; slot++) {
        stop_worker_slot(slot);
    }
    sActivePlayers = 1;
}

void couch_coop_host_shutdown(void) {
    couch_coop_host_on_server_stopped();

    for (int slot = 1; slot < COUCH_MAX_PLAYERS; slot++) {
        if (sControllers[slot].gamepad) {
            SDL_CloseGamepad(sControllers[slot].gamepad);
            sControllers[slot].gamepad = NULL;
        } else if (sControllers[slot].joystick) {
            SDL_CloseJoystick(sControllers[slot].joystick);
            sControllers[slot].joystick = NULL;
        }
        sControllers[slot].assigned = false;

        if (sWorkers[slot].glTex) {
            glDeleteTextures(1, &sWorkers[slot].glTex);
            sWorkers[slot].glTex = 0;
        }
    }

    if (sCompProgram) { glDeleteProgram(sCompProgram); sCompProgram = 0; }
    if (sCompVbo)     { glDeleteBuffers(1, &sCompVbo); sCompVbo = 0; }
    sGlInited = false;
}

// ============================================================================
// Centralized Multi-Controller Hub (SDL3, Cross-Platform)
// ============================================================================

static bool is_instance_id_assigned(SDL_JoystickID jid) {
    for (int s = 1; s < COUCH_MAX_PLAYERS; s++) {
        if (sControllers[s].assigned && sControllers[s].instanceId == jid) {
            return true;
        }
    }
    return false;
}

void couch_coop_host_update_controllers(void) {
    if (couch_coop_is_worker()) { return; }

    // 1. Reap any worker that exited on its own
    bool anyExited = false;
    for (int slot = 1; slot < COUCH_MAX_PLAYERS; slot++) {
        if (!sWorkers[slot].active) { continue; }
#if defined(_WIN32)
        if (sWorkers[slot].procHandle && WaitForSingleObject(sWorkers[slot].procHandle, 0) == WAIT_OBJECT_0) {
            stop_worker_slot(slot);
            anyExited = true;
        }
#else
        if (sWorkers[slot].pid > 0) {
            int status = 0;
            pid_t res = waitpid(sWorkers[slot].pid, &status, WNOHANG);
            if (res > 0 || (res < 0 && errno == ECHILD)) {
                sWorkers[slot].pid = 0;
                stop_worker_slot(slot);
                anyExited = true;
            }
        }
#endif
    }
    if (anyExited) {
        recompute_active_players();
    }

    // 2. Detach any disconnected extra controllers
    for (int slot = 1; slot < COUCH_MAX_PLAYERS; slot++) {
        CouchControllerSlot *cs = &sControllers[slot];
        if (!cs->assigned) { continue; }
        bool attached = cs->gamepad
            ? SDL_GamepadConnected(cs->gamepad)
            : (cs->joystick && SDL_JoystickConnected(cs->joystick));
        if (!attached) {
            if (cs->gamepad) { SDL_CloseGamepad(cs->gamepad); cs->gamepad = NULL; }
            else if (cs->joystick) { SDL_CloseJoystick(cs->joystick); cs->joystick = NULL; }
            cs->assigned = false;
            cs->prevButtons = 0;
            if (sWorkers[slot].active && sWorkers[slot].shm) {
                sWorkers[slot].shm->padConnected = 0;
                sWorkers[slot].shm->padButtonsMask = 0;
                sWorkers[slot].shm->padLeftX = 0;
                sWorkers[slot].shm->padLeftY = 0;
                sWorkers[slot].shm->padRightX = 0;
                sWorkers[slot].shm->padRightY = 0;
                sWorkers[slot].shm->padLeftTrigger = 0;
                sWorkers[slot].shm->padRightTrigger = 0;
                sWorkers[slot].shm->padSeq++;
            }
        }
    }

    // 3. Assign newly connected controllers (other than P1's configGamepadNumber) to open slots 1..3
    int numJoysticks = 0;
    SDL_JoystickID *ids = SDL_GetJoysticks(&numJoysticks);
    if (ids) {
        SDL_JoystickID p1Id = 0;
        if (!configDisableGamepads && numJoysticks > 0 && (int)configGamepadNumber < numJoysticks) {
            p1Id = ids[configGamepadNumber];
        }

        for (int i = 0; i < numJoysticks; i++) {
            SDL_JoystickID jid = ids[i];
            if (jid == 0 || jid == p1Id || is_instance_id_assigned(jid)) { continue; }

            int freeSlot = -1;
            for (int s = 1; s < COUCH_MAX_PLAYERS; s++) {
                if (!sControllers[s].assigned) { freeSlot = s; break; }
            }
            if (freeSlot < 0) { break; }

            CouchControllerSlot *cs = &sControllers[freeSlot];
            memset(cs, 0, sizeof(*cs));
            if (SDL_IsGamepad(jid)) {
                cs->gamepad = SDL_OpenGamepad(jid);
                if (!cs->gamepad) { continue; }
                cs->joystick = SDL_GetGamepadJoystick(cs->gamepad);
                cs->instanceId = jid;
                cs->assigned = true;
                SDL_SetGamepadLED(cs->gamepad,
                    kSlotLedRGB[freeSlot][0], kSlotLedRGB[freeSlot][1], kSlotLedRGB[freeSlot][2]);
            } else {
                cs->joystick = SDL_OpenJoystick(jid);
                if (!cs->joystick) { continue; }
                cs->instanceId = jid;
                cs->assigned = true;
            }
        }
        SDL_free(ids);
    }

    // 4. Poll each extra controller -> forward pad state + rumble + mid-game drop-in
    const uint32_t dropInMask = (1u << SDL_GAMEPAD_BUTTON_SOUTH) | (1u << SDL_GAMEPAD_BUTTON_START);

    for (int slot = 1; slot < COUCH_MAX_PLAYERS; slot++) {
        CouchControllerSlot *cs = &sControllers[slot];
        if (!cs->assigned) { continue; }

        uint32_t mask = 0;
        int16_t lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;

        if (cs->gamepad) {
            lx = SDL_GetGamepadAxis(cs->gamepad, SDL_GAMEPAD_AXIS_LEFTX);
            ly = SDL_GetGamepadAxis(cs->gamepad, SDL_GAMEPAD_AXIS_LEFTY);
            rx = SDL_GetGamepadAxis(cs->gamepad, SDL_GAMEPAD_AXIS_RIGHTX);
            ry = SDL_GetGamepadAxis(cs->gamepad, SDL_GAMEPAD_AXIS_RIGHTY);
            lt = SDL_GetGamepadAxis(cs->gamepad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
            rt = SDL_GetGamepadAxis(cs->gamepad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
            for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && b < 32; b++) {
                if (SDL_GetGamepadButton(cs->gamepad, (SDL_GamepadButton)b)) {
                    mask |= (1u << b);
                }
            }
        } else if (cs->joystick) {
            int axes = SDL_GetNumJoystickAxes(cs->joystick);
            if (axes >= 2) { lx = SDL_GetJoystickAxis(cs->joystick, 0); ly = SDL_GetJoystickAxis(cs->joystick, 1); }
            if (axes >= 4) { rx = SDL_GetJoystickAxis(cs->joystick, 2); ry = SDL_GetJoystickAxis(cs->joystick, axes >= 6 ? 5 : 3); }
            if (axes >= 6) { lt = SDL_GetJoystickAxis(cs->joystick, 3); rt = SDL_GetJoystickAxis(cs->joystick, 4); }
            int btns = SDL_GetNumJoystickButtons(cs->joystick);
            for (int b = 0; b < btns && b < 32; b++) {
                if (SDL_GetJoystickButton(cs->joystick, b)) { mask |= (1u << b); }
            }
        }

        uint32_t newlyPressed = mask & ~cs->prevButtons;
        cs->prevButtons = mask;

        if (sWorkers[slot].active && sWorkers[slot].shm) {
            struct CouchSlotShm *shm = sWorkers[slot].shm;
            shm->padConnected = 1;
            shm->padButtonsMask = mask;
            shm->padLeftX = lx;
            shm->padLeftY = ly;
            shm->padRightX = rx;
            shm->padRightY = ry;
            shm->padLeftTrigger = lt;
            shm->padRightTrigger = rt;
            __sync_synchronize();
            shm->padSeq++;

            uint32_t rseq = shm->rumbleSeq;
            if (rseq != sWorkers[slot].lastRumbleSeq) {
                sWorkers[slot].lastRumbleSeq = rseq;
                if (cs->gamepad) {
                    float str = shm->rumbleStrength;
                    float len = shm->rumbleLength;
                    if (str <= 0.001f || len <= 0.001f) {
                        SDL_RumbleGamepad(cs->gamepad, 0, 0, 0);
                    } else {
                        if (str > 1.0f) { str = 1.0f; }
                        uint16_t amp = (uint16_t)(str * 65535.0f);
                        SDL_RumbleGamepad(cs->gamepad, amp, amp, (uint32_t)(len * 1000.0f));
                    }
                }
            }
        } else if (sHostServerRunning && sHostedPort > 0 && (newlyPressed & dropInMask) != 0) {
            if (configAmountOfPlayers < (unsigned int)(slot + 1)) {
                configAmountOfPlayers = COUCH_MAX_PLAYERS;
            }
            if ((unsigned int)(slot + 1) > sActivePlayers) {
                sActivePlayers = (unsigned int)(slot + 1);
                couch_coop_host_notify_window_size(sFullWinW, sFullWinH);
            }
            spawn_worker_slot(slot, sHostedPort);
            recompute_active_players();
        }
    }
}

// ============================================================================
// OpenGL 2.1 / GLES2 Single-Window Quadrant Compositor
// ============================================================================

static GLuint compile_shader(GLenum type, const char *src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(sh, sizeof(log), NULL, log);
        fprintf(stderr, "[couch_coop] shader compile error: %s\n", log);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

static bool init_compositor_gl(void) {
    if (sGlInited) { return sCompProgram != 0; }
    sGlInited = true;

#ifdef USE_GLES
    const char *vsSrc =
        "attribute vec2 aPos;\n"
        "attribute vec2 aUv;\n"
        "varying vec2 vUv;\n"
        "void main() { vUv = aUv; gl_Position = vec4(aPos, 0.0, 1.0); }\n";
    const char *fsSrc =
        "precision mediump float;\n"
        "varying vec2 vUv;\n"
        "uniform sampler2D uTex;\n"
        "uniform int uSolid;\n"
        "uniform vec3 uColor;\n"
        "void main() {\n"
        "  if (uSolid != 0) { gl_FragColor = vec4(uColor, 1.0); }\n"
        "  else { gl_FragColor = vec4(texture2D(uTex, vUv).rgb, 1.0); }\n"
        "}\n";
#else
    const char *vsSrc =
        "#version 120\n"
        "attribute vec2 aPos;\n"
        "attribute vec2 aUv;\n"
        "varying vec2 vUv;\n"
        "void main() { vUv = aUv; gl_Position = vec4(aPos, 0.0, 1.0); }\n";
    const char *fsSrc =
        "#version 120\n"
        "varying vec2 vUv;\n"
        "uniform sampler2D uTex;\n"
        "uniform int uSolid;\n"
        "uniform vec3 uColor;\n"
        "void main() {\n"
        "  if (uSolid != 0) { gl_FragColor = vec4(uColor, 1.0); }\n"
        "  else { gl_FragColor = vec4(texture2D(uTex, vUv).rgb, 1.0); }\n"
        "}\n";
#endif

    GLuint vs = compile_shader(GL_VERTEX_SHADER, vsSrc);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, fsSrc);
    if (!vs || !fs) { return false; }

    sCompProgram = glCreateProgram();
    glAttachShader(sCompProgram, vs);
    glAttachShader(sCompProgram, fs);
    glLinkProgram(sCompProgram);
    glDeleteShader(vs);
    glDeleteShader(fs);

    sAttrPos   = glGetAttribLocation(sCompProgram, "aPos");
    sAttrUv    = glGetAttribLocation(sCompProgram, "aUv");
    sUnifTex   = glGetUniformLocation(sCompProgram, "uTex");
    sUnifSolid = glGetUniformLocation(sCompProgram, "uSolid");
    sUnifColor = glGetUniformLocation(sCompProgram, "uColor");

    static const float kQuadVerts[24] = {
        -1.0f, -1.0f,  0.0f, 0.0f,
         1.0f, -1.0f,  1.0f, 0.0f,
         1.0f,  1.0f,  1.0f, 1.0f,
        -1.0f, -1.0f,  0.0f, 0.0f,
         1.0f,  1.0f,  1.0f, 1.0f,
        -1.0f,  1.0f,  0.0f, 1.0f,
    };

    glGenBuffers(1, &sCompVbo);
    GLint prevVbo = 0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevVbo);
    glBindBuffer(GL_ARRAY_BUFFER, sCompVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kQuadVerts), kQuadVerts, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prevVbo);
    return true;
}

static void draw_quad_in_rect(const CouchRect *r, GLuint tex, bool solid, float cr, float cg, float cb) {
    glViewport(r->x, r->y, (GLsizei)r->w, (GLsizei)r->h);
    glUniform1i(sUnifSolid, solid ? 1 : 0);
    if (solid) {
        glUniform3f(sUnifColor, cr, cg, cb);
    } else {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex);
        glUniform1i(sUnifTex, 0);
    }
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

void couch_coop_host_composite_opengl(uint32_t fullW, uint32_t fullH) {
    if (!couch_coop_is_active()) { return; }
    if (!init_compositor_gl()) { return; }

    GLint prevProgram = 0, prevVbo = 0, prevActiveTex = 0, prevTex0 = 0;
    GLint prevViewport[4] = { 0 };
    GLboolean prevDepthTest = glIsEnabled(GL_DEPTH_TEST);
    GLboolean prevBlend     = glIsEnabled(GL_BLEND);
    GLboolean prevScissor   = glIsEnabled(GL_SCISSOR_TEST);
    GLboolean prevCull      = glIsEnabled(GL_CULL_FACE);
    GLboolean prevDepthMask = GL_TRUE;

    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevVbo);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTex);
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &prevDepthMask);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);

    glUseProgram(sCompProgram);
    glBindBuffer(GL_ARRAY_BUFFER, sCompVbo);
    glEnableVertexAttribArray((GLuint)sAttrPos);
    glEnableVertexAttribArray((GLuint)sAttrUv);
    glVertexAttribPointer((GLuint)sAttrPos, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void *)0);
    glVertexAttribPointer((GLuint)sAttrUv,  2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void *)(2 * sizeof(float)));

    for (unsigned int slot = 1; slot < sActivePlayers; slot++) {
        CouchRect r;
        compute_slot_rect(sActivePlayers, (int)slot, fullW, fullH, &r);

        CouchWorkerSlot *w = &sWorkers[slot];
        if (!w->active || !w->shm) {
            draw_quad_in_rect(&r, 0, true, 0.05f, 0.055f, 0.075f);
            continue;
        }

        uint32_t seq = w->shm->frameSeq;
        if (seq > 0) {
            if (!w->glTex) {
                glGenTextures(1, &w->glTex);
                glBindTexture(GL_TEXTURE_2D, w->glTex);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
            if (seq != w->lastFrameSeq) {
                __sync_synchronize();
                uint32_t buf = w->shm->frontBuf & 1u;
                uint32_t fw = w->shm->frameWidth[buf];
                uint32_t fh = w->shm->frameHeight[buf];
                if (fw >= 64 && fh >= 64 && fw <= COUCH_MAX_FRAME_W && fh <= COUCH_MAX_FRAME_H) {
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, w->glTex);
                    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                    if (fw != w->texW || fh != w->texH) {
                        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)fw, (GLsizei)fh, 0, GL_RGBA, GL_UNSIGNED_BYTE, w->shm->pixels[buf]);
                        w->texW = fw;
                        w->texH = fh;
                    } else {
                        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)fw, (GLsizei)fh, GL_RGBA, GL_UNSIGNED_BYTE, w->shm->pixels[buf]);
                    }
                    w->lastFrameSeq = seq;
                }
            }
            if (w->texW > 0 && w->texH > 0) {
                draw_quad_in_rect(&r, w->glTex, false, 0, 0, 0);
            } else {
                draw_quad_in_rect(&r, 0, true, 0.05f, 0.055f, 0.075f);
            }
        } else {
            draw_quad_in_rect(&r, 0, true, 0.05f, 0.055f, 0.075f);
        }
    }

    if (sActivePlayers == 3) {
        CouchRect q4;
        compute_slot_rect(3, 3, fullW, fullH, &q4);
        draw_quad_in_rect(&q4, 0, true, 0.045f, 0.048f, 0.062f);
    }

    glDisableVertexAttribArray((GLuint)sAttrPos);
    glDisableVertexAttribArray((GLuint)sAttrUv);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex0);
    glActiveTexture((GLenum)prevActiveTex);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prevVbo);
    glUseProgram((GLuint)prevProgram);
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    glDepthMask(prevDepthMask);
    if (prevDepthTest) { glEnable(GL_DEPTH_TEST); } else { glDisable(GL_DEPTH_TEST); }
    if (prevBlend)     { glEnable(GL_BLEND); }      else { glDisable(GL_BLEND); }
    if (prevScissor)   { glEnable(GL_SCISSOR_TEST); } else { glDisable(GL_SCISSOR_TEST); }
    if (prevCull)      { glEnable(GL_CULL_FACE); }  else { glDisable(GL_CULL_FACE); }
}
