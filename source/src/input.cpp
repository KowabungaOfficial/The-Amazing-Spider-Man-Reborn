// Controller and keyboard/mouse handling.
//  * The game loads xinput1_3.dll itself and asks GetProcAddress for XInputGetState/SetState.
//    We hand it wrappers that add PlayStation / Switch / generic pads (SDL2), stick tuning,
//    the menu button combo, and block game input while the menu is open.
//  * Keyboard and mouse come through DirectInput 8; those devices are muted while the menu is open.
#include "common.h"
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <map>
#include <math.h>
#include <ctype.h>

volatile bool g_menuOpen = false;
static DWORD s_menuClosedAt = 0;   // keys used to close the menu must not reach the game
int g_mouseDX = 0, g_mouseDY = 0, g_mouseButtons = 0;
volatile DWORD g_lastMouseMove = 0, g_lastPadKey = 0;
volatile LONG g_gameWheel = 0;

typedef DWORD (WINAPI* XInputGetState_t)(DWORD, XINPUT_STATE*);
typedef DWORD (WINAPI* XInputSetState_t)(DWORD, XINPUT_VIBRATION*);
typedef DWORD (WINAPI* XInputGetCapabilities_t)(DWORD, DWORD, XINPUT_CAPABILITIES*);
typedef DWORD (WINAPI* XInputGetKeystroke_t)(DWORD, DWORD, PXINPUT_KEYSTROKE);
static XInputGetKeystroke_t r_GetKeystroke;
static XInputGetState_t        r_GetState;
static XInputSetState_t        r_SetState;
static XInputGetCapabilities_t r_GetCaps;

static const char* StrStrIA_(const char* h, const char* n) {
    for (; *h; ++h) {
        const char *a = h, *b = n;
        while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) { ++a; ++b; }
        if (!*b) return h;
    }
    return nullptr;
}

static CRITICAL_SECTION s_lock;
static bool s_lockInit = false;
static void Lock()   { if (!s_lockInit) { InitializeCriticalSection(&s_lock); s_lockInit = true; } EnterCriticalSection(&s_lock); }
static void Unlock() { LeaveCriticalSection(&s_lock); }

static void LoadOwnXInput() {
    if (r_GetState) return;
    const wchar_t* names[] = {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"};
    for (auto n : names) {
        HMODULE m = LoadLibraryW(n);
        if (!m) continue;
        r_GetState = (XInputGetState_t)GetProcAddress(m, "XInputGetState");
        r_SetState = (XInputSetState_t)GetProcAddress(m, "XInputSetState");
        r_GetCaps  = (XInputGetCapabilities_t)GetProcAddress(m, "XInputGetCapabilities");
        if (r_GetState) return;
    }
}

// ------------------------------------------------------------------ SDL pads (non-Xbox controllers)
static bool s_sdlInit = false, s_sdlFailed = false;
static SDL_GameController* s_pad = nullptr;
static std::string s_padName;
static DWORD s_lastSdlUpdate = 0;

// A joystick SDL has no layout for (not in its own list nor in ASMReborn\gamecontrollerdb.txt) gets the usual
// DirectInput pad layout, so it still works: 4 face buttons (button 2 bottom, 3 right, 1 left, 4 top), shoulders 5
// and 6, triggers 7 and 8 (or axes), Back 9, Start 10, stick clicks 11 and 12, the hat as the d-pad.
// Wheels, flight sticks and other devices with too few buttons or axes are left alone.
static void SdlGenericMapping(int i) {
    if (SDL_IsGameController(i)) return;
    SDL_JoystickType t = SDL_JoystickGetDeviceType(i);
    if (t != SDL_JOYSTICK_TYPE_GAMECONTROLLER && t != SDL_JOYSTICK_TYPE_UNKNOWN) return;
    SDL_Joystick* j = SDL_JoystickOpen(i);
    if (!j) return;
    int nb = SDL_JoystickNumButtons(j), na = SDL_JoystickNumAxes(j), nh = SDL_JoystickNumHats(j);
    char guid[64]; SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(j), guid, sizeof(guid));
    std::string name = SDL_JoystickName(j) ? SDL_JoystickName(j) : "Controller";
    SDL_JoystickClose(j);
    for (auto& c : name) if (c == ',') c = ' ';
    if (nb < 8 || na < 2) { Log("Joystick without a layout left alone: %s (%d buttons, %d axes)", name.c_str(), nb, na); return; }
    std::string m = std::string(guid) + "," + name + ",a:b1,b:b2,x:b0,y:b3,leftshoulder:b4,rightshoulder:b5,back:b8,start:b9,";
    m += nb >= 12 ? "leftstick:b10,rightstick:b11," : "";
    m += "leftx:a0,lefty:a1,";
    if (na >= 4) m += "rightx:a2,righty:a3,";
    if (na >= 6) m += "lefttrigger:a4,righttrigger:a5,"; else m += "lefttrigger:b6,righttrigger:b7,";
    if (nh >= 1) m += "dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8,";
    m += "platform:Windows,";
    int r = SDL_GameControllerAddMapping(m.c_str());
    Log("Joystick without a layout given the usual pad layout: %s (%d buttons, %d axes, %d hats)%s", name.c_str(), nb, na, nh, r < 0 ? " - failed" : "");
}
static void SdlOpenFirst() {
    if (s_pad) return;
    for (int i = 0; i < SDL_NumJoysticks(); ++i) SdlGenericMapping(i);
    for (int i = 0; i < SDL_NumJoysticks(); ++i) {
        if (!SDL_IsGameController(i)) continue;
        SDL_GameControllerType t = SDL_GameControllerTypeForIndex(i);
        if (t == SDL_CONTROLLER_TYPE_XBOX360 || t == SDL_CONTROLLER_TYPE_XBOXONE) continue; // XInput handles those
        s_pad = SDL_GameControllerOpen(i);
        if (s_pad) {
            const char* n = SDL_GameControllerName(s_pad);
            s_padName = n ? n : "Controller";
            Log("Controller connected through SDL: %s", s_padName.c_str());
            return;
        }
    }
    // an Xbox-style pad that XInput does not see (some third-party pads and adapters): through SDL as well
    LoadOwnXInput();
    XINPUT_STATE xs;
    for (DWORD u = 0; u < 4 && r_GetState; ++u) if (r_GetState(u, &xs) == ERROR_SUCCESS) return;
    for (int i = 0; i < SDL_NumJoysticks(); ++i) {
        if (!SDL_IsGameController(i)) continue;
        s_pad = SDL_GameControllerOpen(i);
        if (s_pad) {
            const char* n = SDL_GameControllerName(s_pad);
            s_padName = n ? n : "Controller";
            Log("Xbox-style controller connected through SDL (XInput sees none): %s", s_padName.c_str());
            return;
        }
    }
}

