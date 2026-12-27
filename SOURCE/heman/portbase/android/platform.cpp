#include <algorithm>
#include <cmath>
#include "so_util.h"
/*
 * ANativeWindow, ALooper and AInputQueue backed by SDL2.
 *
 * The game runs its own loop: it calls ALooper_pollAll(), drains AInputQueue,
 * and draws. So the job here is to pump SDL and translate its events into the
 * Android event objects the game already knows how to read.
 *
 * The OUYA build expects a gamepad and the Play build expects touch, so both
 * are produced: buttons/sticks become key events, and the right stick also
 * synthesises touch points for the Play build's twin-stick controls.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>   /* strcasecmp, for the button-layout override */
#include <deque>

#include <SDL2/SDL.h>

#include "android_api.h"
#include "app_exit.h"
#include "trace.h"
#include "../src/port_env.h"

/* Android keycodes the game cares about (from android/keycodes.h). */
enum {
    AKEYCODE_BACK          = 4,
    AKEYCODE_DPAD_UP       = 19,
    AKEYCODE_MENU          = 82,
    AKEYCODE_DPAD_DOWN     = 20,
    AKEYCODE_DPAD_LEFT     = 21,
    AKEYCODE_DPAD_RIGHT    = 22,
    AKEYCODE_DPAD_CENTER   = 23,
    AKEYCODE_BUTTON_A      = 96,
    AKEYCODE_BUTTON_B      = 97,
    AKEYCODE_BUTTON_X      = 99,
    AKEYCODE_BUTTON_Y      = 100,
    AKEYCODE_BUTTON_L1     = 102,
    AKEYCODE_BUTTON_R1     = 103,
    AKEYCODE_BUTTON_L2     = 104,
    AKEYCODE_BUTTON_R2     = 105,
    AKEYCODE_BUTTON_START  = 108,
    AKEYCODE_BUTTON_SELECT = 109,
};

/* ------------------------------------------------------------------ *
 * The event object handed to the game. One struct serves both key and
 * motion events; the game picks fields via the AKeyEvent and AMotionEvent
 * accessors, so a tagged union is enough.
 * ------------------------------------------------------------------ */
#define MAX_POINTERS 4

/*
 * The axis numbers from android/input.h. They are not sequential with X and Y
 * because the list grew over several API levels, and the game indexes a table
 * by them, so the gaps have to be preserved.
 *
 * MAX_AXIS is 48 in Android; sizing the array to the highest one this port
 * ever fills keeps the event struct small, and getAxisValue() range-checks.
 */
enum {
    AMOTION_EVENT_AXIS_X        = 0,
    AMOTION_EVENT_AXIS_Y        = 1,
    AMOTION_EVENT_AXIS_Z        = 11,
    AMOTION_EVENT_AXIS_RZ       = 14,
    AMOTION_EVENT_AXIS_HAT_X    = 15,
    AMOTION_EVENT_AXIS_HAT_Y    = 16,
    AMOTION_EVENT_AXIS_LTRIGGER = 17,
    AMOTION_EVENT_AXIS_RTRIGGER = 18,
    AMOTION_EVENT_MAX_AXIS      = 19,
};

struct AInputEvent {
    int32_t type;
    int32_t source;
    int32_t deviceId;
    int32_t action;
    int32_t flags;
    int32_t metaState;
    /* key */
    int32_t keyCode;
    /* motion */
    size_t  pointerCount;
    int32_t pointerId[MAX_POINTERS];
    float   x[MAX_POINTERS];
    float   y[MAX_POINTERS];
    /* Every other axis, indexed by its AMOTION_EVENT_AXIS_* number. A real
     * joystick MotionEvent carries all of its axes at once, not one per
     * event, so they travel together here too. */
    float   axis[AMOTION_EVENT_MAX_AXIS];
};

struct AInputQueue {
    std::deque<AInputEvent *> pending;
};

static AInputQueue *g_queue   = NULL;
static SDL_Window  *g_window  = NULL;
static int          g_width   = 640;
static int          g_height  = 480;

static void face_layout_init(void);

extern "C" void android_platform_init(SDL_Window *win, int w, int h)
{
    g_window = win;
    g_width  = w;
    g_height = h;
    if (!g_queue)
        g_queue = new AInputQueue();
    face_layout_init();
}

/*
 * The handle the loader hands to onNativeWindowCreated. There is exactly one
 * surface — the SDL window — and every ANativeWindow_* entry point below
 * disregards its argument, but the game stores this pointer and tests it
 * against null to decide whether it has a surface at all, so it has to be a
 * real, stable, non-null value.
 */
extern "C" ANativeWindow *android_platform_window(void)
{
    return (ANativeWindow *)g_window;
}

extern "C" AInputQueue *android_platform_queue(void)
{
    if (!g_queue)
        g_queue = new AInputQueue();
    return g_queue;
}

/* ------------------------------------------------------------------ *
 * ANativeWindow — there is exactly one, and it is the SDL window.
 * ------------------------------------------------------------------ */
extern "C" int32_t ANativeWindow_getWidth(ANativeWindow *window)
{
    (void)window;
    return g_width;
}

extern "C" int32_t ANativeWindow_getHeight(ANativeWindow *window)
{
    (void)window;
    return g_height;
}

extern "C" int32_t ANativeWindow_setBuffersGeometry(ANativeWindow *window,
                                                    int32_t width, int32_t height,
                                                    int32_t format)
{
    /*
     * On Android this requests a different backbuffer size. Here the surface is
     * owned by SDL/EGL and fixed at the panel's 640x480, so this is accepted
     * and ignored: honouring it would fight the KMS mode.
     */
    (void)window; (void)width; (void)height; (void)format;
    return 0;
}

/* ------------------------------------------------------------------ *
 * Event translation
 * ------------------------------------------------------------------ */
static AInputEvent *new_event(int32_t type, int32_t source)
{
    AInputEvent *ev = (AInputEvent *)calloc(1, sizeof(AInputEvent));
    ev->type     = type;
    ev->source   = source;
    ev->deviceId = 1;
    return ev;
}

static void push_key(int32_t keyCode, bool down)
{
    AInputEvent *ev = new_event(AINPUT_EVENT_TYPE_KEY, AINPUT_SOURCE_GAMEPAD);
    ev->action  = down ? AKEY_EVENT_ACTION_DOWN : AKEY_EVENT_ACTION_UP;
    ev->keyCode = keyCode;
    android_platform_queue()->pending.push_back(ev);
}

/*
 * Two ways to speak to this game, selected by <PREFIX>_INPUT. Joystick is the
 * default, and the device settled which one is right.
 *
 * "touch" synthesises fingers: the port pretends to be a thumb on each half of
 * the screen. It is what this port did from the start, inherited from an earlier
 * 2, and on this build it cannot work at all. The APK is the OUYA release -
 * a console with no touchscreen - and the engine rejects touch outright:
 *
 *     [W/native-activity] WARNING: Unknown input source (4098)!
 *
 * 4098 is 0x1002, AINPUT_SOURCE_TOUCHSCREEN. Every synthetic finger was
 * discarded, which is why the on-screen cursor moved (this port draws it) but
 * nothing could ever be selected with it.
 *
 * "joystick" talks to the game as a controller, which is what this build was
 * made for. See AMotionEvent_getAxisValue() for how it reads the sticks - the
 * answer is not the obvious one, and getting it wrong killed the process.
 */
static bool input_is_joystick(void)
{
    static int mode = -1;
    if (mode < 0) {
        const char *env = port_getenv("INPUT");
        mode = (env && strcmp(env, "touch") == 0) ? 0 : 1;
        SDL_Log("input mode: %s", mode ? "joystick (native controller)" : "touch (synthetic fingers)");
    }
    return mode == 1;
}

/*
 * The current position of every joystick axis.
 *
 * On Android a joystick MotionEvent is a snapshot of the whole device: all
 * axes at once, not one event per axis. SDL reports them one at a time, so the
 * live values are kept here and every event carries the complete set. A game
 * that reads an axis this port never touched then gets a resting 0 rather than
 * whatever the last event happened to leave behind.
 */
static float g_axis[AMOTION_EVENT_MAX_AXIS];

static void push_joystick(float x, float y)
{
    g_axis[AMOTION_EVENT_AXIS_X] = x;
    g_axis[AMOTION_EVENT_AXIS_Y] = y;

    AInputEvent *ev = new_event(AINPUT_EVENT_TYPE_MOTION, AINPUT_SOURCE_JOYSTICK);
    ev->action       = AMOTION_EVENT_ACTION_MOVE;
    ev->pointerCount = 1;
    ev->pointerId[0] = 0;
    ev->x[0]         = x;
    ev->y[0]         = y;
    memcpy(ev->axis, g_axis, sizeof(ev->axis));
    android_platform_queue()->pending.push_back(ev);
}

static void push_motion(int32_t action, float x, float y, int32_t pointerId)
{
    AInputEvent *ev = new_event(AINPUT_EVENT_TYPE_MOTION, AINPUT_SOURCE_TOUCHSCREEN);
    ev->action       = action;
    ev->pointerCount = 1;
    ev->pointerId[0] = pointerId;
    ev->x[0]         = x;
    ev->y[0]         = y;
    android_platform_queue()->pending.push_back(ev);
}

/*
 * Which SDL button carries the letter the player sees. SDL names the face
 * buttons by position - its "A" is always the bottom one - while these
 * handhelds are silkscreened Nintendo style, with A on the right. Defined here
 * rather than next to face_layout_init() because map_button() needs them.
 * <PREFIX>_FACE_LAYOUT=xbox switches them for a handheld lettered the other way.
 */
static uint8_t g_fire_pad_button   = SDL_CONTROLLER_BUTTON_B;
static uint8_t g_cursor_pad_button = SDL_CONTROLLER_BUTTON_A;

static bool face_keys_are_legacy(void);

static int32_t map_button(int button)
{
    switch (button) {
    /*
     * The two face buttons, by silkscreen rather than by SDL's position.
     *
     * In touch mode these are the fire and cursor-tap buttons and never became
     * gamepad keys - B was left unmapped on purpose, because in an earlier port the
     * engine read it as something else entirely.
     *
     * In joystick mode that leaves the handheld's main button doing nothing,
     * which is exactly what the device showed: menus could only be accepted
     * with R1. So here the button a player reads as "A" sends BUTTON_A and the
     * one they read as "B" sends BUTTON_B, which is what a controller-era
     * build like this OUYA one expects. <PREFIX>_FACE_KEYS=legacy restores the
     * old behaviour if some menu turns out to disagree.
     */
    case SDL_CONTROLLER_BUTTON_A:
    case SDL_CONTROLLER_BUTTON_B:
        if (!input_is_joystick() || face_keys_are_legacy())
            return (button == SDL_CONTROLLER_BUTTON_A) ? AKEYCODE_BUTTON_A : 0;
        return (button == g_fire_pad_button) ? AKEYCODE_BUTTON_A : AKEYCODE_BUTTON_B;

    case SDL_CONTROLLER_BUTTON_X:             return AKEYCODE_BUTTON_X;
    case SDL_CONTROLLER_BUTTON_Y:             return AKEYCODE_BUTTON_Y;
    /*
     * Start opens the game's menu, and the keycode for that is MENU, not BACK.
     *
     * BACK is the Android convention and it is what this port sent at first,
     * but pressing Start did nothing at all. The engine's key handler is a
     * jump table, not a chain of comparisons, which is why grepping the
     * disassembly for the constant finds nothing:
     *
     *     34444: sub  r4, r4, #19          ; keycode - 19
     *     34448: cmp  r4, #88              ; in range 19..107?
     *     3444c: addls pc, pc, r4, lsl #2  ; dispatch
     *     34450: b    <default>            ; everything else, silently
     *
     * BACK is 4, below the table, so it fell straight through to the default
     * case. MENU is 82, index 63, and has a real entry. BUTTON_START (108) is
     * one past the end of the table, so it would have been just as dead.
     */
    case SDL_CONTROLLER_BUTTON_START:         return AKEYCODE_MENU;
    case SDL_CONTROLLER_BUTTON_BACK:          return AKEYCODE_BUTTON_SELECT;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  return AKEYCODE_BUTTON_L1;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return AKEYCODE_BUTTON_R1;
    case SDL_CONTROLLER_BUTTON_DPAD_UP:       return AKEYCODE_DPAD_UP;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:     return AKEYCODE_DPAD_DOWN;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:     return AKEYCODE_DPAD_LEFT;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:    return AKEYCODE_DPAD_RIGHT;
    default:                                  return 0;
    }
}

