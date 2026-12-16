#ifndef COUCH_COOP_H
#define COUCH_COOP_H

#include <stdint.h>
#include <stdbool.h>

#define COUCH_MAX_PLAYERS 4
#define COUCH_SHM_MAGIC   0x534D3634u

#define COUCH_MAX_FRAME_W 1920
#define COUCH_MAX_FRAME_H 1080
#define COUCH_FRAME_BYTES (COUCH_MAX_FRAME_W * COUCH_MAX_FRAME_H * 4)

enum CouchSplitMode {
    COUCH_SPLIT_HORIZONTAL = 0, // Top / Bottom (2-player default)
    COUCH_SPLIT_VERTICAL   = 1, // Left / Right
};

enum CouchAudioMode {
    COUCH_AUDIO_SFX_ONLY = 0, // P2-P4 play SFX only (no echoed music)
    COUCH_AUDIO_MUTED    = 1, // P2-P4 completely muted
};

// Shared-memory IPC contract between host P1 and each headless worker (slots 1..3)
struct CouchSlotShm {
    // Lifecycle
    volatile uint32_t magic;
    volatile uint32_t hostAlive;
    volatile uint32_t workerReady;
    volatile uint32_t shutdownRequested;

    // Static init config (written by host before spawning worker)
    uint32_t slot;        // 1..3
    uint32_t serverPort;  // Localhost UDP port
    uint32_t character;   // enum CharacterType (CT_LUIGI, CT_TOAD, CT_WALUIGI, etc.)
    uint32_t audioMode;   // enum CouchAudioMode
    char     playerName[64];
    char     romPath[1024];
    char     profilePath[1024];

    // Dynamic viewport resize (host -> worker)
    volatile uint32_t targetWidth;
    volatile uint32_t targetHeight;

    // Live gamepad input (host -> worker)
    volatile uint32_t padSeq;
    volatile uint32_t padConnected;
    volatile uint32_t padButtonsMask; // bit i = SDL_GamepadButton i
    volatile int16_t  padLeftX;
    volatile int16_t  padLeftY;
    volatile int16_t  padRightX;
    volatile int16_t  padRightY;
    volatile int16_t  padLeftTrigger;
    volatile int16_t  padRightTrigger;

    // Live mouse forwarding (host -> worker)
    volatile int32_t  mouseX;
    volatile int32_t  mouseY;
    volatile uint32_t mouseButtons;

    // Rumble feedback (worker -> host)
    volatile uint32_t rumbleSeq;
    volatile float    rumbleStrength;
    volatile float    rumbleLength;

    // Double-buffered RGBA frame buffer (worker -> host)
    volatile uint32_t frameSeq;
    volatile uint32_t frontBuf; // 0 or 1
    volatile uint32_t frameWidth[2];
    volatile uint32_t frameHeight[2];
    uint8_t           pixels[2][COUCH_FRAME_BYTES];
};

// Host settings exposed to DJUI Host panel
extern unsigned int gCouchCoopDesiredPlayers; // 1 = Off, 2..4 = Couch Coop
extern unsigned int gCouchCoopTwoPlayerSplit; // enum CouchSplitMode
extern unsigned int gCouchCoopClientAudio;    // enum CouchAudioMode

// Mode queries
bool couch_coop_is_worker(void);
bool couch_coop_is_active(void);
unsigned int couch_coop_get_active_players(void);
unsigned int couch_coop_get_connected_extra_controllers(void);

// Worker-side API
bool couch_coop_worker_open(const char *shmPath);
struct CouchSlotShm *couch_coop_worker_get_shm(void);
void couch_coop_worker_close(void);
void couch_coop_worker_apply_config(void);
void couch_coop_worker_send_rumble(float strength, float length);

// Worker offscreen window-manager hooks
void couch_coop_worker_gfx_init(const char *window_title);
void couch_coop_worker_get_dimensions(uint32_t *width, uint32_t *height);
void couch_coop_worker_handle_events(void);
bool couch_coop_worker_start_frame(void);
void couch_coop_worker_swap_buffers_begin(void);
void couch_coop_worker_shutdown(void);
void couch_coop_worker_delay(unsigned int ms);

// Host-side API
void couch_coop_host_on_server_started(unsigned int port);
void couch_coop_host_on_server_stopped(void);
void couch_coop_host_shutdown(void);
void couch_coop_host_update_controllers(void);
void couch_coop_host_get_p1_viewport(uint32_t fullW, uint32_t fullH, int *outX, int *outY, uint32_t *outW, uint32_t *outH);
void couch_coop_host_notify_window_size(uint32_t fullW, uint32_t fullH);
void couch_coop_host_composite_opengl(uint32_t fullW, uint32_t fullH);
void couch_coop_host_forward_mouse(float fullX, float fullY, uint32_t buttons, uint32_t fullW, uint32_t fullH);

#endif // COUCH_COOP_H