static void SdlUpdate() {
    if (!g_cfg.padExtra || s_sdlFailed) return;
    DWORD now = GetTickCount();
    if (!s_sdlInit) {
        SDL_SetMainReady();
        SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_XBOX, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_THREAD, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4_RUMBLE, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_RUMBLE, "1");
        SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
        Log("Starting SDL for non-Xbox controllers");
        if (SDL_Init(SDL_INIT_GAMECONTROLLER) != 0) {
            Log("SDL init failed: %s", SDL_GetError());
            s_sdlFailed = true;
            return;
        }
        s_sdlInit = true;
        // the community list of controller layouts (SDL_GameControllerDB) shipped with the mod, for pads SDL
        // does not know itself (many DirectInput pads, 8BitDo and other adapters)
        std::wstring db = g_modDir + L"gamecontrollerdb.txt";
        char dbu[MAX_PATH * 3];
        if (GetFileAttributesW(db.c_str()) != INVALID_FILE_ATTRIBUTES &&
            WideCharToMultiByte(CP_UTF8, 0, db.c_str(), -1, dbu, sizeof(dbu), nullptr, nullptr) > 0) {
            int n = SDL_GameControllerAddMappingsFromFile(dbu);
            Log("Controller layouts: %d added from gamecontrollerdb.txt", n);
        }
        Log("SDL ready, %d controller(s) seen", SDL_NumJoysticks());
        SdlOpenFirst();
    }
    if (now - s_lastSdlUpdate < 2) return;
    s_lastSdlUpdate = now;
    SDL_Event e;
    SDL_PumpEvents();
    bool rescan = false;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_CONTROLLERDEVICEADDED || e.type == SDL_JOYDEVICEADDED) rescan = true;
        if (e.type == SDL_CONTROLLERDEVICEREMOVED && s_pad &&
            e.cdevice.which == SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(s_pad))) {
            Log("Controller disconnected: %s", s_padName.c_str());
            SDL_GameControllerClose(s_pad); s_pad = nullptr; s_padName.clear(); rescan = true;
        }
    }
    if (rescan) SdlOpenFirst();
    SDL_GameControllerUpdate();
}

static bool SdlState(XINPUT_STATE& st) {
    if (!s_pad || !SDL_GameControllerGetAttached(s_pad)) return false;
    static const struct { SDL_GameControllerButton b; WORD x; } map[] = {
        {SDL_CONTROLLER_BUTTON_A, XINPUT_GAMEPAD_A}, {SDL_CONTROLLER_BUTTON_B, XINPUT_GAMEPAD_B},
        {SDL_CONTROLLER_BUTTON_X, XINPUT_GAMEPAD_X}, {SDL_CONTROLLER_BUTTON_Y, XINPUT_GAMEPAD_Y},
        {SDL_CONTROLLER_BUTTON_BACK, XINPUT_GAMEPAD_BACK}, {SDL_CONTROLLER_BUTTON_START, XINPUT_GAMEPAD_START},
        {SDL_CONTROLLER_BUTTON_LEFTSTICK, XINPUT_GAMEPAD_LEFT_THUMB}, {SDL_CONTROLLER_BUTTON_RIGHTSTICK, XINPUT_GAMEPAD_RIGHT_THUMB},
        {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER}, {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER},
        {SDL_CONTROLLER_BUTTON_DPAD_UP, XINPUT_GAMEPAD_DPAD_UP}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_DOWN},
        {SDL_CONTROLLER_BUTTON_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_LEFT}, {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_RIGHT},
        {SDL_CONTROLLER_BUTTON_TOUCHPAD, XINPUT_GAMEPAD_BACK},  // DualShock 4 / DualSense touchpad click = Back
        {SDL_CONTROLLER_BUTTON_MISC1, XINPUT_GAMEPAD_BACK},
    };
    WORD b = 0;
    for (auto& m : map) if (SDL_GameControllerGetButton(s_pad, m.b)) b |= m.x;
    auto ax = [](Sint16 v) { return (SHORT)v; };
    auto ay = [](Sint16 v) { int r = -(int)v - 1; return (SHORT)(r < -32768 ? -32768 : r > 32767 ? 32767 : r); };
    st.Gamepad.wButtons = b;
    st.Gamepad.sThumbLX = ax(SDL_GameControllerGetAxis(s_pad, SDL_CONTROLLER_AXIS_LEFTX));
    st.Gamepad.sThumbLY = ay(SDL_GameControllerGetAxis(s_pad, SDL_CONTROLLER_AXIS_LEFTY));
    st.Gamepad.sThumbRX = ax(SDL_GameControllerGetAxis(s_pad, SDL_CONTROLLER_AXIS_RIGHTX));
    st.Gamepad.sThumbRY = ay(SDL_GameControllerGetAxis(s_pad, SDL_CONTROLLER_AXIS_RIGHTY));
    st.Gamepad.bLeftTrigger  = (BYTE)(SDL_GameControllerGetAxis(s_pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) >> 7);
    st.Gamepad.bRightTrigger = (BYTE)(SDL_GameControllerGetAxis(s_pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) >> 7);
    return true;
}