/*
 * The Play build is a two-thumb touch game: a virtual stick under each thumb,
 * left to walk and right to aim and fire. Both are therefore driven the same
 * way - hold a finger down in that half of the screen and drag it - and the
 * only difference between them is which half and which pointer id.
 *
 * Pointer ids matter: the engine tracks the two thumbs independently, so they
 * must never share one.
 */
#define STICK_DEADZONE  8000
#define MOVE_POINTER_ID 0
#define AIM_POINTER_ID  1

struct VirtualStick {
    float centre_x_frac;
    float span_x_frac;
    int32_t pointer_id;
    bool held;
};

/*
 * The thumbs sit low on the screen, where a thumb actually rests - not at mid
 * height. Centring them vertically put the top of the aim stick's travel at
 * y=48 on a 480px panel, right on top of the HUD's pause button, so aiming
 * upward opened the menu by itself. Keeping the touches in the lower band
 * leaves the whole HUD untouched.
 */
#define STICK_CENTRE_Y 0.72f
#define STICK_SPAN_Y   0.16f

/*
 * Back to the layout the game documents: walk on the left, aim and fire on the
 * right. They had been swapped on a device report, but that reading turned out
 * to be a bug in the ROM rather than the game's arrangement - and the swap had
 * a second victim that made it obvious: the fire buttons put their finger down
 * in the aim thumb's half, so with the halves crossed A, R1 and R2 all walked
 * instead of shooting.
 *
 * The pointer ids stay with their roles; only the screen halves are stated
 * correctly now.
 */
static VirtualStick g_move = { 0.25f, 0.18f, MOVE_POINTER_ID, false };
static VirtualStick g_aim  = { 0.75f, 0.20f, AIM_POINTER_ID,  false };

static void cursor_dismiss(void);

/*
 * The fire thumb can be held down by a button as well as by the stick.
 *
 * The game ships with AUTO-AIM on, so the right thumb is not really aiming -
 * it is saying "shoot". A button expresses that far better than a stick, and
 * the two share one finger: the button decides whether the finger is down, the
 * stick decides where it points. Holding A alone fires at the neutral position
 * and lets auto-aim pick the target; nudging the stick aims manually; doing
 * both aims manually while firing.
 *
 * One finger, not two, because the engine tracks thumbs by pointer id and a
 * second finger in the same half would read as a pinch.
 */
/* Any of these held keeps the fire thumb down. They are tracked separately so
 * releasing one while another is held does not stop the shooting. */
static void fire_changed(void);

static bool g_fire_button  = false;  /* A  */
static bool g_trigger_fire = false;  /* R2 */
static bool g_shoulder_fire = false; /* R1 */
static int16_t g_aim_x = 0, g_aim_y = 0;

/*
 * Which physical button fires.
 *
 * SDL names the face buttons by position, Xbox style: BUTTON_A is the bottom
 * one, BUTTON_B the one on the right. What the plastic says is a different
 * matter and varies by handheld - the R36S and most Anbernic units are
 * silkscreened Nintendo style, with A on the right, so the button a player
 * calls "A" arrives here as SDL_CONTROLLER_BUTTON_B.
 *
 * Fire belongs on the button the player reads as A, so the mapping has to
 * follow the silkscreen rather than SDL. Nintendo lettering is the default
 * because that is what these devices ship with; <PREFIX>_FACE_LAYOUT=xbox
 * switches to the other one for a handheld whose A really is at the bottom.
 */
/* Escape hatch for the face-key mapping above, in case a menu disagrees. */
static bool face_keys_are_legacy(void)
{
    static int legacy = -1;
    if (legacy < 0) {
        const char *env = port_getenv("FACE_KEYS");
        legacy = (env && strcmp(env, "legacy") == 0) ? 1 : 0;
    }
    return legacy == 1;
}

static void face_layout_init(void)
{
    const char *layout = port_getenv("FACE_LAYOUT");
    if (layout && (!strcasecmp(layout, "xbox") || !strcasecmp(layout, "x"))) {
        g_fire_pad_button   = SDL_CONTROLLER_BUTTON_A;
        g_cursor_pad_button = SDL_CONTROLLER_BUTTON_B;
    }
    trace("face layout: fire on SDL button %d (%s lettering)",
          g_fire_pad_button,
          g_fire_pad_button == SDL_CONTROLLER_BUTTON_B ? "Nintendo" : "Xbox");
}

static void update_stick(VirtualStick *st, int16_t sx, int16_t sy)
{
    if (input_is_joystick()) {
        bool  dead = (abs(sx) <= STICK_DEADZONE && abs(sy) <= STICK_DEADZONE);
        float fx   = dead ? 0.0f : sx / 32767.0f;
        float fy   = dead ? 0.0f : sy / 32767.0f;

        if (st == &g_move) {
            push_joystick(fx, fy);
        } else {
            /* Android puts a second stick on Z/RZ, so that is where the aiming
             * one goes. Auto-aim means the game may never read it, which is
             * exactly why it costs nothing to send: the event already carries
             * every axis, and a game that does read it now finds it. */
            g_axis[AMOTION_EVENT_AXIS_Z]  = fx;
            g_axis[AMOTION_EVENT_AXIS_RZ] = fy;
            push_joystick(g_axis[AMOTION_EVENT_AXIS_X], g_axis[AMOTION_EVENT_AXIS_Y]);
        }

        if (!dead)
            cursor_dismiss();
        return;
    }

    bool active = (abs(sx) > STICK_DEADZONE || abs(sy) > STICK_DEADZONE);

    /* The fire button holds the aim thumb down even at rest. */
    if (st == &g_aim && (g_fire_button || g_trigger_fire || g_shoulder_fire))
        active = true;

    /* Sticks mean "playing", and the cursor has no business being on screen
     * then: it is a touch target the game can hit. Retire it immediately
     * rather than waiting for the idle timer. */
    if (active)
        cursor_dismiss();

    float cx = g_width  * st->centre_x_frac;
    float cy = g_height * STICK_CENTRE_Y;
    float px = cx + (sx / 32767.0f) * (g_width  * st->span_x_frac);
    float py = cy + (sy / 32767.0f) * (g_height * STICK_SPAN_Y);

    if (active && !st->held) {
        push_motion(AMOTION_EVENT_ACTION_DOWN, px, py, st->pointer_id);
        st->held = true;
    } else if (active) {
        push_motion(AMOTION_EVENT_ACTION_MOVE, px, py, st->pointer_id);
    } else if (st->held) {
        push_motion(AMOTION_EVENT_ACTION_UP, px, py, st->pointer_id);
        st->held = false;
    }
}

/* ------------------------------------------------------------------ *
 * Menu cursor
 *
 * The menus are plain touch targets: there is no gamepad navigation in this
 * build, so a pad alone cannot get past the title screen no matter how the
 * buttons are mapped. What is needed is a pointer, which is what PortMaster's
 * own guidance calls a software cursor for KMS/DRM.
 *
 * It rides the d-pad rather than a stick: the sticks are the two virtual
 * thumbs above and must stay free during play, while the d-pad is unused by
 * this game. A press of A taps wherever the cursor is.
 * ------------------------------------------------------------------ */
#define CURSOR_POINTER_ID 2
#define CURSOR_SPEED_PPS  420.0f     /* pixels per second at full tilt */

/*
 * The cursor exists for the menus and must get out of the way during play.
 * It was staying on screen forever once moved, and A tapped wherever it sat -
 * so a press while playing poked the HUD and opened the pause menu. It now
 * fades out after a few idle seconds, and A only taps while it is showing.
 */
#define CURSOR_IDLE_MS 2500

static float g_cursor_x = -1.0f, g_cursor_y = -1.0f;
static Uint32 g_cursor_used_ms = 0;
static bool  g_cursor_down = false;
static int   g_dpad_x = 0, g_dpad_y = 0;
static Uint32 g_cursor_last_ms = 0;

extern "C" void android_cursor_position(float *x, float *y, int *visible)
{
    /* <PREFIX>_CURSOR_TEST parks the cursor on screen with no pad attached,
     * so the headless harness can verify that drawing it leaves the game's GL
     * state intact. Restoring that state wrongly would corrupt every frame
     * after the first, which is not something to discover on the device. */
    static int forced = -1;
    if (forced < 0)
        forced = port_getenv("CURSOR_TEST") ? 1 : 0;
    if (forced && g_cursor_x < 0.0f) {
        g_cursor_x = g_width  * 0.5f;
        g_cursor_y = g_height * 0.5f;
    }

    if (x) *x = g_cursor_x;
    if (y) *y = g_cursor_y;
    if (visible) *visible = (g_cursor_x >= 0.0f) ? 1 : 0;
}

static void cursor_tick(void)
{
    Uint32 now = SDL_GetTicks();
    if (!g_cursor_last_ms)
        g_cursor_last_ms = now;
    float dt = (now - g_cursor_last_ms) / 1000.0f;
    g_cursor_last_ms = now;

    if (!g_dpad_x && !g_dpad_y) {
        /* Idle: retire the cursor so it stops being a target during play.
         * Never while it is held down, or a drag would be cut in half. */
        if (g_cursor_x >= 0.0f && !g_cursor_down &&
            g_cursor_used_ms && (now - g_cursor_used_ms) > CURSOR_IDLE_MS) {
            g_cursor_x = g_cursor_y = -1.0f;
        }
        return;
    }

    g_cursor_used_ms = now;

    if (g_cursor_x < 0.0f) {          /* first use: start at the centre */
        g_cursor_x = g_width  * 0.5f;
        g_cursor_y = g_height * 0.5f;
    }

    g_cursor_x += g_dpad_x * CURSOR_SPEED_PPS * dt;
    g_cursor_y += g_dpad_y * CURSOR_SPEED_PPS * dt;

    if (g_cursor_x < 0) g_cursor_x = 0;
    if (g_cursor_y < 0) g_cursor_y = 0;
    if (g_cursor_x > g_width  - 1) g_cursor_x = g_width  - 1;
    if (g_cursor_y > g_height - 1) g_cursor_y = g_height - 1;

    /* Dragging while held, so sliders and swipes work too. */
    if (g_cursor_down)
        push_motion(AMOTION_EVENT_ACTION_MOVE, g_cursor_x, g_cursor_y, CURSOR_POINTER_ID);
}

static void cursor_dismiss(void)
{
    if (g_cursor_down) {
        push_motion(AMOTION_EVENT_ACTION_UP, g_cursor_x, g_cursor_y, CURSOR_POINTER_ID);
        g_cursor_down = false;
    }
    g_cursor_x = g_cursor_y = -1.0f;
}

static void cursor_tap(bool down)
{
    g_cursor_used_ms = SDL_GetTicks();
    if (g_cursor_x < 0.0f) {
        g_cursor_x = g_width  * 0.5f;
        g_cursor_y = g_height * 0.5f;
    }
    push_motion(down ? AMOTION_EVENT_ACTION_DOWN : AMOTION_EVENT_ACTION_UP,
                g_cursor_x, g_cursor_y, CURSOR_POINTER_ID);
    g_cursor_down = down;
}

