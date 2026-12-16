#include "couch_coop.h"

#include <stdio.h>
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
#include <sys/mman.h>
#ifdef OSX_BUILD
#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#else
#define GL_GLEXT_PROTOTYPES 1
#include <SDL3/SDL.h>
#ifdef USE_GLES
#include <SDL3/SDL_opengles2.h>
#else
#include <SDL3/SDL_opengl.h>
#endif
#endif
#endif

#include "pc/pc_main.h"
#include "pc/configfile.h"
#include "pc/cliopts.h"
#include "pc/controller/controller_bind_mapping.h"
#include "game/characters.h"
#include "game/player_palette.h"

static struct CouchSlotShm *sWorkerShm = NULL;
#if defined(_WIN32)
static HANDLE sShmHandle = NULL;
static SDL_Window *sHiddenWnd = NULL;
static SDL_GLContext sGlCtx = NULL;
#else
static int sShmFd = -1;
#ifdef OSX_BUILD
static CGLContextObj sCglCtx = NULL;
#else
static SDL_Window *sHiddenWnd = NULL;
static SDL_GLContext sGlCtx = NULL;
#endif
#endif

static GLuint sFbo = 0;
static GLuint sColorTex = 0;
static GLuint sDepthRbo = 0;
static uint32_t sWidth = 640;
static uint32_t sHeight = 360;

bool couch_coop_is_worker(void) {
    return sWorkerShm != NULL;
}

struct CouchSlotShm *couch_coop_worker_get_shm(void) {
    return sWorkerShm;
}

bool couch_coop_worker_open(const char *shmPath) {
    if (!shmPath || !shmPath[0]) { return false; }

#if defined(_WIN32)
    sShmHandle = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, shmPath);
    if (!sShmHandle) {
        fprintf(stderr, "[couch_coop] OpenFileMapping failed for '%s'\n", shmPath);
        return false;
    }
    sWorkerShm = (struct CouchSlotShm *)MapViewOfFile(sShmHandle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(struct CouchSlotShm));
    if (!sWorkerShm) {
        CloseHandle(sShmHandle);
        sShmHandle = NULL;
        return false;
    }
#else
    sShmFd = open(shmPath, O_RDWR);
    if (sShmFd < 0) {
        perror("[couch_coop] worker open shm");
        return false;
    }
    void *ptr = mmap(NULL, sizeof(struct CouchSlotShm), PROT_READ | PROT_WRITE, MAP_SHARED, sShmFd, 0);
    if (ptr == MAP_FAILED) {
        perror("[couch_coop] worker mmap shm");
        close(sShmFd);
        sShmFd = -1;
        return false;
    }
    sWorkerShm = (struct CouchSlotShm *)ptr;
#endif

    if (sWorkerShm->magic != COUCH_SHM_MAGIC) {
        fprintf(stderr, "[couch_coop] invalid shm magic: 0x%x\n", sWorkerShm->magic);
        couch_coop_worker_close();
        return false;
    }

    snprintf(gCLIOpts.savePath, SYS_MAX_PATH, "%s", sWorkerShm->profilePath);
    gCLIOpts.hideLoadingScreen = true;
    gCLIOpts.skipUpdateCheck = true;
    gCLIOpts.noDiscord = true;
    gCLIOpts.fullscreen = 2; // windowed
    gCLIOpts.width = sWorkerShm->targetWidth ? sWorkerShm->targetWidth : 640;
    gCLIOpts.height = sWorkerShm->targetHeight ? sWorkerShm->targetHeight : 360;
    gCLIOpts.network = NT_CLIENT;
    snprintf(gCLIOpts.joinIp, IP_MAX_LEN, "127.0.0.1");
    gCLIOpts.networkPort = sWorkerShm->serverPort;
    snprintf(gCLIOpts.playerName, MAX_CONFIG_STRING, "%s", sWorkerShm->playerName);

    return true;
}