// Raw state of player one's pad: a real XInput controller first, otherwise an SDL pad.
static bool s_slot0FromSdl = false;
static bool s_slot0Synth = false;      // slot 1 is a pad the mod provides (SDL or the debug pad), not XInput's own
// SDL is only ever used on the render thread (InputFrame); the game's input thread reads this copy.
static XINPUT_STATE s_sdlCache = {};
static bool  s_sdlCacheOk = false;
static bool  s_rumblePending = false;
static WORD  s_rumbleL = 0, s_rumbleR = 0;

static void SdlFrame() {
    if (!g_cfg.padExtra) { s_sdlCacheOk = false; return; }
    Lock();
    SdlUpdate();
    XINPUT_STATE s = {};
    s_sdlCacheOk = SdlState(s);
    s_sdlCache = s;
    if (s_rumblePending && s_pad) SDL_GameControllerRumble(s_pad, s_rumbleL, s_rumbleR, 4000);
    s_rumblePending = false;
    Unlock();
}

// Debug (dbgVirtualPad=1): a controller in slot 1 driven by the keyboard, for testing controller paths without
// one. I/K/J/L D-pad, N A, M B, Y X, H Y, U LB, O RB, T Start, G Back, 1/2 left stick left/right, 3/4 up/down,
// 5/6 right stick left/right.
// These keys are hidden from the game's own keyboard reads while it is on.
struct VKey { int vk; BYTE dik; WORD btn; int lx, ly, rx = 0; };
static const VKey kVPad[] = {
    {'I', DIK_I, XINPUT_GAMEPAD_DPAD_UP, 0, 0}, {'K', DIK_K, XINPUT_GAMEPAD_DPAD_DOWN, 0, 0},
    {'J', DIK_J, XINPUT_GAMEPAD_DPAD_LEFT, 0, 0}, {'L', DIK_L, XINPUT_GAMEPAD_DPAD_RIGHT, 0, 0},
    {'N', DIK_N, XINPUT_GAMEPAD_A, 0, 0}, {'M', DIK_M, XINPUT_GAMEPAD_B, 0, 0},
    {'Y', DIK_Y, XINPUT_GAMEPAD_X, 0, 0}, {'H', DIK_H, XINPUT_GAMEPAD_Y, 0, 0},
    {'U', DIK_U, XINPUT_GAMEPAD_LEFT_SHOULDER, 0, 0}, {'O', DIK_O, XINPUT_GAMEPAD_RIGHT_SHOULDER, 0, 0},
    {'T', DIK_T, XINPUT_GAMEPAD_START, 0, 0}, {'G', DIK_G, XINPUT_GAMEPAD_BACK, 0, 0},
    {'1', DIK_1, 0, -32000, 0}, {'2', DIK_2, 0, 32000, 0}, {'3', DIK_3, 0, 0, 32000}, {'4', DIK_4, 0, 0, -32000},
    {'5', DIK_5, 0, 0, 0, -32000}, {'6', DIK_6, 0, 0, 0, 32000}};   // 5 / 6: right stick left / right (camera)
static bool VirtualPad(XINPUT_GAMEPAD& g) {
    if (!g_cfg.dbgVirtualPad) return false;
    static bool rbLatch = false, ctrlO = false;   // Ctrl+O: RB held until Ctrl+O again (Web Rush while other keys are used)
    bool k = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState('O') & 0x8000);
    if (k && !ctrlO) { rbLatch = !rbLatch; Log("Virtual pad: RB %s", rbLatch ? "held" : "released"); }
    ctrlO = k;
    if (rbLatch) g.wButtons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
    // Ctrl+6: the camera keeps turning right at half speed, Ctrl+3: Spider-Man keeps walking forward, each until
    // pressed again (to capture frames in motion while other keys are pressed)
    static bool turnLatch = false, walkLatch = false, ctrl6 = false, ctrl3 = false;
    bool c = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    bool k6 = c && (GetAsyncKeyState('6') & 0x8000), k3 = c && (GetAsyncKeyState('3') & 0x8000);
    if (k6 && !ctrl6) { turnLatch = !turnLatch; Log("Virtual pad: camera turn %s", turnLatch ? "held" : "released"); }
    if (k3 && !ctrl3) { walkLatch = !walkLatch; Log("Virtual pad: walk %s", walkLatch ? "held" : "released"); }
    ctrl6 = k6; ctrl3 = k3;
    if (turnLatch) g.sThumbRX = 16000;
    if (walkLatch) g.sThumbLY = 16000;
    if (c) return true;
    for (const VKey& k : kVPad)
        if (GetAsyncKeyState(k.vk) & 0x8000) {
            g.wButtons |= k.btn;
            if (k.lx) g.sThumbLX = (SHORT)k.lx;
            if (k.ly) g.sThumbLY = (SHORT)k.ly;
            if (k.rx) g.sThumbRX = (SHORT)k.rx;
        }
    return true;
}
static void HideVirtualPadKeys(BYTE* keys) {
    if (g_cfg.dbgVirtualPad) for (const VKey& k : kVPad) keys[k.dik] = 0;
}
static bool IsVirtualPadKey(DWORD dik) {
    if (g_cfg.dbgVirtualPad) for (const VKey& k : kVPad) if (k.dik == dik) return true;
    return false;
}