/* ------------------------------------------------------------------ *
 * Controllers
 *
 * Opening them is what makes SDL emit CONTROLLERBUTTON/AXIS events at all.
 * Without this, everything below is unreachable code — which is exactly the
 * state this port was in until now.
 * ------------------------------------------------------------------ */
#define MAX_PADS 4
static SDL_GameController *g_pads[MAX_PADS];

extern "C" void android_platform_open_controllers(void)
{
    int opened = 0;
    for (int i = 0; i < SDL_NumJoysticks() && opened < MAX_PADS; i++) {
        if (!SDL_IsGameController(i))
            continue;
        SDL_GameController *c = SDL_GameControllerOpen(i);
        if (c) {
            g_pads[opened++] = c;
            SDL_Log("controller %d: %s", i, SDL_GameControllerName(c));
        }
    }
    SDL_Log("controllers opened: %d", opened);
}

static void pad_added(int index)
{
    for (int i = 0; i < MAX_PADS; i++) {
        if (!g_pads[i]) {
            g_pads[i] = SDL_GameControllerOpen(index);
            return;
        }
    }
}

static void pad_removed(SDL_JoystickID id)
{
    for (int i = 0; i < MAX_PADS; i++) {
        if (!g_pads[i])
            continue;
        SDL_Joystick *j = SDL_GameControllerGetJoystick(g_pads[i]);
        if (j && SDL_JoystickInstanceID(j) == id) {
            SDL_GameControllerClose(g_pads[i]);
            g_pads[i] = NULL;
            return;
        }
    }
}

/* Defined with the looper below; the synthetic injector must not fire before it. */
static bool android_platform_input_attached(void);
extern "C" long android_egl_frames(void);

/*
 * Synthetic input, for verifying the engine responds to events without any
 * hardware attached. <PREFIX>_SYNTH_INPUT=<ms> taps the screen centre at that
 * interval. This exists because the harness runs headless: without it there is
 * no way to tell "the engine ignores our events" from "nothing sent any".
 * It is a test hook, never active unless the variable is set.
 */
static void synth_input_tick(void)
{
    static long  interval = -1;
    static Uint32 last = 0;
    static bool  down = false;

    if (interval < 0) {
        const char *env = port_getenv("SYNTH_INPUT");
        interval = env ? atol(env) : 0;
        if (interval > 0)
            SDL_Log("synthetic input every %ld ms", interval);
    }
    if (interval == 0)
        return;

    /*
     * Nothing may be queued before the app attaches its input queue. Pushing
     * early makes ALooper_pollAll report input the app is not listening for
     * yet; native_app_glue then reads its own empty command pipe and blocks.
     * Measured: injecting from frame 0 froze the game after a single frame,
     * against 2032 with no injection at all.
     */
    if (!android_platform_input_attached())
        return;

    /*
     * Attachment alone is not enough: the engine attaches its queue before it
     * finishes loading, and injecting during the load froze it at 482 of 811
     * assets. Wait for the game to be drawing steadily first.
     */
    if (android_egl_frames() < 600)
        return;

    Uint32 now = SDL_GetTicks();
    if (now - last < (Uint32)interval)
        return;
    last = now;

    float cx = g_width * 0.5f, cy = g_height * 0.5f;
    if (!down) {
        push_motion(AMOTION_EVENT_ACTION_DOWN, cx, cy, 0);
        push_key(AKEYCODE_BUTTON_A, true);
        down = true;
    } else {
        push_motion(AMOTION_EVENT_ACTION_UP, cx, cy, 0);
        push_key(AKEYCODE_BUTTON_A, false);
        down = false;
    }
}

/*
 * A fire button changed. In joystick mode the game gets a gamepad key and does
 * the rest itself; in touch mode the aim thumb has to be pressed or lifted.
 * Keeping this in one place is what stops the three fire buttons from
 * disagreeing about whether the finger is down.
 */
static void fire_changed(void)
{
    bool firing = (g_fire_button || g_trigger_fire || g_shoulder_fire);

    if (input_is_joystick()) {
        static bool sent = false;
        if (firing != sent) {
            push_key(AKEYCODE_BUTTON_A, firing);
            sent = firing;
        }
        if (firing)
            cursor_dismiss();
        return;
    }

    update_stick(&g_aim, g_aim_x, g_aim_y);
}

// He-Man uses multitouch gestures. Coordinates are normalized from the documented Vita mappings.
struct Finger {bool active;float x,y;};
static Finger fingers[4]{};
static float menu_x=.5f,menu_y=.5f;static bool cursor_visible=true;
static bool input_trace(){static const bool on=port_getenv_bool("INPUT_TRACE",false);return on;}
static void finger(int id,bool active,float x,float y){
 if(id<0||id>=4)return;
 bool was=fingers[id].active;if(!was&&!active)return;
 if(was&&active && fingers[id].x==x&&fingers[id].y==y)return;
 fingers[id].x=x;fingers[id].y=y;if(active)fingers[id].active=true;
 auto ev=new_event(AINPUT_EVENT_TYPE_MOTION,AINPUT_SOURCE_TOUCHSCREEN);int idx=0;
 for(int i=0;i<4;i++)if(fingers[i].active){if(i==id)idx=ev->pointerCount;int j=ev->pointerCount++;ev->pointerId[j]=i;ev->x[j]=fingers[i].x*g_width;ev->y[j]=fingers[i].y*g_height;}
 if(!was&&active)ev->action=ev->pointerCount==1?AMOTION_EVENT_ACTION_DOWN:AMOTION_EVENT_ACTION_POINTER_DOWN|(idx<<8);
 else if(was&&!active)ev->action=ev->pointerCount==1?AMOTION_EVENT_ACTION_UP:AMOTION_EVENT_ACTION_POINTER_UP|(idx<<8);
 else ev->action=AMOTION_EVENT_ACTION_MOVE;
 fingers[id].active=active;android_platform_queue()->pending.push_back(ev);
 if(input_trace()&&was!=active)fprintf(stderr,"Touch %s id=%d x=%.3f y=%.3f\n",active?"down":"up",id,x,y);
}
// Calibrated user mapping names refer to the physical RGDS+ letters, not Xbox positions.
extern "C" void heman_volume_key(int);
static bool held[SDL_CONTROLLER_BUTTON_MAX]{};
static long menu_down_frame=-1;
static long down_frame[4]={-1,-1,-1,-1};static bool pending_up[4]{};
static bool menu_release=false,manual_mode=false;
static Uint32 combo_since=0;static bool combo_used=false;
static bool chance_request=false;static Uint32 chance_seen=0;
static bool chance_recent(){return chance_seen&&SDL_GetTicks()-chance_seen<450;}
static bool power_request=false;
static bool power_available=false;
// B is a physical jump request, independent of the touchscreen attack/dash pad.
// Keep the request until the original game asks for jump, with one result per tick.
static bool jump_available=false,jump_latched=false,jump_locked=true;
static unsigned jump_pending=0;
static Uint32 jump_requested_at=0;
static void jump_clear(){jump_pending=0;jump_latched=false;}
static void jump_press(){if(jump_pending<2)++jump_pending;jump_requested_at=SDL_GetTicks();}