void couch_coop_worker_apply_config(void) {
    if (!sWorkerShm) { return; }

    static const struct PlayerPalette kCharPalettes[5] = {
        // Mario
        {{{ 0x00, 0x00, 0xFF }, { 0xFF, 0x00, 0x00 }, { 0xFF, 0xFF, 0xFF }, { 0x72, 0x1C, 0x0E }, { 0x73, 0x06, 0x00 }, { 0xFE, 0xC1, 0x79 }, { 0xFF, 0x00, 0x00 }, { 0xFF, 0x00, 0x00 }}},
        // Luigi
        {{{ 0x00, 0x00, 0xFF }, { 0x00, 0xFF, 0x00 }, { 0xFF, 0xFF, 0xFF }, { 0x72, 0x1C, 0x0E }, { 0x73, 0x06, 0x00 }, { 0xFE, 0xC1, 0x79 }, { 0x00, 0xFF, 0x00 }, { 0x00, 0xFF, 0x00 }}},
        // Toad
        {{{ 0xFF, 0xFF, 0xFF }, { 0x4C, 0x2C, 0xD3 }, { 0xFF, 0xFF, 0xFF }, { 0x68, 0x40, 0x1B }, { 0x73, 0x06, 0x00 }, { 0xFE, 0xD5, 0xA1 }, { 0xFF, 0x00, 0x00 }, { 0xFF, 0x00, 0x00 }}},
        // Waluigi
        {{{ 0x16, 0x16, 0x27 }, { 0x61, 0x26, 0xB0 }, { 0xFF, 0xFF, 0xFF }, { 0xFE, 0x76, 0x00 }, { 0x73, 0x53, 0x00 }, { 0xFE, 0xC1, 0x79 }, { 0x61, 0x26, 0xB0 }, { 0xFF, 0xDE, 0x00 }}},
        // Wario
        {{{ 0x7F, 0x20, 0x7A }, { 0xFF, 0xBD, 0x00 }, { 0xFF, 0xFF, 0xFF }, { 0x0E, 0x72, 0x1C }, { 0x73, 0x53, 0x00 }, { 0xFE, 0xC1, 0x79 }, { 0xFF, 0xBD, 0x00 }, { 0x00, 0x00, 0xFF }}},
    };

    if (sWorkerShm->character < CT_MAX) {
        configPlayerModel = sWorkerShm->character;
        if (sWorkerShm->character < 5) {
            configPlayerPalette = kCharPalettes[sWorkerShm->character];
        }
    }
    configWindow.fullscreen = false;
    configWindow.vsync = false;
    configDisableGamepads = false;
    configMuteFocusLoss = false;
    if (sWorkerShm->audioMode == COUCH_AUDIO_MUTED) {
        gMasterVolume = 0.0f;
    }
}

void couch_coop_worker_send_rumble(float strength, float length) {
    if (!sWorkerShm) { return; }
    sWorkerShm->rumbleStrength = strength;
    sWorkerShm->rumbleLength = length;
    __sync_synchronize();
    sWorkerShm->rumbleSeq++;
}

void couch_coop_worker_close(void) {
    if (!sWorkerShm) { return; }
    sWorkerShm->workerReady = 0;
#if defined(_WIN32)
    UnmapViewOfFile(sWorkerShm);
    if (sShmHandle) { CloseHandle(sShmHandle); sShmHandle = NULL; }
#else
    munmap(sWorkerShm, sizeof(struct CouchSlotShm));
    if (sShmFd >= 0) { close(sShmFd); sShmFd = -1; }
#endif
    sWorkerShm = NULL;
}

// ============================================================================
// Offscreen OpenGL FBO Backend for Workers
// ============================================================================

static void worker_make_current(void) {
#ifdef OSX_BUILD
    if (sCglCtx) { CGLSetCurrentContext(sCglCtx); }
#else
    if (sHiddenWnd && sGlCtx) { SDL_GL_MakeCurrent(sHiddenWnd, sGlCtx); }
#endif
}