static DWORD RawState(DWORD idx, XINPUT_STATE* st) {
    DWORD r = r_GetState ? r_GetState(idx, st) : ERROR_DEVICE_NOT_CONNECTED;
    if (idx == 0 && g_cfg.dbgVirtualPad) {
        s_slot0Synth = r != ERROR_SUCCESS;
        if (r != ERROR_SUCCESS) { memset(st, 0, sizeof(*st)); r = ERROR_SUCCESS; }
        VirtualPad(st->Gamepad);
        return r;
    }
    if (idx == 0) {
        bool sdl = false;
        if (r != ERROR_SUCCESS && g_cfg.padExtra) {
            Lock();
            if (s_sdlCacheOk) { DWORD pk = st->dwPacketNumber; *st = s_sdlCache; st->dwPacketNumber = pk; sdl = true; r = ERROR_SUCCESS; }
            Unlock();
        }
        s_slot0FromSdl = sdl;
        s_slot0Synth = sdl;
    }
    return r;
}

static XINPUT_STATE s_lastOut[4];
// Which way the player is holding (for repeating moves in the settings lists): the first pad as the game sees
// it (D-pad or left stick) and the arrow keys. v: -1 up, 1 down; h: -1 left, 1 right.
void InputHeld(int* v, int* h) {
    const XINPUT_GAMEPAD& g = s_lastOut[0].Gamepad;
    bool fg = GetForegroundWindow() == g_hwnd;
    auto key = [&](int vk) { return fg && (GetAsyncKeyState(vk) & 0x8000); };
    const int t = 16000;
    *v = (g.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) || g.sThumbLY < -t || key(VK_DOWN) ? 1 :
         (g.wButtons & XINPUT_GAMEPAD_DPAD_UP) || g.sThumbLY > t || key(VK_UP) ? -1 : 0;
    *h = (g.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) || g.sThumbLX > t || key(VK_RIGHT) ? 1 :
         (g.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) || g.sThumbLX < -t || key(VK_LEFT) ? -1 : 0;
}

bool InputPoll(XINPUT_STATE& st) {
    LoadOwnXInput();
    memset(&st, 0, sizeof(st));
    return RawState(0, &st) == ERROR_SUCCESS;
}

std::string InputDescribePads() {
    std::string s;
    XINPUT_STATE st;
    for (DWORD i = 0; i < 4; ++i)
        if (r_GetState && r_GetState(i, &st) == ERROR_SUCCESS) s += "Xbox / XInput controller " + std::to_string(i + 1) + "\n";
    if (s_pad) s += s_padName + " (through SDL)\n";
    if (s.empty()) s = "No controller detected\n";
    return s;
}

// ------------------------------------------------------------------ menu combo + filtering
static WORD ComboMask() {
    if (g_cfg.menuCombo == 1) return XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_START;
    if (g_cfg.menuCombo == 2) return XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB;
    return 0;
}
static bool  s_latched = false;
static DWORD s_pendingSince = 0, s_replayUntil = 0;
static WORD  s_pendingBtn = 0, s_replayBtn = 0, s_closeLock = 0;
static const DWORD kComboWindow = 110; // ms the first button of the combo is held back

void MenuToggle() {
    g_menuOpen = !g_menuOpen;
    if (!g_menuOpen) {
        s_menuClosedAt = GetTickCount();
        XINPUT_STATE st;
        s_closeLock = InputPoll(st) ? st.Gamepad.wButtons : 0; // buttons held while closing stay hidden
        SettingsSave();
    }
    g_mouseDX = g_mouseDY = 0;
}

// Returns the buttons the game must not see right now. Shared by the game's poll and the frame poll.
static WORD ComboUpdateLocked(WORD buttons);
static WORD ComboUpdate(WORD buttons) {
    Lock();
    WORD r = ComboUpdateLocked(buttons);
    Unlock();
    return r;
}
static WORD ComboUpdateLocked(WORD buttons) {
    WORD m = ComboMask();
    if (!m) return 0;
    DWORD now = GetTickCount();
    WORD held = buttons & m;
    if (held == m) {
        if (!s_latched) { s_latched = true; MenuToggle(); }
        s_pendingSince = 0;
        return m;
    }
    if (s_latched) { if (!held) s_latched = false; return m; }
    if (held) {
        if (!s_pendingSince) { s_pendingSince = now; s_pendingBtn = held; }
        return (now - s_pendingSince < kComboWindow) ? m : 0;
    }
    if (s_pendingSince && now - s_pendingSince < kComboWindow) { s_replayUntil = now + 90; s_replayBtn = s_pendingBtn; }
    s_pendingSince = 0;
    return 0;
}

static SHORT Clamp16(float v) { return (SHORT)(v > 32767.f ? 32767 : v < -32768.f ? -32768 : v); }