static float lx=0,ly=0,rx=0,ry=0;
static int facing=1;
static bool trigger_l=false,trigger_r=false;
enum Action { NONE,ATTACK,JUMP,DASH_L,DASH_R,SWIPE_L,SWIPE_R };
static Action action=NONE,queued=NONE;
// Classic has visible buttons over the old A swipe's start point. Use only
// the original Classic swipe listener for physical A, leaving all other
// gameplay input and the Default layout exactly as in v0.1.5.
static void *(*game_ui_get)()=nullptr,*(*game_ui_pad)(void*)=nullptr;
static uintptr_t classic_pad_vtable=0,classic_touch_vtable=0;
static void (*classic_press)(void*,void*,const float*)=nullptr;
static void (*classic_drag)(void*,void*,const float*)=nullptr;
static void (*classic_release)(void*,void*,const float*)=nullptr;
static void (*classic_relative)(void*)=nullptr;
static void* classic_handler=nullptr;
static int classic_pending=0,classic_active=0,classic_stage=0;
static Uint32 classic_requested=0;
static float classic_end[2]{};
static void* classic_pad_handler(void* pad);
static void classic_cancel(){
 if(classic_active&&classic_handler&&classic_release&&game_ui_get&&game_ui_pad){
   auto ui=game_ui_get();
   if(ui&&classic_pad_handler(game_ui_pad(ui))==classic_handler)
     classic_release(classic_handler,nullptr,classic_end);
 }
 classic_pending=classic_active=classic_stage=0;classic_handler=nullptr;
}
static void classic_a_request(){
 float x=(held[SDL_CONTROLLER_BUTTON_DPAD_RIGHT]?1.f:0)-(held[SDL_CONTROLLER_BUTTON_DPAD_LEFT]?1.f:0);
 if(x==0)x=lx;
 classic_pending=x>.2f?1:x<-.2f?-1:facing<0?-1:1;
 classic_requested=SDL_GetTicks();
}
static void* classic_pad_handler(void* pad){
 if(!pad||!classic_pad_vtable||!classic_touch_vtable||!classic_press||!classic_drag||!classic_release||!classic_relative)return nullptr;
 // ARM guest C++ vtable address points past the two standard header words.
 if(*(uintptr_t*)pad!=classic_pad_vtable+8)return nullptr;
 auto listener=*(void**)((char*)pad+72);
 return listener&&*(uintptr_t*)listener==classic_touch_vtable+8?listener:nullptr;
}
static int action_stage=0,action_id=1;static long action_frame=-1,action_done_frame=-1;
static float sx,sy,ex,ey;
static Uint32 last_attack=0;
static void tap_button(int id,bool down,float x,float y){
 if(down){pending_up[id]=false;if(!fingers[id].active){finger(id,true,x,y);down_frame[id]=android_egl_frames();}}
 else if(fingers[id].active){pending_up[id]=true;}
}
static void menu_click(){if(!fingers[0].active&&action==NONE){finger(0,true,menu_x,menu_y);menu_down_frame=android_egl_frames();menu_release=true;}}
static void mode_change(){
 cursor_visible=!cursor_visible;
 for(int i=0;i<4;i++){finger(i,false,fingers[i].x,fingers[i].y);pending_up[i]=false;}
 menu_release=false;action=queued=NONE;action_stage=0;jump_clear();classic_cancel();fprintf(stderr,"Input mode: %s\n",cursor_visible?"menu cursor":"gameplay");
}
static void action_start(Action a,long frame){
 action=a;action_stage=0;action_frame=frame;action_id=(a==SWIPE_L||a==SWIPE_R)?0:1;
 if(a==ATTACK){sx=ex=.75f;sy=ey=.662f;last_attack=SDL_GetTicks();}
 else if(a==JUMP){sx=ex=.75f;sy=.80f;ey=.36f;}
 else if(a==DASH_L){sx=.94f;ex=.64f;sy=ey=.662f;}
 else if(a==DASH_R){sx=.64f;ex=.94f;sy=ey=.662f;}
 else {sx=a==SWIPE_L?.85f:.15f;ex=a==SWIPE_L?.15f:.85f;sy=ey=std::max(.20f,std::min(.80f,menu_y));}
 if(action_id==0&&fingers[0].active){finger(0,false,fingers[0].x,fingers[0].y);menu_release=false;}
 finger(action_id,true,sx,sy);
}
static void action_request(Action a){
 if(action==NONE&&android_egl_frames()>action_done_frame)action_start(a,android_egl_frames());
 else queued=a; // one pending action, never cancel a swipe half-way through
}
static void action_advance(long frame){
 if(action==NONE){if(queued!=NONE&&frame>action_done_frame){Action next=queued;queued=NONE;action_start(next,frame);}return;}
 if(frame<=action_frame)return;action_frame=frame;
 if(action==ATTACK||action_stage>=2){finger(action_id,false,ex,ey);action=NONE;action_done_frame=frame;return;}
 ++action_stage;float t=action_stage*.5f;finger(action_id,true,sx+(ex-sx)*t,sy+(ey-sy)*t);
}
static void chance_or_swipe(bool left){
 if(chance_recent()){chance_request=true;fprintf(stderr,"Chance swipe requested\n");}
 else if(cursor_visible)action_request(left?SWIPE_L:SWIPE_R);
 else action_request(left?DASH_L:DASH_R);
}
// Pixel-based cursor speed is independent of aspect ratio. Short D-pad taps
// make a precise 4px step even if DOWN and UP arrive in the same SDL poll.
// A hold accelerates gradually, with immediate stop and no inertial drift.
static Uint32 menu_clock=0,menu_held_ms=0;
static float menu_last_dx=0,menu_last_dy=0;
static void menu_delta(float dx,float dy){
 menu_x=std::max(0.f,std::min(1.f-0.5f/std::max(1,g_width),menu_x+dx/1024.f));
 menu_y=std::max(0.f,std::min(1.f-0.5f/std::max(1,g_height),menu_y+dy/768.f));
}
static void menu_cursor_step(Uint32 now){
 if(!menu_clock){menu_clock=now?now:1;return;}
 if((Sint32)(now-menu_clock)<0)return;
 Uint32 elapsed=std::min<Uint32>(120,now-menu_clock);menu_clock=now;
 if(!cursor_visible||menu_release||action!=NONE){
   menu_held_ms=0;menu_last_dx=menu_last_dy=0;return;
 }
 float x=(held[SDL_CONTROLLER_BUTTON_DPAD_RIGHT]?1.f:0)-(held[SDL_CONTROLLER_BUTTON_DPAD_LEFT]?1.f:0);
 float y=(held[SDL_CONTROLLER_BUTTON_DPAD_DOWN]?1.f:0)-(held[SDL_CONTROLLER_BUTTON_DPAD_UP]?1.f:0);
 bool digital=x||y;
 if(!digital){x=lx;y=ly;}
 float mag=std::sqrt(x*x+y*y);
 if(mag<.20f){menu_held_ms=0;menu_last_dx=menu_last_dy=0;return;}
 x/=mag;y/=mag;
 if(x*menu_last_dx+y*menu_last_dy<.85f)menu_held_ms=0;
 menu_last_dx=x;menu_last_dy=y;
 // Analytically integrate the ramp using midpoint time. At 12 FPS the
 // initial movement remains small, and a long hold crosses a menu quickly.
 float t=std::min(1.f,(menu_held_ms+elapsed*.5f)/400.f);
 float speed=digital?(82.f+418.f*t*t):35.f+465.f*std::pow(std::min(1.f,(mag-.20f)/.80f),2.f);
 menu_delta(x*speed*elapsed*.001f,y*speed*elapsed*.001f);
 menu_held_ms=std::min<Uint32>(1000,menu_held_ms+elapsed);
}
static void button(int b,bool down){
 if(b<0||b>=SDL_CONTROLLER_BUTTON_MAX||held[b]==down)return;held[b]=down;
 if(down&&input_trace())fprintf(stderr,"Input: %s (%s)\n",SDL_GameControllerGetStringForButton((SDL_GameControllerButton)b),cursor_visible?"menu":"gameplay");
 if(b==SDL_CONTROLLER_BUTTON_BACK||b==SDL_CONTROLLER_BUTTON_START){
    if(held[SDL_CONTROLLER_BUTTON_BACK]&&held[SDL_CONTROLLER_BUTTON_START]){combo_since=SDL_GetTicks();if(!combo_since)combo_since=1;combo_used=true;return;}
    if(!down&&combo_used){if(!held[SDL_CONTROLLER_BUTTON_BACK]&&!held[SDL_CONTROLLER_BUTTON_START]){combo_since=0;combo_used=false;}return;}
    if(!down&&b==SDL_CONTROLLER_BUTTON_BACK){mode_change();manual_mode=true;return;}
    if(!down&&b==SDL_CONTROLLER_BUTTON_START){if(chance_recent())chance_request=true;else if(cursor_visible)menu_click();else{tap_button(3,true,.047f,.083f);tap_button(3,false,.047f,.083f);}return;}
    return;
 }
 if(chance_recent()&&down&&(b==SDL_CONTROLLER_BUTTON_A||b==SDL_CONTROLLER_BUTTON_B||b==SDL_CONTROLLER_BUTTON_X||b==SDL_CONTROLLER_BUTTON_Y||b==SDL_CONTROLLER_BUTTON_LEFTSHOULDER||b==SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)){chance_request=true;fprintf(stderr,"Chance swipe requested\n");return;}
 if(cursor_visible){
    // D-pad clicks remain exact; no nudge is injected into the game.
    if(down&&!menu_release&&action==NONE){
      if(b==SDL_CONTROLLER_BUTTON_DPAD_LEFT)menu_delta(-4,0);
      if(b==SDL_CONTROLLER_BUTTON_DPAD_RIGHT)menu_delta(4,0);
      if(b==SDL_CONTROLLER_BUTTON_DPAD_UP)menu_delta(0,-4);
      if(b==SDL_CONTROLLER_BUTTON_DPAD_DOWN)menu_delta(0,4);
    }
    if(down&&(b==SDL_CONTROLLER_BUTTON_A||b==SDL_CONTROLLER_BUTTON_B||b==SDL_CONTROLLER_BUTTON_X||b==SDL_CONTROLLER_BUTTON_Y))menu_click();
    if(down&&b==SDL_CONTROLLER_BUTTON_LEFTSHOULDER)chance_or_swipe(true);
    if(down&&b==SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)chance_or_swipe(false);
    return;
 }
 if(!down)return;
 if(b==SDL_CONTROLLER_BUTTON_Y)action_request(ATTACK);
 if(b==SDL_CONTROLLER_BUTTON_B){if(jump_available)jump_press();else action_request(JUMP);}
 if(b==SDL_CONTROLLER_BUTTON_A){if(classic_handler)classic_a_request();else action_request(facing<0?DASH_L:DASH_R);}
 if(b==SDL_CONTROLLER_BUTTON_LEFTSHOULDER)action_request(DASH_L);
 if(b==SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)action_request(DASH_R);
 if(b==SDL_CONTROLLER_BUTTON_X){if(power_available)power_request=true;else {tap_button(3,true,.948f,.092f);tap_button(3,false,.948f,.092f);}}
}
extern "C" void android_input_cursor_position(float*x,float*y,int*v){if(x)*x=menu_x;if(y)*y=menu_y;if(v)*v=cursor_visible;}
void android_input_cursor_set(float x,float y){menu_x=x;menu_y=y;cursor_visible=true;}
void android_input_cursor_press(bool d){if(d)menu_click();}
bool android_input_inject_control(const char*n,bool d){auto b=SDL_GameControllerGetButtonFromString(n);if(b<0)return false;button(b,d);return true;}
bool android_input_inject_stick(const char*n,float x,float y){if(!strcmp(n,"left")){lx=x;ly=y;}else{rx=x;ry=y;}return true;}