static void worker_destroy_fbo(void) {
    worker_make_current();
#ifdef OSX_BUILD
    if (sFbo)      { glDeleteFramebuffersEXT(1, &sFbo); sFbo = 0; }
    if (sDepthRbo) { glDeleteRenderbuffersEXT(1, &sDepthRbo); sDepthRbo = 0; }
#else
    if (sFbo)      { glDeleteFramebuffers(1, &sFbo); sFbo = 0; }
    if (sDepthRbo) { glDeleteRenderbuffers(1, &sDepthRbo); sDepthRbo = 0; }
#endif
    if (sColorTex) { glDeleteTextures(1, &sColorTex); sColorTex = 0; }
}

static bool worker_create_fbo(uint32_t w, uint32_t h) {
    if (w < 64) { w = 64; }
    if (h < 64) { h = 64; }
    if (w > COUCH_MAX_FRAME_W) { w = COUCH_MAX_FRAME_W; }
    if (h > COUCH_MAX_FRAME_H) { h = COUCH_MAX_FRAME_H; }

    worker_destroy_fbo();
    worker_make_current();

    glGenTextures(1, &sColorTex);
    glBindTexture(GL_TEXTURE_2D, sColorTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindTexture(GL_TEXTURE_2D, 0);

#ifdef OSX_BUILD
    glGenRenderbuffersEXT(1, &sDepthRbo);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, sDepthRbo);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT24, (GLsizei)w, (GLsizei)h);

    glGenFramebuffersEXT(1, &sFbo);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, sFbo);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, sColorTex, 0);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, sDepthRbo);
    GLenum status = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);
    if (status != GL_FRAMEBUFFER_COMPLETE_EXT) {
        fprintf(stderr, "[couch_coop] worker FBO incomplete: 0x%x\n", status);
        return false;
    }
#else
    glGenRenderbuffers(1, &sDepthRbo);
    glBindRenderbuffer(GL_RENDERBUFFER, sDepthRbo);
#ifdef USE_GLES
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, (GLsizei)w, (GLsizei)h);
#else
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, (GLsizei)w, (GLsizei)h);
#endif

    glGenFramebuffers(1, &sFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, sFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sColorTex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, sDepthRbo);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "[couch_coop] worker FBO incomplete: 0x%x\n", status);
        return false;
    }
#endif

    sWidth = w;
    sHeight = h;
    return true;
}

void couch_coop_worker_gfx_init(UNUSED const char *window_title) {
#ifdef OSX_BUILD
    CGLPixelFormatAttribute attrs[] = {
        kCGLPFAAccelerated,
        kCGLPFAColorSize, 24,
        kCGLPFAAlphaSize, 8,
        kCGLPFADepthSize, 24,
        kCGLPFAAllowOfflineRenderers,
        0
    };
    CGLPixelFormatObj pix = NULL;
    GLint npix = 0;
    if (CGLChoosePixelFormat(attrs, &pix, &npix) != kCGLNoError || !pix) {
        fprintf(stderr, "[couch_coop] CGLChoosePixelFormat failed\n");
        exit(1);
    }
    if (CGLCreateContext(pix, NULL, &sCglCtx) != kCGLNoError || !sCglCtx) {
        CGLDestroyPixelFormat(pix);
        fprintf(stderr, "[couch_coop] CGLCreateContext failed\n");
        exit(1);
    }
    CGLDestroyPixelFormat(pix);
    CGLSetCurrentContext(sCglCtx);
#else
    SDL_Init(SDL_INIT_VIDEO);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
#ifdef USE_GLES
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
#endif
    sHiddenWnd = SDL_CreateWindow("sm64coopdx_worker", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (!sHiddenWnd) {
        fprintf(stderr, "[couch_coop] SDL_CreateWindow failed: %s\n", SDL_GetError());
        exit(1);
    }
    sGlCtx = SDL_GL_CreateContext(sHiddenWnd);
    if (!sGlCtx) {
        fprintf(stderr, "[couch_coop] SDL_GL_CreateContext failed: %s\n", SDL_GetError());
        exit(1);
    }
    SDL_GL_MakeCurrent(sHiddenWnd, sGlCtx);
#if defined(_WIN32)
    glewInit();
#endif
#endif

    uint32_t initW = (sWorkerShm && sWorkerShm->targetWidth >= 64) ? sWorkerShm->targetWidth : 640;
    uint32_t initH = (sWorkerShm && sWorkerShm->targetHeight >= 64) ? sWorkerShm->targetHeight : 360;
    if (!worker_create_fbo(initW, initH)) {
        exit(1);
    }

    controller_bind_init();
    if (sWorkerShm) {
        sWorkerShm->workerReady = 1;
    }
}

void couch_coop_worker_get_dimensions(uint32_t *width, uint32_t *height) {
    if (width)  { *width = sWidth; }
    if (height) { *height = sHeight; }
}

void couch_coop_worker_handle_events(void) {
    if (!sWorkerShm || sWorkerShm->shutdownRequested || !sWorkerShm->hostAlive) {
        game_exit();
        return;
    }
#if !defined(_WIN32)
    if (getppid() == 1) {
        game_exit();
        return;
    }
#endif
#ifndef OSX_BUILD
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_EVENT_QUIT) {
            game_exit();
            return;
        }
    }