static void Stick(SHORT& x, SHORT& y, float dead, float sens, float curve, bool invX, bool invY) {
    float fx = x / 32767.f, fy = y / 32767.f;
    float mag = sqrtf(fx * fx + fy * fy);
    if (mag < 1e-4f) { x = y = 0; return; }
    float nm = mag;
    if (dead > 0) nm = mag <= dead ? 0.f : (mag - dead) / (1.f - dead);
    if (nm > 1.f) nm = 1.f;
    if (curve != 1.f) nm = powf(nm, curve);
    float s = nm / mag;
    fx *= s * sens; fy *= s * sens;
    if (invX) fx = -fx;
    if (invY) fy = -fy;
    x = Clamp16(fx * 32767.f); y = Clamp16(fy * 32767.f);
}

static DWORD s_packet[4];

void ProbeMark(int kind);
// Button events (XInputGetKeystroke). The game reads them beside the state of each connected pad. For a pad
// the mod provides (a PlayStation or Switch pad through SDL), XInput itself has no such pad: asked for its
// events it searched the system's devices and never came back, which froze the game on the black start-up
// screen. Events for that pad are made here from the changes in its state instead.
static XINPUT_KEYSTROKE s_keyQ[64];
static int s_keyHead = 0, s_keyTail = 0;
static WORD s_keyPrevBtn = 0; static bool s_keyPrevLT = false, s_keyPrevRT = false;
static void KeyPush(WORD vk, WORD flags) {
    int n = (s_keyTail + 1) % 64;
    if (n == s_keyHead) return;
    XINPUT_KEYSTROKE& k = s_keyQ[s_keyTail];
    memset(&k, 0, sizeof(k)); k.VirtualKey = vk; k.Flags = flags; k.UserIndex = 0;
    s_keyTail = n;
}
static void KeyEvents(const XINPUT_GAMEPAD& g) {
    static const struct { WORD btn, vk; } map[] = {
        {XINPUT_GAMEPAD_A, VK_PAD_A}, {XINPUT_GAMEPAD_B, VK_PAD_B}, {XINPUT_GAMEPAD_X, VK_PAD_X}, {XINPUT_GAMEPAD_Y, VK_PAD_Y},
        {XINPUT_GAMEPAD_RIGHT_SHOULDER, VK_PAD_RSHOULDER}, {XINPUT_GAMEPAD_LEFT_SHOULDER, VK_PAD_LSHOULDER},
        {XINPUT_GAMEPAD_DPAD_UP, VK_PAD_DPAD_UP}, {XINPUT_GAMEPAD_DPAD_DOWN, VK_PAD_DPAD_DOWN},
        {XINPUT_GAMEPAD_DPAD_LEFT, VK_PAD_DPAD_LEFT}, {XINPUT_GAMEPAD_DPAD_RIGHT, VK_PAD_DPAD_RIGHT},
        {XINPUT_GAMEPAD_START, VK_PAD_START}, {XINPUT_GAMEPAD_BACK, VK_PAD_BACK},
        {XINPUT_GAMEPAD_LEFT_THUMB, VK_PAD_LTHUMB_PRESS}, {XINPUT_GAMEPAD_RIGHT_THUMB, VK_PAD_RTHUMB_PRESS}};
    for (auto& m : map) {
        bool now = (g.wButtons & m.btn) != 0, was = (s_keyPrevBtn & m.btn) != 0;
        if (now != was) KeyPush(m.vk, now ? XINPUT_KEYSTROKE_KEYDOWN : XINPUT_KEYSTROKE_KEYUP);
    }
    bool lt = g.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD, rt = g.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
    if (lt != s_keyPrevLT) KeyPush(VK_PAD_LTRIGGER, lt ? XINPUT_KEYSTROKE_KEYDOWN : XINPUT_KEYSTROKE_KEYUP);
    if (rt != s_keyPrevRT) KeyPush(VK_PAD_RTRIGGER, rt ? XINPUT_KEYSTROKE_KEYDOWN : XINPUT_KEYSTROKE_KEYUP);
    s_keyPrevBtn = g.wButtons; s_keyPrevLT = lt; s_keyPrevRT = rt;
}
static DWORD WINAPI My_XInputGetKeystroke(DWORD idx, DWORD reserved, PXINPUT_KEYSTROKE ks) {
    if ((idx == 0 || idx == XUSER_INDEX_ANY) && s_slot0Synth) {
        if (s_keyHead != s_keyTail) {
            if (ks) *ks = s_keyQ[s_keyHead];
            s_keyHead = (s_keyHead + 1) % 64;
            return ERROR_SUCCESS;
        }
        if (idx == 0) return ERROR_EMPTY;
    }
    return r_GetKeystroke ? r_GetKeystroke(idx, reserved, ks) : ERROR_DEVICE_NOT_CONNECTED;
}