// Owner's game v1.0.3: call existing game-over widget's exact swipe callbacks.
static uintptr_t chance_addr=0;static unsigned char chance_original[16],chance_patch[16];
static void (*chance_pressed)(void*,const float*)=nullptr;
static void (*chance_dragged)(void*,const float*)=nullptr;
static void (*chance_released)(void*,const float*)=nullptr;
static int chance_stage=0;static void* chance_object=nullptr;
static ABI_ATTR void chance_tick(void* self,float dt){
 auto aligned=(char*)(chance_addr&~(uintptr_t)1);
 memcpy(aligned,chance_original,sizeof chance_original);__builtin___clear_cache(aligned,aligned+sizeof chance_original);
 ((void (ABI_ATTR *)(void*,float))chance_addr)(self,dt);
 memcpy(aligned,chance_patch,sizeof chance_patch);__builtin___clear_cache(aligned,aligned+sizeof chance_patch);
 Uint32 now=SDL_GetTicks();if(!now)now=1;
 if(chance_object!=self||!chance_seen||now-chance_seen>450){chance_stage=0;chance_request=false;chance_object=self;fprintf(stderr,"Game-over chance screen: press A/B/X/Y or shoulder to swipe\n");}
 chance_seen=now;
 if(chance_request&&chance_stage==0){chance_request=false;chance_stage=1;}
 if(chance_stage){
   float p[2]={g_width*(chance_stage==1?.20f:chance_stage==2?.55f:.80f),g_height*.55f};
   if(chance_stage==1)chance_pressed(self,p);
   else if(chance_stage==2)chance_dragged(self,p);
   else {chance_dragged(self,p);chance_released(self,p);chance_stage=0;chance_request=false;fprintf(stderr,"Chance swipe delivered through original game callbacks\n");return;}
   ++chance_stage;
 }
}
// Run the version-checked original wait-state tick on a synthetic test instance.
// Stub its three callbacks only for this test: this verifies the hook, existing
// tick and dispatch order without manipulating a real game reward or save.
static int chance_test_count=0;static float chance_test_x[4]{};
static void chance_test_press(void*,const float*p){chance_test_x[chance_test_count++]=p[0];}
static void chance_test_drag(void*,const float*p){chance_test_x[chance_test_count++]=p[0];}
static void chance_test_release(void*,const float*p){chance_test_x[chance_test_count++]=p[0];}
extern "C" int heman_chance_selftest(){
 if(!chance_addr)return 10;
 alignas(16) unsigned char memory[6500]={};
 *(float*)(memory+4968)=1.f;
 auto saved_press=chance_pressed,saved_drag=chance_dragged,saved_release=chance_released;
 chance_pressed=chance_test_press;chance_dragged=chance_test_drag;chance_released=chance_test_release;
 auto f=(void (ABI_ATTR *)(void*,float))chance_addr;
 SDL_Delay(2);f(memory,.1f);chance_request=true;f(memory,.1f);f(memory,.1f);f(memory,.1f);
 chance_pressed=saved_press;chance_dragged=saved_drag;chance_released=saved_release;
 if(chance_test_count!=4||chance_test_x[0]>=chance_test_x[1]||chance_test_x[1]>=chance_test_x[2]||chance_test_x[2]!=chance_test_x[3]||*(float*)(memory+4956)<=0)return 11;
 fprintf(stderr,"CHANCE SELFTEST: original wait-state tick and hooked PRESS/MOVE/MOVE/RELEASE callbacks passed\n");return 0;
}
struct Share {void *px,*pn;};
static void *(*gs_get)(void),*(*gs_scoring)(void*),*(*cgo_get)(void),*(*pc_extract)(void*),*(*gdm_get)(void);
static int (*scoring_busy)(void*),(*pc_use)(void*,int);
static void (*cgo_player)(Share*,void*,int),(*gdm_script)(void*,int),(*pc_power)(void*),(*sp_release)(void*);
static void do_power(){
 if(!power_available)return;
 auto gs=gs_get();if(!gs)return;auto scoring=gs_scoring(gs);if(!scoring||scoring_busy(scoring))return;
 auto cgo=cgo_get();if(!cgo)return;Share player={};cgo_player(&player,cgo,0);
 if(player.px){auto pc=pc_extract(player.px);if(pc&&(uint8_t)pc_use(pc,1)){auto gdm=gdm_get();if(gdm)gdm_script(gdm,0);pc_power(pc);fprintf(stderr,"I Have The Power: normal charge used\n");}}
 if(player.pn)sp_release(player.pn);
}
static ABI_ATTR void (*game_data_tick)(void*,float)=nullptr;
static void *(*game_data_get)(void*,int)=nullptr;
static int (*game_input_locked)(void*)=nullptr;
static bool direct_game_installed=false,direct_move_seen=false;
static Uint32 last_game_tick=0;static bool auto_gameplay=false;
static bool was_locked=true;
static void movement_vector(float&x,float&y){
 x=(held[SDL_CONTROLLER_BUTTON_DPAD_RIGHT]?1.f:0)-(held[SDL_CONTROLLER_BUTTON_DPAD_LEFT]?1.f:0);
 y=(held[SDL_CONTROLLER_BUTTON_DPAD_DOWN]?1.f:0)-(held[SDL_CONTROLLER_BUTTON_DPAD_UP]?1.f:0);
 if(!x&&!y){x=lx;y=ly;}
 float m=std::sqrt(x*x+y*y);if(m<.20f){x=y=0;return;}
 if(m>1){x/=m;y/=m;}
}
// Both original gamepad classes query the same dedicated jump button.
// Default also accepts the natural up-swipe action (slot 4 action 3).
// Keep the normal touch behavior exactly; only OR in the physical B request.
static void *(*gs_input_manager)(void*)=nullptr,*(*manager_data)(void*)=nullptr;
static uintptr_t jump_default_addr=0,jump_visible_addr=0;
static unsigned char jump_default_original[12],jump_visible_original[12];
static so_module* jump_mod=nullptr;
static bool jump_physical(){
 if(jump_locked||cursor_visible||chance_recent()){jump_clear();return false;}
 if(jump_latched)return true;
 if(jump_pending&&SDL_GetTicks()-jump_requested_at>350)jump_pending=0;
 if(!jump_pending)return false;
 --jump_pending;jump_latched=true;
 fprintf(stderr,"B jump consumed by original gamepad query\n");return true;
}
static int jump_value(bool swipe){
 auto gs=gs_get();if(!gs)return 0;
 auto manager=gs_input_manager(gs);if(!manager)return 0;
 auto data=manager_data(manager);if(!data)return 0;
 auto button=(unsigned char*)game_data_get(data,2);
 auto gesture=(unsigned char*)game_data_get(data,4);
 bool natural=(button&&*(int*)(button+20)==1)||(swipe&&gesture&&*(int*)(gesture+28)==3);
 return jump_physical()||natural;
}
static int jump_default(void*){return jump_value(true);}
static int jump_visible(void*){return jump_value(false);}
static void jump_tick_begin(bool locked){
 jump_locked=locked;jump_latched=false;
 if(locked||cursor_visible)jump_clear();
}
static void classic_a_tick(void* data,bool enabled){
 if(!enabled||!classic_handler){classic_pending=classic_active=classic_stage=0;return;}
 if(classic_pending&&SDL_GetTicks()-classic_requested>600)classic_pending=0;
 auto in=(unsigned char*)game_data_get(data,4);if(!in)return;
 if(!classic_active){
   // Do not steal a natural touch or an existing shoulder swipe.
   if(!classic_pending||(action!=NONE&&action!=ATTACK)||*(int*)(in+20)!=0)return;
   classic_active=classic_pending;classic_pending=0;classic_stage=0;
 }
 float direction=classic_active<0?-1.f:1.f;
 // Logical swipe length, normalized by the original listener's 64-unit
 // divisor. Start in free space; no UI button hit-test is involved.
 float start[2]={direction>0?g_width*.57f:g_width*.87f,g_height*.50f};
 float end[2]={start[0]+direction*174.f,start[1]};
 if(classic_stage==0){
   classic_end[0]=start[0];classic_end[1]=start[1];
   classic_press(classic_handler,nullptr,start);
   classic_stage=1;
 }else if(classic_stage==1){
   classic_drag(classic_handler,nullptr,end);
   classic_relative(classic_handler);
   classic_drag(classic_handler,nullptr,end);
   classic_end[0]=end[0];classic_end[1]=end[1];classic_stage=2;
 }else{
   classic_release(classic_handler,nullptr,end);
   classic_active=classic_stage=0;
 }
}
static ABI_ATTR void heman_game_tick(void* manager,float dt){
 auto data=*(void**)((char*)manager+24);if(!data)return;
 last_game_tick=SDL_GetTicks();
 bool locked=game_input_locked(manager);
 if(locked!=was_locked){manual_mode=false;was_locked=locked;fprintf(stderr,"Gameplay input %s\n",locked?"locked":"unlocked");}
 if(!locked&&!auto_gameplay&&!manual_mode){if(cursor_visible)mode_change();auto_gameplay=true;}
 if(locked&&auto_gameplay&&!manual_mode){if(!cursor_visible)mode_change();auto_gameplay=false;}
 jump_tick_begin(locked);
 void* ui=(!locked&&!cursor_visible&&game_ui_get)?game_ui_get():nullptr;
 void* listener=ui&&game_ui_pad?classic_pad_handler(game_ui_pad(ui)):nullptr;
 if(listener!=classic_handler){
   classic_pending=classic_active=classic_stage=0;
   classic_handler=listener;
   if(listener)fprintf(stderr,"Classic A: native swipe listener active\n");
 }
 if(power_request){power_request=false;if(!locked&&!cursor_visible)do_power();}
 static float px=0,py=0;
 float x,y;movement_vector(x,y);if(x>.2f)facing=1;else if(x<-.2f)facing=-1;
 if(locked||cursor_visible){x=y=0;}
 if(!locked&&(x||y||direct_move_seen)){
    auto in=(unsigned char*)game_data_get(data,0);
    if(in){auto dir=(float*)in;auto pos=(float*)(in+8);auto state=(int*)(in+20);
       if(x||y){if(!direct_move_seen&&*state!=2){*state=1;pos[0]=g_width*.1875f;pos[1]=g_height*.699f;}dir[0]=x;dir[1]=y;px=x;py=y;direct_move_seen=true;}
       else{if(*state!=2)*state=4;dir[0]=px;dir[1]=py;direct_move_seen=false;}
    }
 }else if(locked)direct_move_seen=false;
 int before=classic_stage;
 classic_a_tick(data,!locked&&!cursor_visible&&!chance_recent());
 game_data_tick(data,dt);
 if(before==1&&classic_stage==2){
   auto sw=(unsigned char*)game_data_get(data,4);
   if(sw)fprintf(stderr,"Classic A swipe classified: %d\n",*(int*)(sw+28));
 }
}
// Reset the saved gamepad preference after the original profile initialization.
// No gamepad/input queries are modified for the remainder of the session.
static int (*get_gamepad)(void*)=nullptr;
static int (*test_get_balance)(void*)=nullptr;
static void (*set_gamepad)(void*,int)=nullptr;
static uintptr_t profile_init_addr=0;
static unsigned char profile_init_original[12];
static void startup_profile_init(void* self){
 auto aligned=(char*)(profile_init_addr&~1u);
 memcpy(aligned,profile_init_original,sizeof profile_init_original);
 __builtin___clear_cache(aligned,aligned+sizeof profile_init_original);
 ((void(*)(void*))profile_init_addr)(self);
 if(const char* expected=getenv("HEMAN_TEST_BALANCE")){
    if(!test_get_balance)_exit(95);
    int actual=test_get_balance(self);
    fprintf(stderr,"OFFLINE BALANCE SELFTEST: original profile getter returned %d (expected %s)\n",actual,expected);
    if(actual!=atoi(expected))_exit(96);
 }
 bool test=getenv("HEMAN_TEST_DEFAULT_CONTROLS")!=nullptr;
 if(test){set_gamepad(self,2);if(get_gamepad(self)!=2)_exit(91);}
 int saved=get_gamepad(self);
 if(saved==2)set_gamepad(self,1);
 int actual=get_gamepad(self);
 fprintf(stderr,"Startup controls: %s -> %s (once per launch)\n",saved==2?"Classic":"Default",actual==1?"Default":"Classic");
 if(test){
    if(actual!=1)_exit(92);
    set_gamepad(self,2);
    if(get_gamepad(self)!=2)_exit(93);
    set_gamepad(self,1);
    if(get_gamepad(self)!=1)_exit(94);
    fprintf(stderr,"CONTROL PREFERENCE SELFTEST: saved Classic -> Default, subsequent Classic and Default selections honored\n");
 }
}
static void install_startup_controls(so_module* m){
 auto addr=so_symbol(m,"_ZN15GameDataManager13singletonInitEv");
 auto getter=so_symbol(m,"_ZN15GameDataManager21getCurrentGamePadTypeEv");
 auto setter=so_symbol(m,"_ZN15GameDataManager21setCurrentGamePadTypeEN6GameUI11GamePadTypeE");
 const unsigned char head[]={0x2d,0xe9,0xf0,0x47,0x04,0x46,0x94,0xb0};
 const unsigned char gethead[]={0x10,0xb5,0x00,0x6b,0xfc,0xf7,0x8c,0xfc};
 const unsigned char sethead[]={0x10,0xb5,0x02,0x29,0x14,0xbf,0x00,0x21};
 if(addr&&setter&&getter&&!memcmp((void*)(addr&~1u),head,sizeof head)&&!memcmp((void*)(getter&~1u),gethead,sizeof gethead)&&!memcmp((void*)(setter&~1u),sethead,sizeof sethead)){
   get_gamepad=(decltype(get_gamepad))getter;
   test_get_balance=(decltype(test_get_balance))so_symbol(m,"_ZN15GameDataManager35getCurrentAmountOfPointsFromProfileEv");
   set_gamepad=(decltype(set_gamepad))setter;
   profile_init_addr=addr;
   memcpy(profile_init_original,(void*)(addr&~1u),sizeof profile_init_original);
   hook_address(m,addr,(uintptr_t)startup_profile_init);
   __builtin___clear_cache((char*)(addr&~1u),(char*)(addr&~1u)+12);
   fprintf(stderr,"Default startup preference installed; live settings remain selectable\n");
 }else fprintf(stderr,"Default startup preference unavailable on this game revision\n");
}
extern "C" void heman_install_game_input(so_module* m){
 install_startup_controls(m);
 auto tick=so_symbol(m,"_ZN16GameInputManager4tickEf");
 game_data_tick=(decltype(game_data_tick))so_symbol(m,"_ZN13GameInputData4tickEf");
 game_data_get=(decltype(game_data_get))so_symbol(m,"_ZN13GameInputData8getInputENS_5INPUTE");
 game_input_locked=(decltype(game_input_locked))so_symbol(m,"_ZN16GameInputManager13isInputLockedEv");
 if(tick&&game_data_tick&&game_data_get&&game_input_locked){hook_address(m,tick,(uintptr_t)heman_game_tick);__builtin___clear_cache((char*)(tick&~1u),(char*)(tick&~1u)+16);direct_game_installed=true;fprintf(stderr,"Direct gameplay movement hook installed\n");}
 #define SYM(v,n) v=(decltype(v))so_symbol(m,n)
 SYM(gs_get,"_ZN11GameSystems3getEv");SYM(gs_scoring,"_ZN11GameSystems14getGameScoringEv");SYM(scoring_busy,"_ZN11GameScoring10isIHTPBusyEv");
 SYM(cgo_get,"_ZN17CachedGameObjects3getEv");SYM(cgo_player,"_ZN17CachedGameObjects9getPlayerEi");SYM(pc_extract,"_ZN16CPlayerCharacter22extractPlayerComponentEPN4helo12GoGameObjectE");SYM(pc_use,"_ZN16CPlayerCharacter13useConsumableEN15GameDataManager14ConsumableTypeE");SYM(gdm_get,"_ZN9SingletonI15GameDataManagerE11getInstanceEv");SYM(gdm_script,"_ZN15GameDataManager15addedScriptIHTPEh");SYM(pc_power,"_ZN16CPlayerCharacter25changeToIHaveThePowerModeEv");SYM(sp_release,"_ZN5boost6detail15sp_counted_base7releaseEv");
 SYM(game_ui_get,"_ZN6GameUI3getEv");SYM(game_ui_pad,"_ZN6GameUI10getGamePadEv");
 classic_pad_vtable=so_symbol(m,"_ZTV14VisibleGamePad");
 classic_touch_vtable=so_symbol(m,"_ZTV20TouchPadHeManVisible");
 SYM(classic_press,"_ZN20TouchPadHeManVisible9onPressedEPN4helo6widget9WTouchPadEPKNS0_6Point2E");
 SYM(classic_drag,"_ZN20TouchPadHeManVisible9onDraggedEPN4helo6widget9WTouchPadEPKNS0_6Point2E");
 SYM(classic_release,"_ZN20TouchPadHeManVisible19onDraggingCompletedEPN4helo6widget9WTouchPadEPKNS0_6Point2E");
 SYM(classic_relative,"_ZN13TouchPadHeMan22updateRelativePositionEv");
 fprintf(stderr,"Classic A fix: %s\n",classic_pad_vtable&&classic_touch_vtable&&classic_press&&classic_drag&&classic_release&&classic_relative?"available":"unavailable; original mapping retained");
 SYM(gs_input_manager,"_ZN11GameSystems15getInputManagerEv");SYM(manager_data,"_ZN16GameInputManager16getGameInputDataEv");
 jump_default_addr=so_symbol(m,"_ZN14DefaultGamePad12getJumpValueEv");
 jump_visible_addr=so_symbol(m,"_ZN14VisibleGamePad12getJumpValueEv");
 const unsigned char default_head[]={0x70,0xb5,0x06,0xf0};
 const unsigned char visible_head[]={0x10,0xb5,0x06,0xf0};
 if(direct_game_installed&&gs_get&&gs_input_manager&&manager_data&&jump_default_addr&&jump_visible_addr
    &&!memcmp((void*)(jump_default_addr&~1u),default_head,4)&&!memcmp((void*)(jump_visible_addr&~1u),visible_head,4)){
   jump_mod=m;
   memcpy(jump_default_original,(void*)(jump_default_addr&~1u),12);
   memcpy(jump_visible_original,(void*)(jump_visible_addr&~1u),12);
   hook_address(m,jump_default_addr,(uintptr_t)jump_default);
   hook_address(m,jump_visible_addr,(uintptr_t)jump_visible);
   __builtin___clear_cache((char*)(jump_default_addr&~1u),(char*)(jump_default_addr&~1u)+12);
   __builtin___clear_cache((char*)(jump_visible_addr&~1u),(char*)(jump_visible_addr&~1u)+12);
   jump_available=true;
   fprintf(stderr,"Dedicated B jump binding installed for both original gamepad types\n");
 }else fprintf(stderr,"Dedicated jump binding unavailable; touchscreen fallback\n");
 power_available=gs_get&&gs_scoring&&scoring_busy&&cgo_get&&cgo_player&&pc_extract&&pc_use&&gdm_get&&gdm_script&&pc_power&&sp_release;
 fprintf(stderr,"Direct power binding: %s\n",power_available?"available":"HUD fallback");
 SYM(chance_pressed,"_ZN23GameOverTransition_Orko22OnPressed_SwipeControlEPKN4helo6Point2E");SYM(chance_dragged,"_ZN23GameOverTransition_Orko22OnDragged_SwipeControlEPKN4helo6Point2E");SYM(chance_released,"_ZN23GameOverTransition_Orko23OnReleased_SwipeControlEPKN4helo6Point2E");
 chance_addr=so_symbol(m,"_ZN23GameOverTransition_Orko22TickState_WaitForSwipeEf");
 const unsigned char known[]={0x00,0xf5,0xa2,0x53};
 if(chance_addr&&chance_pressed&&chance_dragged&&chance_released&&!memcmp((void*)(chance_addr&~(uintptr_t)1),known,sizeof known)){
   auto aligned=(char*)(chance_addr&~(uintptr_t)1);memcpy(chance_original,aligned,sizeof chance_original);
   hook_address(m,chance_addr,(uintptr_t)chance_tick);memcpy(chance_patch,aligned,sizeof chance_patch);__builtin___clear_cache(aligned,aligned+sizeof chance_patch);
   fprintf(stderr,"Game-over swipe bridge installed (verified original prologue)\n");
 }else{chance_addr=0;fprintf(stderr,"Game-over direct bridge unavailable; shoulder touchscreen swipes enabled\n");}
 #undef SYM

}