#endif

    uint32_t tw = sWorkerShm->targetWidth;
    uint32_t th = sWorkerShm->targetHeight;
    if (tw > COUCH_MAX_FRAME_W) { tw = COUCH_MAX_FRAME_W; }
    if (th > COUCH_MAX_FRAME_H) { th = COUCH_MAX_FRAME_H; }
    if (tw >= 64 && th >= 64 && (tw != sWidth || th != sHeight)) {
        worker_create_fbo(tw, th);
        configWindow.w = sWidth;
        configWindow.h = sHeight;
    }
}

bool couch_coop_worker_start_frame(void) {
    worker_make_current();
#ifdef OSX_BUILD
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, sFbo);
#else
    glBindFramebuffer(GL_FRAMEBUFFER, sFbo);
#endif
    return true;
}

void couch_coop_worker_swap_buffers_begin(void) {
    if (!sWorkerShm) { return; }
    worker_make_current();
#ifdef OSX_BUILD
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, sFbo);
#else
    glBindFramebuffer(GL_FRAMEBUFFER, sFbo);
#endif

    // Ensure opaque alpha (1.0)
    GLboolean scissorOn = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (scissorOn) { glEnable(GL_SCISSOR_TEST); }

    uint32_t backBuf = 1u - (sWorkerShm->frontBuf & 1u);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, (GLsizei)sWidth, (GLsizei)sHeight, GL_RGBA, GL_UNSIGNED_BYTE, sWorkerShm->pixels[backBuf]);

    sWorkerShm->frameWidth[backBuf] = sWidth;
    sWorkerShm->frameHeight[backBuf] = sHeight;
    __sync_synchronize();
    sWorkerShm->frontBuf = backBuf;
    __sync_synchronize();
    sWorkerShm->frameSeq++;
}

void couch_coop_worker_shutdown(void) {
    worker_destroy_fbo();
#ifdef OSX_BUILD
    if (sCglCtx) {
        CGLSetCurrentContext(NULL);
        CGLDestroyContext(sCglCtx);
        sCglCtx = NULL;
    }
#else
    if (sGlCtx)     { SDL_GL_DestroyContext(sGlCtx); sGlCtx = NULL; }
    if (sHiddenWnd) { SDL_DestroyWindow(sHiddenWnd); sHiddenWnd = NULL; }
    SDL_Quit();
#endif
    couch_coop_worker_close();
}

void couch_coop_worker_delay(unsigned int ms) {
#if defined(_WIN32)
    Sleep(ms);
#else
    usleep(ms * 1000);
#endif
}