static DWORD WINAPI My_XInputGetState(DWORD idx, XINPUT_STATE* st) {
    if (idx == 0) { ProbeMark(4); InterlockedIncrement(&g_gamePolls); }
    static bool first = true;
    if (first) { first = false; g_gameThread = GetCurrentThreadId(); Log("First XInputGetState call through the mod (thread %lu)", g_gameThread); }
    if (!st) return ERROR_BAD_ARGUMENTS;
    DWORD r = RawState(idx, st);
    if (r != ERROR_SUCCESS) return r;
    XINPUT_GAMEPAD& g = st->Gamepad;
    if (g.wButtons || g.bLeftTrigger > 60 || g.bRightTrigger > 60 || abs(g.sThumbLX) > 12000 || abs(g.sThumbLY) > 12000 ||
        abs(g.sThumbRX) > 12000 || abs(g.sThumbRY) > 12000)
        g_lastPadKey = GetTickCount();
    if (idx == 0) {
        WORD hide = ComboUpdate(g.wButtons);
        if (s_closeLock) { s_closeLock &= g.wButtons; hide |= s_closeLock; }
        g.wButtons &= ~hide;
        if (GetTickCount() < s_replayUntil) g.wButtons |= s_replayBtn;
    }
    if (g_menuOpen) {
        memset(&g, 0, sizeof(g));
    } else {
        if (g_cfg.swapAB) {
            WORD a = g.wButtons & XINPUT_GAMEPAD_A, b = g.wButtons & XINPUT_GAMEPAD_B;
            g.wButtons = (g.wButtons & ~(XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B)) | (a ? XINPUT_GAMEPAD_B : 0) | (b ? XINPUT_GAMEPAD_A : 0);
        }
        if (g_cfg.deadzoneL > 0) Stick(g.sThumbLX, g.sThumbLY, g_cfg.deadzoneL, 1.f, 1.f, false, false);
        if (g_cfg.deadzoneR > 0 || g_cfg.camSensX != 1.f || g_cfg.camSensY != 1.f || g_cfg.stickCurve != 1.f || g_cfg.invertX || g_cfg.invertY) {
            SHORT x = g.sThumbRX, y = g.sThumbRY;
            Stick(x, y, g_cfg.deadzoneR, 1.f, g_cfg.stickCurve, g_cfg.invertX != 0, g_cfg.invertY != 0);
            g.sThumbRX = Clamp16(x * g_cfg.camSensX);
            g.sThumbRY = Clamp16(y * g_cfg.camSensY);
        }
    }
    if (idx == 0) {
        if (s_slot0Synth) KeyEvents(g);
        else { s_keyHead = s_keyTail = 0; s_keyPrevBtn = 0; s_keyPrevLT = s_keyPrevRT = false; }
    }
    if (idx < 4) {
        if (memcmp(&s_lastOut[idx].Gamepad, &g, sizeof(g))) { s_lastOut[idx].Gamepad = g; ++s_packet[idx]; }
        st->dwPacketNumber = s_packet[idx];
    }
    return ERROR_SUCCESS;
}

static DWORD WINAPI My_XInputSetState(DWORD idx, XINPUT_VIBRATION* v) {
    static bool first = true;
    if (first) { first = false; Log("First XInputSetState call through the mod (thread %lu)", GetCurrentThreadId()); }
    XINPUT_VIBRATION s = {};
    if (v && !g_menuOpen) {
        float k = g_cfg.vibration < 0 ? 0 : g_cfg.vibration > 2 ? 2 : g_cfg.vibration;
        s.wLeftMotorSpeed  = (WORD)fminf(65535.f, v->wLeftMotorSpeed * k);
        s.wRightMotorSpeed = (WORD)fminf(65535.f, v->wRightMotorSpeed * k);
    }
    if (idx == 0 && s_slot0FromSdl) {
        Lock();
        s_rumbleL = s.wLeftMotorSpeed; s_rumbleR = s.wRightMotorSpeed; s_rumblePending = true;
        Unlock();
        return ERROR_SUCCESS;
    }
    return r_SetState ? r_SetState(idx, &s) : ERROR_DEVICE_NOT_CONNECTED;
}

static DWORD WINAPI My_XInputGetCapabilities(DWORD idx, DWORD flags, XINPUT_CAPABILITIES* c) {
    static bool first = true;
    if (first) { first = false; Log("First XInputGetCapabilities call through the mod (thread %lu)", GetCurrentThreadId()); }
    DWORD r = r_GetCaps ? r_GetCaps(idx, flags, c) : ERROR_DEVICE_NOT_CONNECTED;
    if (r != ERROR_SUCCESS && idx == 0 && c) {
        XINPUT_STATE st = {};
        if (RawState(0, &st) == ERROR_SUCCESS) {
            memset(c, 0, sizeof(*c));
            c->Type = XINPUT_DEVTYPE_GAMEPAD; c->SubType = XINPUT_DEVSUBTYPE_GAMEPAD;
            c->Gamepad.wButtons = 0xF3FF; c->Gamepad.bLeftTrigger = c->Gamepad.bRightTrigger = 255;
            c->Gamepad.sThumbLX = c->Gamepad.sThumbLY = c->Gamepad.sThumbRX = c->Gamepad.sThumbRY = (SHORT)0xFFC0;
            c->Vibration.wLeftMotorSpeed = c->Vibration.wRightMotorSpeed = 0xFF;
            return ERROR_SUCCESS;
        }
    }
    return r;
}