static unsigned char test_system[256],test_manager[64],test_data[440];
static void* test_get_system(){return test_system;}
static void test_restore(uintptr_t addr,const unsigned char* bytes){
 auto p=(char*)(addr&~1u);memcpy(p,bytes,12);__builtin___clear_cache(p,p+12);
}
extern "C" int heman_gesture_selftest(){
 if(!jump_available)return 20;
 auto getaddr=(uintptr_t)gs_get;
 unsigned char system_original[12];memcpy(system_original,(void*)(getaddr&~1u),12);
 *(void**)(test_system+204)=test_manager;*(void**)(test_manager+24)=test_data;test_data[432]=1;
 hook_address(jump_mod,getaddr,(uintptr_t)test_get_system);
 __builtin___clear_cache((char*)(getaddr&~1u),(char*)(getaddr&~1u)+12);
 auto def=(int(*)(void*))jump_default_addr,vis=(int(*)(void*))jump_visible_addr;
 auto b=(unsigned char*)game_data_get(test_data,2),g=(unsigned char*)game_data_get(test_data,4);
 // Compare the unchanged natural-input semantics of each real getter.
 int expected[4][2]={};
 test_restore(jump_default_addr,jump_default_original);test_restore(jump_visible_addr,jump_visible_original);
 for(int i=0;i<4;i++){*(int*)(b+20)=i&1?1:0;*(int*)(g+28)=i&2?3:0;expected[i][0]=def(nullptr);expected[i][1]=vis(nullptr);}
 hook_address(jump_mod,jump_default_addr,(uintptr_t)jump_default);hook_address(jump_mod,jump_visible_addr,(uintptr_t)jump_visible);
 __builtin___clear_cache((char*)(jump_default_addr&~1u),(char*)(jump_default_addr&~1u)+12);
 __builtin___clear_cache((char*)(jump_visible_addr&~1u),(char*)(jump_visible_addr&~1u)+12);
 cursor_visible=false;jump_tick_begin(false);
 for(int i=0;i<4;i++){*(int*)(b+20)=i&1?1:0;*(int*)(g+28)=i&2?3:0;if(def(nullptr)!=expected[i][0]||vis(nullptr)!=expected[i][1])return 21;}
 *(int*)(b+20)=0;*(int*)(g+28)=0;
 for(auto getter:{def,vis}){
  for(float dt:{1.f/60,1.f/20,1.f/12,1.f/8}){
   jump_clear();jump_tick_begin(false);
   button(SDL_CONTROLLER_BUTTON_B,true);button(SDL_CONTROLLER_BUTTON_B,false);
   if(jump_pending!=1||action!=NONE)return 22;
   game_data_tick(test_data,dt);jump_tick_begin(false);
   if(!getter(nullptr)||!getter(nullptr)||jump_pending)return 23;
   jump_tick_begin(false);game_data_tick(test_data,dt);if(getter(nullptr))return 24;
   // Second separate press (including one while another action is active).
   button(SDL_CONTROLLER_BUTTON_B,true);button(SDL_CONTROLLER_BUTTON_B,false);
   if(!getter(nullptr))return 25;
   jump_tick_begin(true);if(getter(nullptr))return 26;
  }
 }
 // Test the one new path using the original Classic listener and real
 // InputData classifier, not a manufactured swipe result.
 alignas(16) unsigned char pad[96]={},listener[40]={};
 *(uintptr_t*)pad=classic_pad_vtable+8;
 *(void**)(pad+72)=listener;*(uintptr_t*)listener=classic_touch_vtable+8;
 *(void**)(listener+12)=test_manager;
 test_manager[36]=1;
 if(classic_pad_handler(pad)!=listener)return 30;
 auto original_default_vtable=so_symbol(jump_mod,"_ZTV14DefaultGamePad");
 *(uintptr_t*)pad=original_default_vtable+8;
 if(classic_pad_handler(pad))return 31;
 *(uintptr_t*)pad=classic_pad_vtable+8;
 for(float dt:{1.f/60,1.f/20,1.f/12,1.f/8}){
   for(int dir:{-1,1}){
     memset(test_data,0,sizeof test_data);test_data[432]=1;
     auto move=(unsigned char*)game_data_get(test_data,0);
     auto attack=(unsigned char*)game_data_get(test_data,3);
     *(float*)move=1.f;*(int*)(move+20)=3;*(int*)(attack+20)=3;
     classic_handler=classic_pad_handler(pad);classic_active=classic_pending=classic_stage=0;
     cursor_visible=false;action=queued=NONE;facing=dir;
     button(SDL_CONTROLLER_BUTTON_A,true);button(SDL_CONTROLLER_BUTTON_A,false);
     if(classic_pending!=dir||action!=NONE)return 32;
     bool classified=false;
     for(int i=0;i<5;i++){
       classic_a_tick(test_data,true);
       game_data_tick(test_data,dt);
       int swipe=*(int*)(g+28);
       if(swipe==(dir<0?5:6))classified=true;
       if(*(float*)move!=1.f||*(int*)(move+20)!=3||*(int*)(attack+20)!=3)return 33;
     }
     if(!classified||classic_active||classic_pending){fprintf(stderr,"Classic A classifier failed dt=%.3f dir=%d\n",dt,dir);return 34;}
     fprintf(stderr,"Classic A original classifier passed dt=%.3f direction=%d\n",dt,dir);
   }
 }
 classic_handler=nullptr;
 fprintf(stderr,"CLASSIC A SELFTEST: both directions at four frame timings; original swipe listener/classifier, movement and attack preserved; Default excluded\n");
 test_restore(getaddr,system_original);
 fprintf(stderr,"JUMP SELFTEST: both real gamepad getter entry points, 8 timing cases, original touch truth table, release/repress, lock suppression passed\n");
 return 0;
}
extern "C" bool android_platform_pump(void){
 int winw=g_width,winh=g_height;SDL_GetWindowSize(g_window,&winw,&winh);if(winw<1)winw=g_width;if(winh<1)winh=g_height;
 SDL_Event e;while(SDL_PollEvent(&e)){
 menu_cursor_step(e.common.timestamp?e.common.timestamp:SDL_GetTicks());
 switch(e.type){
 case SDL_QUIT: android_app_request_exit("user requested");return false;
 case SDL_CONTROLLERDEVICEADDED:pad_added(e.cdevice.which);break;
 case SDL_CONTROLLERDEVICEREMOVED:pad_removed(e.cdevice.which);for(int i=0;i<4;i++)finger(i,false,fingers[i].x,fingers[i].y);memset(held,0,sizeof held);jump_clear();classic_cancel();lx=ly=rx=ry=0;break;
 case SDL_CONTROLLERBUTTONDOWN:case SDL_CONTROLLERBUTTONUP:button(e.cbutton.button,e.type==SDL_CONTROLLERBUTTONDOWN);break;
 case SDL_JOYHATMOTION: if(e.jhat.hat==0){
   button(SDL_CONTROLLER_BUTTON_DPAD_UP,e.jhat.value&SDL_HAT_UP);
   button(SDL_CONTROLLER_BUTTON_DPAD_DOWN,e.jhat.value&SDL_HAT_DOWN);
   button(SDL_CONTROLLER_BUTTON_DPAD_LEFT,e.jhat.value&SDL_HAT_LEFT);
   button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT,e.jhat.value&SDL_HAT_RIGHT);
 }break;
 case SDL_CONTROLLERAXISMOTION:{float v=e.caxis.value/32767.f;if(v>-.18f&&v<.18f)v=0;
 if(e.caxis.axis==SDL_CONTROLLER_AXIS_LEFTX)lx=v;else if(e.caxis.axis==SDL_CONTROLLER_AXIS_LEFTY)ly=v;
 else if(e.caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERLEFT){bool d=v>.5f;if(d&&!trigger_l)chance_or_swipe(true);trigger_l=d;}
 else if(e.caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERRIGHT){bool d=v>.5f;if(d&&!trigger_r)chance_or_swipe(false);trigger_r=d;}
 break;}
 case SDL_MOUSEBUTTONDOWN:case SDL_MOUSEBUTTONUP:if(e.button.which!=SDL_TOUCH_MOUSEID&&e.button.button==SDL_BUTTON_LEFT){
   float x=e.button.x/(float)winw,y=e.button.y/(float)winh;if(cursor_visible){menu_x=x;menu_y=y;menu_release=false;}
   finger(3,e.type==SDL_MOUSEBUTTONDOWN,x,y);}break;
 case SDL_MOUSEMOTION:if(e.motion.which!=SDL_TOUCH_MOUSEID&&fingers[3].active)finger(3,true,e.motion.x/(float)winw,e.motion.y/(float)winh);break;
 case SDL_FINGERDOWN:case SDL_FINGERMOTION:case SDL_FINGERUP:if(cursor_visible){menu_x=e.tfinger.x;menu_y=e.tfinger.y;menu_release=false;}finger(3,e.type!=SDL_FINGERUP,e.tfinger.x,e.tfinger.y);break;
 case SDL_KEYDOWN:case SDL_KEYUP:{if(e.key.repeat&&e.key.keysym.sym!=SDLK_VOLUMEUP&&e.key.keysym.sym!=SDLK_VOLUMEDOWN)break;bool d=e.type==SDL_KEYDOWN;switch(e.key.keysym.sym){
 case SDLK_VOLUMEUP:if(d)heman_volume_key(1);break;case SDLK_VOLUMEDOWN:if(d)heman_volume_key(-1);break;case SDLK_ESCAPE:if(d)android_app_request_exit("user requested");break;case SDLK_TAB:button(SDL_CONTROLLER_BUTTON_BACK,d);break;
 case SDLK_LEFT:button(SDL_CONTROLLER_BUTTON_DPAD_LEFT,d);break; case SDLK_RIGHT:button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT,d);break;
 case SDLK_UP:button(SDL_CONTROLLER_BUTTON_DPAD_UP,d);break; case SDLK_DOWN:button(SDL_CONTROLLER_BUTTON_DPAD_DOWN,d);break;
 case SDLK_z:button(SDL_CONTROLLER_BUTTON_B,d);break;case SDLK_x:button(SDL_CONTROLLER_BUTTON_Y,d);break;
 case SDLK_c:button(SDL_CONTROLLER_BUTTON_B,d);break;case SDLK_RETURN:button(SDL_CONTROLLER_BUTTON_START,d);break;default:break;}break;}
 }}
 float dx=(held[SDL_CONTROLLER_BUTTON_DPAD_RIGHT]?1.f:0)-(held[SDL_CONTROLLER_BUTTON_DPAD_LEFT]?1.f:0);
 float dy=(held[SDL_CONTROLLER_BUTTON_DPAD_DOWN]?1.f:0)-(held[SDL_CONTROLLER_BUTTON_DPAD_UP]?1.f:0);
 if(dx==0)dx=lx;if(dy==0)dy=ly;if(!cursor_visible&&dx>.20f)facing=1;else if(!cursor_visible&&dx<-.20f)facing=-1;
 if(cursor_visible){
  if(menu_release&&android_egl_frames()>=menu_down_frame+2){finger(0,false,fingers[0].x,fingers[0].y);menu_release=false;}
  if(dx||dy){rx=dx;ry=dy;}else{rx=ry=0;}
 }else if(!direct_game_installed||SDL_GetTicks()-last_game_tick>500){
  if((dx||dy)&&!fingers[0].active)finger(0,true,.1875f,.699f);
  finger(0,dx!=0||dy!=0,.1875f+dx*.115f,.699f+dy*.202f);
 }
 for(int i=2;i<4;i++){if(pending_up[i]&&android_egl_frames()>down_frame[i]){finger(i,false,fingers[i].x,fingers[i].y);pending_up[i]=false;}}
 if(auto_gameplay&&!manual_mode&&SDL_GetTicks()-last_game_tick>1200){auto_gameplay=false;if(!cursor_visible)mode_change();}
 if(combo_since&&held[SDL_CONTROLLER_BUTTON_BACK]&&held[SDL_CONTROLLER_BUTTON_START]&&SDL_GetTicks()-combo_since>=1500){android_app_request_exit("START+SELECT held");combo_since=0;}
 if(!cursor_visible&&held[SDL_CONTROLLER_BUTTON_Y]&&action==NONE&&queued==NONE&&SDL_GetTicks()-last_attack>=240)action_request(ATTACK);
 action_advance(android_egl_frames());
 menu_cursor_step(SDL_GetTicks());
 return !android_app_exit_requested();
}
extern "C" int heman_input_selftest(){
 auto q=android_platform_queue();
 for(int b:{SDL_CONTROLLER_BUTTON_A,SDL_CONTROLLER_BUTTON_B,SDL_CONTROLLER_BUTTON_X,SDL_CONTROLLER_BUTTON_Y,SDL_CONTROLLER_BUTTON_START}){
    button(b,true);button(b,false);
    if(q->pending.size()!=1)return 1;
    auto d=q->pending.front();q->pending.pop_front();
    bool ok=d->action==AMOTION_EVENT_ACTION_DOWN&&d->pointerCount==1&&d->pointerId[0]==0&&d->x[0]==g_width*.5f&&d->y[0]==g_height*.5f;free(d);
    finger(0,false,menu_x,menu_y);menu_release=false;
    if(q->pending.size()!=1)return 2;
    auto u=q->pending.front();q->pending.pop_front();ok=ok&&u->action==AMOTION_EVENT_ACTION_UP;free(u);
    if(!ok)return 3;
 }
 // Menu shoulders create genuine swipe; each action survives multiple render frames.
 mode_change();button(SDL_CONTROLLER_BUTTON_B,true);button(SDL_CONTROLLER_BUTTON_B,false);
 if(action!=JUMP||q->pending.size()!=1)return 4;
 action_request(DASH_R);action_advance(1);action_advance(2);action_advance(3);
 if(q->pending.size()!=4||action!=NONE||queued!=DASH_R)return 5;
 int expected[]={AMOTION_EVENT_ACTION_DOWN,AMOTION_EVENT_ACTION_MOVE,AMOTION_EVENT_ACTION_MOVE,AMOTION_EVENT_ACTION_UP};
 for(int e:expected){auto v=q->pending.front();q->pending.pop_front();bool ok=v->action==e;free(v);if(!ok)return 6;}
 action_advance(4);if(action!=DASH_R||q->pending.size()!=1)return 7;
 mode_change();while(!q->pending.empty()){free(q->pending.front());q->pending.pop_front();}
 action_start(SWIPE_R,10);action_advance(11);action_advance(12);action_advance(13);
 if(q->pending.size()!=4)return 8;
 for(int e:expected){auto v=q->pending.front();q->pending.pop_front();bool ok=v->action==e&&v->pointerId[0]==0;free(v);if(!ok)return 9;}
 // Verify restored v0.1.3 gameplay routing, including both facing directions.
 cursor_visible=false;action=queued=NONE;power_available=true;
 struct Mapping{int key,dir;Action expected;};
 for(auto m:{Mapping{SDL_CONTROLLER_BUTTON_A,-1,DASH_L},Mapping{SDL_CONTROLLER_BUTTON_A,1,DASH_R},
             Mapping{SDL_CONTROLLER_BUTTON_Y,1,ATTACK},Mapping{SDL_CONTROLLER_BUTTON_LEFTSHOULDER,1,DASH_L},
             Mapping{SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,-1,DASH_R}}){
  action=queued=NONE;action_done_frame=-1;facing=m.dir;
  button(m.key,true);button(m.key,false);
  if(action!=m.expected)return 30;
  finger(1,false,fingers[1].x,fingers[1].y);
  while(!q->pending.empty()){free(q->pending.front());q->pending.pop_front();}
 }
 action=queued=NONE;button(SDL_CONTROLLER_BUTTON_X,true);button(SDL_CONTROLLER_BUTTON_X,false);
 if(!power_request||action!=NONE)return 31;
 power_request=false;power_available=false;
 // Cursor tap, slow first held step, accelerated hold, stop and diagonal.
 cursor_visible=true;action=queued=NONE;menu_release=false;
 menu_x=menu_y=.5f;menu_clock=1000;menu_held_ms=0;menu_last_dx=menu_last_dy=0;
 button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT,true);button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT,false);
 if(fabsf((menu_x-.5f)*1024.f-4.f)>.01f)return 40;
 float start=menu_x;button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT,true);menu_cursor_step(1080);
 float first=(menu_x-start)*1024.f;if(first<4.f||first>16.f)return 41;
 for(int i=1;i<=6;i++)menu_cursor_step(1080+i*80);
 start=menu_x;menu_cursor_step(1640);
 float faster=(menu_x-start)*1024.f;if(faster<37.f||faster>41.f)return 42;
 button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT,false);start=menu_x;menu_cursor_step(1720);
 if(menu_x!=start)return 43;
 menu_x=menu_y=.5f;menu_held_ms=0;
 button(SDL_CONTROLLER_BUTTON_DPAD_UP,true);button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT,true);
 float a=menu_x,b=menu_y;menu_cursor_step(1800);
 if(fabsf((menu_x-a)*1024.f+(menu_y-b)*768.f)>.05f)return 44;
 button(SDL_CONTROLLER_BUTTON_DPAD_UP,false);button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT,false);
 fprintf(stderr,"CURSOR SELFTEST: accurate 4px taps, slow start, 500px/s accelerated hold, instant stop and equal diagonal physical-pixel speed passed\n");
 fprintf(stderr,"INPUT SELFTEST: menu, original touch fallback, queued swipe, restored A/Y/X/L1/R1 mapping passed\n");return 0;
}
/* ------------------------------------------------------------------ *
 * ALooper
 *
 * This has to be a real poll() loop, not a stub. The game is built on
 * native_app_glue, which creates a pipe and registers the read end via
 * ALooper_addFd to receive lifecycle commands. A looper that ignored fds
 * would leave the game blocked forever waiting for APP_CMD_INIT_WINDOW.
 * ------------------------------------------------------------------ */