// ------------------------------------------------------------------ DirectInput (keyboard / mouse)
typedef HRESULT (WINAPI* DirectInput8Create_t)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
typedef HRESULT (WINAPI* DICreateDevice_t)(IDirectInput8A*, REFGUID, LPDIRECTINPUTDEVICE8A*, LPUNKNOWN);
typedef HRESULT (WINAPI* GetDeviceState_t)(IDirectInputDevice8A*, DWORD, LPVOID);
typedef HRESULT (WINAPI* GetDeviceData_t)(IDirectInputDevice8A*, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
static GetDeviceState_t     o_GetDeviceState;
static GetDeviceData_t      o_GetDeviceData;
static std::map<void*, int> s_devType; // 1 keyboard, 2 mouse, 3 other

static const GUID kSysMouse    = {0x6F1D2B60, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kSysKeyboard = {0x6F1D2B61, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

// The game created its devices before the mod's hooks went in, so each device's kind is asked once.
static int DevType(void* d) {
    Lock();
    auto it = s_devType.find(d);
    int t = it == s_devType.end() ? 0 : it->second;
    Unlock();
    if (t) return t;
    DIDEVICEINSTANCEA di = {}; di.dwSize = sizeof(di);
    t = 3;
    if (SUCCEEDED(((IDirectInputDevice8A*)d)->GetDeviceInfo(&di))) {
        BYTE k = (BYTE)(di.dwDevType & 0xFF);
        t = k == DI8DEVTYPE_MOUSE ? 2 : k == DI8DEVTYPE_KEYBOARD ? 1 : 3;
    }
    Lock(); s_devType[d] = t; Unlock();
    return t;
}

static HRESULT WINAPI Hk_GetDeviceState(IDirectInputDevice8A* d, DWORD cb, LPVOID data) {
    HRESULT hr = o_GetDeviceState(d, cb, data);
    if (!InGameCode(__builtin_return_address(0))) return hr;   // only the game's own reads
    if (SUCCEEDED(hr) && data) {
        int t = DevType(d);
        if (t == 2 && cb >= sizeof(DIMOUSESTATE) && (((DIMOUSESTATE*)data)->lX || ((DIMOUSESTATE*)data)->lY)) g_lastMouseMove = GetTickCount();
        if (t == 1 && cb >= 256) {
            const BYTE* k = (const BYTE*)data;
            for (DWORD i = 0; i < 256; ++i) if (k[i] & 0x80) { g_lastPadKey = GetTickCount(); break; }
        }
        bool guard = t != 3 && GetTickCount() - s_menuClosedAt < 350;
        if (g_menuOpen || guard) {
            if (g_menuOpen && t == 2 && cb >= sizeof(DIMOUSESTATE)) {
                auto ms = (DIMOUSESTATE*)data;
                g_mouseDX += ms->lX; g_mouseDY += ms->lY;
                g_mouseButtons = (ms->rgbButtons[0] & 0x80 ? 1 : 0) | (ms->rgbButtons[1] & 0x80 ? 2 : 0);
            }
            memset(data, 0, cb);
        } else if (t == 1 && cb >= 256) {
            HideVirtualPadKeys((BYTE*)data);
        } else if (t == 3 && s_slot0FromSdl) {
            memset(data, 0, cb);   // the same pad already reaches the game as an XInput controller
        } else if (t == 2 && cb >= sizeof(DIMOUSESTATE) && ((DIMOUSESTATE*)data)->lZ) {
            InterlockedExchangeAdd(&g_gameWheel, ((DIMOUSESTATE*)data)->lZ);
        }
    }
    return hr;
}

static HRESULT WINAPI Hk_GetDeviceData(IDirectInputDevice8A* d, DWORD cbo, LPDIDEVICEOBJECTDATA od, LPDWORD inout, DWORD flags) {
    HRESULT hr = o_GetDeviceData(d, cbo, od, inout, flags);
    if (!InGameCode(__builtin_return_address(0))) return hr;
    if (SUCCEEDED(hr) && inout && od && !(flags & DIGDD_PEEK)) {
        int t = DevType(d);
        for (DWORD i = 0; i < *inout && t != 3; ++i) {
            auto e = (DIDEVICEOBJECTDATA*)((uint8_t*)od + i * cbo);
            if (t == 2 && (e->dwOfs == DIMOFS_X || e->dwOfs == DIMOFS_Y) && e->dwData) g_lastMouseMove = GetTickCount();
            if (t == 1 && (e->dwData & 0x80)) g_lastPadKey = GetTickCount();
        }
    }
    bool guard = DevType(d) != 3 && GetTickCount() - s_menuClosedAt < 350;
    if (SUCCEEDED(hr) && inout && (g_menuOpen || guard || (DevType(d) == 3 && s_slot0FromSdl))) {
        if (g_menuOpen && od && DevType(d) == 2) {
            for (DWORD i = 0; i < *inout; ++i) {
                auto e = (DIDEVICEOBJECTDATA*)((uint8_t*)od + i * cbo);
                if (e->dwOfs == DIMOFS_X) g_mouseDX += (int)e->dwData;
                else if (e->dwOfs == DIMOFS_Y) g_mouseDY += (int)e->dwData;
                else if (e->dwOfs == DIMOFS_BUTTON0) g_mouseButtons = (g_mouseButtons & ~1) | ((e->dwData & 0x80) ? 1 : 0);
                else if (e->dwOfs == DIMOFS_BUTTON1) g_mouseButtons = (g_mouseButtons & ~2) | ((e->dwData & 0x80) ? 2 : 0);
            }
        }
        *inout = 0;
    } else if (SUCCEEDED(hr) && inout && od && DevType(d) == 1 && g_cfg.dbgVirtualPad) {
        DWORD n = 0;
        for (DWORD i = 0; i < *inout; ++i) {
            auto e = (DIDEVICEOBJECTDATA*)((uint8_t*)od + i * cbo);
            if (IsVirtualPadKey(e->dwOfs)) continue;
            if (n != i) memcpy((uint8_t*)od + n * cbo, e, cbo);
            ++n;
        }
        *inout = n;
    } else if (SUCCEEDED(hr) && inout && od && DevType(d) == 2) {
        for (DWORD i = 0; i < *inout; ++i) {
            auto e = (DIDEVICEOBJECTDATA*)((uint8_t*)od + i * cbo);
            if (e->dwOfs == DIMOFS_Z) InterlockedExchangeAdd(&g_gameWheel, (LONG)(int)e->dwData);
        }
    }
    return hr;
}

// The game loads <system>\\xinput1_3.dll, which only exists when the old DirectX runtime is installed.
typedef HMODULE (WINAPI* LoadLibraryA_t)(LPCSTR);
static LoadLibraryA_t o_LoadLibraryA;
static HMODULE WINAPI Hk_LoadLibraryA(LPCSTR name) {
    bool game = InGameCode(__builtin_return_address(0));
    HMODULE m = o_LoadLibraryA(name);
    if (!game) return m;
    Log("LoadLibraryA(%s) -> %p", name ? name : "", m);
    if (m && name && StrStrIA_(name, "GameLogic.dll")) { NativeMenuInstall(m); CutsceneInstall(m); SavesInstall(m); PauseMenuInstall(m); }
    if (m && name && StrStrIA_(name, "D3DCompiler")) GfxProbeCompiler(m);
    if (!m && name && StrStrIA_(name, "xinput1_3")) {
        m = o_LoadLibraryA("xinput1_4.dll");
        if (!m) m = o_LoadLibraryA("xinput9_1_0.dll");
        Log("xinput1_3.dll missing, using %s", m ? "the Windows XInput" : "nothing (no XInput found)");
    }
    return m;
}

// XInput is hooked inside the XInput DLL the game loaded (Game.exe itself is never changed: its DRM
// checks it). The game's saved XInput pointers lead into that DLL, so they reach the wrappers.
static bool s_xinputHooked = false;
static void HookXInput() {
    const wchar_t* dlls[] = {L"xinput1_3.dll", L"xinput1_4.dll", L"xinput9_1_0.dll"};
    for (auto dn : dlls) {
        HMODULE x = GetModuleHandleW(dn);
        if (!x) continue;
        void* gs = (void*)GetProcAddress(x, "XInputGetState");
        void* ss = (void*)GetProcAddress(x, "XInputSetState");
        void* gc = (void*)GetProcAddress(x, "XInputGetCapabilities");
        void* gk = (void*)GetProcAddress(x, "XInputGetKeystroke");
        if (!gs) continue;
        XInputGetState_t og = nullptr; XInputSetState_t os = nullptr; XInputGetCapabilities_t oc = nullptr;
        bool ok = CodeHook(gs, (void*)&My_XInputGetState, (void**)&og, "XInputGetState");
        if (ss) CodeHook(ss, (void*)&My_XInputSetState, (void**)&os, "XInputSetState");
        if (gc) CodeHook(gc, (void*)&My_XInputGetCapabilities, (void**)&oc, "XInputGetCapabilities");
        XInputGetKeystroke_t ok2 = nullptr;
        if (gk && CodeHook(gk, (void*)&My_XInputGetKeystroke, (void**)&ok2, "XInputGetKeystroke")) r_GetKeystroke = ok2;
        if (!ok) continue;
        Lock();
        r_GetState = og; if (os) r_SetState = os; if (oc) r_GetCaps = oc;
        Unlock();
        s_xinputHooked = true;
        Log("XInput hooked in %ls", dn);
        return;
    }
    Log("No XInput DLL loaded by the game");
}

// DirectInput: the device methods live in dinput8.dll and are shared by every device, so a keyboard
// device of our own leads to the same code the game's keyboard and mouse use.
static void HookDirectInput() {
    HMODULE di = GetModuleHandleW(L"dinput8.dll");
    if (!di) { Log("dinput8.dll not loaded"); return; }
    auto create = (DirectInput8Create_t)GetProcAddress(di, "DirectInput8Create");
    IDirectInput8A* dinput = nullptr;
    if (!create || FAILED(create(GetModuleHandleW(nullptr), 0x0800, IID_IDirectInput8A, (void**)&dinput, nullptr)) || !dinput) {
        Log("DirectInput hook: could not create DirectInput"); return;
    }
    IDirectInputDevice8A* dev = nullptr;
    if (FAILED(dinput->CreateDevice(GUID_SysKeyboard, &dev, nullptr)) || !dev) {
        Log("DirectInput hook: could not create a keyboard device"); dinput->Release(); return;
    }
    void** vt = *(void***)dev;
    bool a = CodeHook(vt[9], (void*)&Hk_GetDeviceState, (void**)&o_GetDeviceState, "GetDeviceState");
    bool b = CodeHook(vt[10], (void*)&Hk_GetDeviceData, (void**)&o_GetDeviceData, "GetDeviceData");
    Log("DirectInput hooked (%s)", a && b ? "keyboard and mouse muted while the menu is open" : "partly");
    dev->Release();
    dinput->Release();
}

void InputInstall() {
    if (!g_cfg.dbgNoXinput) HookXInput();
    HookDirectInput();
    ApiHook(L"kernel32.dll", "LoadLibraryA", (void*)&Hk_LoadLibraryA, (void**)&o_LoadLibraryA);
}

// Called once per frame from Present: keyboard shortcut and combo detection while the game is not polling.
void InputFrame() {
    static bool f1 = false, test = false;
    LoadOwnXInput();
    SdlFrame();
    if (!test) {   // ASMR_TEST_MENU=1 opens the menu on the first frame (used for automated screenshots)
        test = true;
        wchar_t v[8];
        if (GetEnvironmentVariableW(L"ASMR_TEST_MENU", v, 8) && v[0] == L'1') g_menuOpen = true;
    }
    bool fg = GetForegroundWindow() == g_hwnd;
    bool down = fg && (GetAsyncKeyState(VK_F1) & 0x8000);
    if (down && !f1) MenuToggle();
    f1 = down;
    // While the game's own polling goes through the mod, the combo is handled there.
    XINPUT_STATE st;
    if (!s_xinputHooked && InputPoll(st)) ComboUpdate(st.Gamepad.wButtons);
}