#include <poll.h>

#define MAX_LOOPER_FDS  8

/*
 * The identifier ALooper_pollAll returns for input.
 *
 * It is not ours to choose: the app picks it in AInputQueue_attachLooper, and
 * native_app_glue uses 1 for its own command pipe. Returning a guessed 1 would
 * make the game read its command pipe with nothing in it and block forever, so
 * nothing is reported as input until the app has actually attached its queue
 * and told us which number it wants back.
 */
static int  g_input_ident    = -1;
static void *g_input_data    = NULL;
static bool g_input_attached = false;

static bool android_platform_input_attached(void) { return g_input_attached; }

struct LooperFd {
    int                  fd;
    int                  ident;
    int                  events;
    ALooper_callbackFunc callback;
    void                *data;
};

static ALooper  *g_looper = (ALooper *)0x10000001;  /* opaque, never dereferenced */
static LooperFd  g_fds[MAX_LOOPER_FDS];
static int       g_num_fds = 0;

extern "C" ALooper *ALooper_prepare(int opts)
{
    (void)opts;
    return g_looper;
}

extern "C" int ALooper_addFd(ALooper *looper, int fd, int ident, int events,
                             ALooper_callbackFunc callback, void *data)
{
    (void)looper;
    if (g_num_fds >= MAX_LOOPER_FDS)
        return -1;

    /* Re-registering an fd replaces the old entry, as the NDK does. */
    for (int i = 0; i < g_num_fds; i++) {
        if (g_fds[i].fd == fd) {
            g_fds[i] = { fd, ident, events, callback, data };
            return 1;
        }
    }

    g_fds[g_num_fds++] = { fd, ident, events, callback, data };
    return 1;
}

extern "C" void android_opensles_pump(void);

extern "C" int ALooper_pollAll(int timeoutMillis, int *outFd, int *outEvents, void **outData)
{
    /*
     * Liveness probe for the freeze at ~2032 frames: if the game stops
     * presenting but keeps calling in here, it is alive in its event loop and
     * the fault is downstream of input. If these stop too, it is blocked
     * somewhere else entirely.
     */
    {
        static long calls = 0;
        static bool probe = port_getenv("POLL_PROBE") != NULL;
        if (probe && (++calls % 500) == 0)
            trace("poll alive: %ld calls, %ld frames", calls, android_egl_frames());
    }

    if (!android_platform_pump())
        return ALOOPER_POLL_ERROR;      /* window closed: let the game unwind */

    /* The audio buffer queues are retired here, on the game's own thread, for
     * the reason spelled out above android_opensles_pump(). */
    android_opensles_pump();

    /* Input we synthesised takes priority and needs no fd. */
    if (g_input_attached && !android_platform_queue()->pending.empty()) {
        if (outFd)     *outFd = -1;
        if (outEvents) *outEvents = ALOOPER_EVENT_INPUT;
        if (outData)   *outData = g_input_data;
        return g_input_ident;
    }

    if (g_num_fds > 0) {
        struct pollfd pfds[MAX_LOOPER_FDS];
        for (int i = 0; i < g_num_fds; i++) {
            pfds[i].fd = g_fds[i].fd;
            pfds[i].events = 0;
            if (g_fds[i].events & ALOOPER_EVENT_INPUT)  pfds[i].events |= POLLIN;
            if (g_fds[i].events & ALOOPER_EVENT_OUTPUT) pfds[i].events |= POLLOUT;
            pfds[i].revents = 0;
        }

        /*
         * Cap the wait at 1 ms even when the game asks to block forever: it
         * renders from this same loop, and SDL events must keep being pumped.
         */
        int wait = (timeoutMillis < 0 || timeoutMillis > 1) ? 1 : timeoutMillis;

        if (poll(pfds, g_num_fds, wait) > 0) {
            for (int i = 0; i < g_num_fds; i++) {
                if (!pfds[i].revents)
                    continue;

                int ev = 0;
                if (pfds[i].revents & POLLIN)  ev |= ALOOPER_EVENT_INPUT;
                if (pfds[i].revents & POLLOUT) ev |= ALOOPER_EVENT_OUTPUT;
                if (pfds[i].revents & POLLERR) ev |= ALOOPER_EVENT_ERROR;
                if (pfds[i].revents & POLLHUP) ev |= ALOOPER_EVENT_HANGUP;

                if (g_fds[i].callback) {
                    /* Callback-style registration: run it and keep polling. */
                    if (g_fds[i].callback(g_fds[i].fd, ev, g_fds[i].data) == 0) {
                        g_fds[i] = g_fds[--g_num_fds];
                    }
                    return ALOOPER_POLL_CALLBACK;
                }

                if (outFd)     *outFd = g_fds[i].fd;
                if (outEvents) *outEvents = ev;
                if (outData)   *outData = g_fds[i].data;
                return g_fds[i].ident;
            }
        }
    } else if (timeoutMillis != 0) {
        SDL_Delay(1);
    }

    return ALOOPER_POLL_TIMEOUT;
}

/* ------------------------------------------------------------------ *
 * AInputQueue
 * ------------------------------------------------------------------ */
extern "C" int32_t AInputQueue_getEvent(AInputQueue *queue, AInputEvent **outEvent)
{
    AInputQueue *q = queue ? queue : android_platform_queue();
    if (q->pending.empty())
        return -1;

    *outEvent = q->pending.front();
    q->pending.pop_front();
    return 0;
}

extern "C" int32_t AInputQueue_preDispatchEvent(AInputQueue *queue, AInputEvent *event)
{
    /* 0 == "not pre-dispatched, deliver it to the app". */
    (void)queue; (void)event;
    return 0;
}

extern "C" void AInputQueue_finishEvent(AInputQueue *queue, AInputEvent *event, int handled)
{
    (void)queue; (void)handled;
    free(event);
}

extern "C" void AInputQueue_attachLooper(AInputQueue *queue, ALooper *looper, int ident,
                                         ALooper_callbackFunc callback, void *data)
{
    /*
     * There is no fd behind this queue - the events are synthesised from SDL -
     * but two things the app passes here are load-bearing and both must come
     * back out of ALooper_pollAll: the identifier, and the data pointer.
     *
     * The data pointer is the app's own poll source. native_app_glue runs
     *
     *     while ((ident = ALooper_pollAll(..., (void**)&source)) >= 0)
     *         if (source != NULL) source->process(app, source);
     *
     * so handing back NULL means the event is never processed, the queue is
     * never drained, pollAll keeps returning a valid ident, and the game spins
     * in that loop without ever reaching its draw. Measured: the game froze on
     * the first synthetic event regardless of when it was sent - after 1 frame
     * when injecting from the start, after 600 when injecting from frame 600.
     */
    (void)queue; (void)looper; (void)callback;
    g_input_ident    = ident;
    g_input_data     = data;
    g_input_attached = true;
}

extern "C" void AInputQueue_detachLooper(AInputQueue *queue)
{
    (void)queue;
    g_input_attached = false;
}

/* ------------------------------------------------------------------ *
 * Event accessors
 * ------------------------------------------------------------------ */
extern "C" int32_t AInputEvent_getType(const AInputEvent *e)     { return e ? e->type : 0; }
extern "C" int32_t AInputEvent_getSource(const AInputEvent *e)   { return e ? e->source : 0; }
extern "C" int32_t AInputEvent_getDeviceId(const AInputEvent *e) { return e ? e->deviceId : 0; }

extern "C" int32_t AKeyEvent_getAction(const AInputEvent *e)     { return e ? e->action : 0; }
extern "C" int32_t AKeyEvent_getFlags(const AInputEvent *e)      { return e ? e->flags : 0; }
extern "C" int32_t AKeyEvent_getKeyCode(const AInputEvent *e)    { return e ? e->keyCode : 0; }
extern "C" int32_t AKeyEvent_getMetaState(const AInputEvent *e)  { return e ? e->metaState : 0; }

extern "C" int32_t AMotionEvent_getAction(const AInputEvent *e)    { return e ? e->action : 0; }
extern "C" int32_t AMotionEvent_getFlags(const AInputEvent *e)     { return e ? e->flags : 0; }
extern "C" int32_t AMotionEvent_getMetaState(const AInputEvent *e) { return e ? e->metaState : 0; }

extern "C" size_t AMotionEvent_getPointerCount(const AInputEvent *e)
{
    return e ? e->pointerCount : 0;
}

extern "C" int32_t AMotionEvent_getPointerId(const AInputEvent *e, size_t idx)
{
    return (e && idx < e->pointerCount) ? e->pointerId[idx] : 0;
}

extern "C" float AMotionEvent_getX(const AInputEvent *e, size_t idx)
{
    return (e && idx < e->pointerCount) ? e->x[idx] : 0.0f;
}

extern "C" float AMotionEvent_getY(const AInputEvent *e, size_t idx)
{
    return (e && idx < e->pointerCount) ? e->y[idx] : 0.0f;
}

/*
 * The accessor whose absence killed the process.
 *
 * It is not in the game's PLT, so reading the import table says the game never
 * calls it - the conclusion this port shipped with, and it was wrong. The name
 * is in the binary as a string, and so is dlsym: getAxisValue arrived in API 9
 * and getHistoricalAxisValue in API 13, later than the minimum this 2013 build
 * targets, so the engine looks them up at runtime and caches the pointers in a
 * table. That is the ordinary NDK pattern for an API that might be missing.
 *
 * Our dlsym answers out of the same symbol tables the loader links against, so
 * a name absent from them silently returns NULL - and the game does not check.
 * The first time a stick moved:
 *
 *     34324: cmp  r8, r3        ; is this event AINPUT_SOURCE_JOYSTICK?
 *     34330: ldr  r3, [r6, #4]  ; the cached getAxisValue pointer
 *     3433c: blx  r3            ; NULL. pc = 0, SIGSEGV.
 *
 * Registering these two in symtable_android is the whole fix: dlsym finds
 * them, the table holds real pointers, and the call lands somewhere.
 *
 * X and Y defer to the pointer-indexed arrays so that a touch event - where
 * each finger has its own coordinates - keeps answering per pointer. Every
 * other axis belongs to the device as a whole, so the pointer index only has
 * to be in range.
 */
extern "C" float AMotionEvent_getAxisValue(const AInputEvent *e, int32_t axis, size_t idx)
{
    /* <PREFIX>_INPUTTRACE=1 records which axes the game actually asks for. An
     * axis this port does not fill answers a resting 0, which is safe but is
     * also indistinguishable from "the stick is centred" - so when input
     * behaves oddly, this says whether the question was even understood. */
    if (port_getenv("INPUTTRACE"))
        trace("getAxisValue(axis=%d, idx=%u) source=%d",
              axis, (unsigned)idx, e ? e->source : -1);

    if (!e)
        return 0.0f;
    if (axis == AMOTION_EVENT_AXIS_X)
        return AMotionEvent_getX(e, idx);
    if (axis == AMOTION_EVENT_AXIS_Y)
        return AMotionEvent_getY(e, idx);
    if (axis < 0 || axis >= AMOTION_EVENT_MAX_AXIS || idx >= e->pointerCount)
        return 0.0f;
    return e->axis[axis];
}

/* No historical samples are batched, so the history is always empty and the
 * "historical" accessors just return the current position. */
extern "C" size_t AMotionEvent_getHistorySize(const AInputEvent *e)
{
    (void)e;
    return 0;
}

extern "C" float AMotionEvent_getHistoricalX(const AInputEvent *e, size_t idx, size_t pos)
{
    (void)pos;
    return AMotionEvent_getX(e, idx);
}

extern "C" float AMotionEvent_getHistoricalY(const AInputEvent *e, size_t idx, size_t pos)
{
    (void)pos;
    return AMotionEvent_getY(e, idx);
}

extern "C" float AMotionEvent_getHistoricalAxisValue(const AInputEvent *e, int32_t axis,
                                                     size_t idx, size_t pos)
{
    (void)pos;
    return AMotionEvent_getAxisValue(e, axis, idx);
}

/* ------------------------------------------------------------------ *
 * native_activity.h — the one call the game makes on itself.
 * ------------------------------------------------------------------ */
/* The game calls this to end the activity (quit from its own menu, or a fatal
 * error inside the engine). Android tears the process down afterwards; here the
 * request is recorded and the frame loop consumes it, so shutdown stays on our
 * thread - see app_exit.h. Routing it there rather than to a flag of our own is
 * what gives this path the SDL_QUIT wakeup and the trace line: the flag it used
 * to raise had no reader at all, so a game that left through NativeActivity
 * instead of MainActivity.finish() froze exactly as if nothing had happened. */
extern "C" void ANativeActivity_finish(ANativeActivity *activity)
{
    (void)activity;
    android_app_request_exit("ANativeActivity_finish()");
}

/* The same question under the platform layer's own name. */
extern "C" bool android_platform_finished(void)
{
    return android_app_exit_requested();
}

extern "C" int64_t AKeyEvent_getEventTime(const AInputEvent*){return (int64_t)SDL_GetTicks64()*1000000;}
extern "C" int32_t AKeyEvent_getRepeatCount(const AInputEvent*){return 0;}
extern "C" float AMotionEvent_getRawX(const AInputEvent*e,size_t i){return AMotionEvent_getX(e,i);}
extern "C" float AMotionEvent_getRawY(const AInputEvent*e,size_t i){return AMotionEvent_getY(e,i);}
