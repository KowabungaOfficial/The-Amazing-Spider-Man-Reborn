// Controller and keyboard/mouse handling.
//  * The game loads xinput1_3.dll itself and asks GetProcAddress for XInputGetState/SetState.
//    We hand it wrappers that add PlayStation / Switch / generic pads (SDL 3), stick tuning,
//    the menu button combo, and block game input while the menu is open.
//  * Keyboard and mouse come through DirectInput 8; those devices are muted while the menu is open.
#include "common.h"
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <map>
#include <vector>
#include <math.h>
#include <ctype.h>

volatile bool g_menuOpen = false;
static DWORD s_menuClosedAt = 0;   // keys used to close the menu must not reach the game
int g_mouseDX = 0, g_mouseDY = 0, g_mouseButtons = 0;
volatile DWORD g_lastMouseMove = 0, g_lastPadKey = 0, g_lastStick = 0;   // ... and the controller's right stick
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
// Every pad SDL has a layout for is opened, and the game's first pad is the one used or plugged in last: an Xbox pad
// through XInput or one of these. Its kind (PlayStation, Nintendo or Xbox-style) picks the button pictures the
// prompts show (buttons.cpp), so plugging a pad in or pressing a button on another changes them at once.
static bool s_sdlInit = false, s_sdlFailed = false;
struct SdlPad { SDL_Gamepad* gc; SDL_JoystickID id; std::string name; int style; DWORD active; };
static std::vector<SdlPad> s_pads;
static int s_cur = -1;                 // the pad of s_pads that is used last (-1: none)
static DWORD s_lastSdlUpdate = 0;
volatile LONG g_padStyle = 0;          // buttons of the pad the game reads: 0 Xbox, 1 PlayStation, 2 Nintendo
static volatile LONG s_sdlStyle = 0;
static volatile DWORD s_sdlActive = 0, s_xActive = 0;   // ticks the SDL pad / the XInput pad were last used or plugged in

static int PadStyle(SDL_Gamepad* gc) {
    switch (SDL_GetGamepadType(gc)) {
        case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5: return 1;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return 2;
        default: return 0;
    }
}
static const char* StyleName(int s) { return s == 1 ? "PlayStation" : s == 2 ? "Nintendo" : "Xbox"; }

// A joystick SDL has no layout for (not in its own list nor in ASMReborn\gamecontrollerdb.txt) gets the usual
// DirectInput pad layout, so it still works: 4 face buttons (button 2 bottom, 3 right, 1 left, 4 top), shoulders 5
// and 6, triggers 7 and 8 (or axes), Back 9, Start 10, stick clicks 11 and 12, the hat as the d-pad.
// Wheels, flight sticks and other devices with too few buttons or axes are left alone.
static void SdlGenericMapping(SDL_JoystickID i) {
    if (SDL_IsGamepad(i)) return;
    SDL_JoystickType t = SDL_GetJoystickTypeForID(i);
    if (t != SDL_JOYSTICK_TYPE_GAMEPAD && t != SDL_JOYSTICK_TYPE_UNKNOWN) return;
    SDL_Joystick* j = SDL_OpenJoystick(i);
    if (!j) return;
    int nb = SDL_GetNumJoystickButtons(j), na = SDL_GetNumJoystickAxes(j), nh = SDL_GetNumJoystickHats(j);
    char guid[64]; SDL_GUIDToString(SDL_GetJoystickGUID(j), guid, sizeof(guid));
    std::string name = SDL_GetJoystickName(j) ? SDL_GetJoystickName(j) : "Controller";
    SDL_CloseJoystick(j);
    for (auto& c : name) if (c == ',') c = ' ';
    if (nb < 8 || na < 2) { Log("Joystick without a layout left alone: %s (%d buttons, %d axes)", name.c_str(), nb, na); return; }
    std::string m = std::string(guid) + "," + name + ",a:b1,b:b2,x:b0,y:b3,leftshoulder:b4,rightshoulder:b5,back:b8,start:b9,";
    m += nb >= 12 ? "leftstick:b10,rightstick:b11," : "";
    m += "leftx:a0,lefty:a1,";
    if (na >= 4) m += "rightx:a2,righty:a3,";
    if (na >= 6) m += "lefttrigger:a4,righttrigger:a5,"; else m += "lefttrigger:b6,righttrigger:b7,";
    if (nh >= 1) m += "dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8,";
    m += "platform:Windows,";
    int r = SDL_AddGamepadMapping(m.c_str());
    Log("Joystick without a layout given the usual pad layout: %s (%d buttons, %d axes, %d hats)%s", name.c_str(), nb, na, nh, r < 0 ? " - failed" : "");
}
// Open every pad not open yet. Xbox pads are XInput's (SDL would see them twice), unless XInput sees none (some
// third-party pads and adapters). A pad plugged in while the game runs becomes the one used.
static std::vector<SDL_JoystickID> SdlJoysticks() {
    int n = 0; std::vector<SDL_JoystickID> v;
    if (SDL_JoystickID* a = SDL_GetJoysticks(&n)) { v.assign(a, a + n); SDL_free(a); }
    return v;
}
static void SdlOpenNew(bool plugged) {
    std::vector<SDL_JoystickID> ids = SdlJoysticks();
    for (SDL_JoystickID id : ids) SdlGenericMapping(id);
    LoadOwnXInput();
    XINPUT_STATE xs;
    bool xinput = false;
    for (DWORD u = 0; u < 4 && r_GetState; ++u) if (r_GetState(u, &xs) == ERROR_SUCCESS) xinput = true;
    for (SDL_JoystickID id : ids) {
        if (s_pads.size() >= 8) break;
        if (!SDL_IsGamepad(id)) continue;
        bool open = false;
        for (auto& p : s_pads) if (p.id == id) open = true;
        if (open) continue;
        SDL_GamepadType t = SDL_GetGamepadTypeForID(id);
        if (xinput && (t == SDL_GAMEPAD_TYPE_XBOX360 || t == SDL_GAMEPAD_TYPE_XBOXONE)) continue;
        SDL_Gamepad* gc = SDL_OpenGamepad(id);
        if (!gc) continue;
        const char* n = SDL_GetGamepadName(gc);
        SdlPad p = {gc, id, n ? n : "Controller", PadStyle(gc), plugged ? GetTickCount() : 1};
        s_pads.push_back(p);
        Log("Controller connected through SDL: %s (%s buttons)", p.name.c_str(), StyleName(p.style));
    }
}
static void SdlClose(SDL_JoystickID id) {
    for (size_t i = 0; i < s_pads.size(); ++i)
        if (s_pads[i].id == id) {
            Log("Controller disconnected: %s", s_pads[i].name.c_str());
            SDL_CloseGamepad(s_pads[i].gc);
            s_pads.erase(s_pads.begin() + i);
            return;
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
        SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "1");   // vibration on DualShock 4 / DualSense over Bluetooth
        int v = SDL_GetVersion();
        Log("Starting SDL %d.%d.%d for non-Xbox controllers", SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v));
        if (!SDL_Init(SDL_INIT_GAMEPAD)) {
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
            int n = SDL_AddGamepadMappingsFromFile(dbu);
            Log("Controller layouts: %d added from gamecontrollerdb.txt", n);
        }
        Log("SDL ready, %d controller(s) seen", (int)SdlJoysticks().size());
        SdlOpenNew(false);
    }
    if (now - s_lastSdlUpdate < 2) return;
    s_lastSdlUpdate = now;
    SDL_Event e;
    SDL_PumpEvents();
    bool added = false;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_JOYSTICK_ADDED) added = true;
        if (e.type == SDL_EVENT_GAMEPAD_REMOVED) SdlClose(e.gdevice.which);
    }
    if (added) SdlOpenNew(true);
    SDL_UpdateGamepads();
}

static bool PadUsed(const XINPUT_GAMEPAD& g) {
    return g.wButtons || g.bLeftTrigger > 60 || g.bRightTrigger > 60 || abs(g.sThumbLX) > 12000 || abs(g.sThumbLY) > 12000 ||
           abs(g.sThumbRX) > 12000 || abs(g.sThumbRY) > 12000;
}
static bool SdlPadState(SDL_Gamepad* gc, XINPUT_STATE& st) {
    if (!gc || !SDL_GamepadConnected(gc)) return false;
    static const struct { SDL_GamepadButton b; WORD x; } map[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, XINPUT_GAMEPAD_A}, {SDL_GAMEPAD_BUTTON_EAST, XINPUT_GAMEPAD_B},
        {SDL_GAMEPAD_BUTTON_WEST, XINPUT_GAMEPAD_X}, {SDL_GAMEPAD_BUTTON_NORTH, XINPUT_GAMEPAD_Y},
        {SDL_GAMEPAD_BUTTON_BACK, XINPUT_GAMEPAD_BACK}, {SDL_GAMEPAD_BUTTON_START, XINPUT_GAMEPAD_START},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK, XINPUT_GAMEPAD_LEFT_THUMB}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, XINPUT_GAMEPAD_RIGHT_THUMB},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER},
        {SDL_GAMEPAD_BUTTON_DPAD_UP, XINPUT_GAMEPAD_DPAD_UP}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_DOWN},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_LEFT}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_RIGHT},
        {SDL_GAMEPAD_BUTTON_TOUCHPAD, XINPUT_GAMEPAD_BACK},  // DualShock 4 / DualSense touchpad click = Back
        {SDL_GAMEPAD_BUTTON_MISC1, XINPUT_GAMEPAD_BACK},
    };
    WORD b = 0;
    for (auto& m : map) if (SDL_GetGamepadButton(gc, m.b)) b |= m.x;
    st.Gamepad.wButtons = b;
    auto ax = [](Sint16 v) -> SHORT { return v; };
    auto ay = [](Sint16 v) -> SHORT { return v == -32768 ? 32767 : (SHORT)-v; };   // SDL: down is +
    st.Gamepad.sThumbLX = ax(SDL_GetGamepadAxis(gc, SDL_GAMEPAD_AXIS_LEFTX));
    st.Gamepad.sThumbLY = ay(SDL_GetGamepadAxis(gc, SDL_GAMEPAD_AXIS_LEFTY));
    st.Gamepad.sThumbRX = ax(SDL_GetGamepadAxis(gc, SDL_GAMEPAD_AXIS_RIGHTX));
    st.Gamepad.sThumbRY = ay(SDL_GetGamepadAxis(gc, SDL_GAMEPAD_AXIS_RIGHTY));
    st.Gamepad.bLeftTrigger  = (BYTE)(SDL_GetGamepadAxis(gc, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) >> 7);
    st.Gamepad.bRightTrigger = (BYTE)(SDL_GetGamepadAxis(gc, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) >> 7);
    return true;
}
// The state of the SDL pad used last (a pad used now becomes it).
static bool SdlState(XINPUT_STATE& st) {
    DWORD now = GetTickCount();
    int best = -1;
    for (size_t i = 0; i < s_pads.size(); ++i) {
        XINPUT_STATE ps = {};
        if (SdlPadState(s_pads[i].gc, ps) && PadUsed(ps.Gamepad)) s_pads[i].active = now;
        if (best < 0 || s_pads[i].active > s_pads[best].active) best = (int)i;
    }
    if (best != s_cur && best >= 0 && s_cur >= 0 && s_pads.size() > 1) Log("Controller in use: %s (%s buttons)", s_pads[best].name.c_str(), StyleName(s_pads[best].style));
    s_cur = best;
    if (best < 0 || !SdlPadState(s_pads[best].gc, st)) return false;
    s_sdlActive = s_pads[best].active;
    s_sdlStyle = s_pads[best].style;
    return true;
}

static bool s_slot0FromSdl = false;
static bool s_slot0Synth = false;      // slot 1 is a pad the mod provides (SDL or the debug pad), not XInput's own
// SDL is only ever used on the render thread (InputFrame); the game's input thread reads this copy.
static XINPUT_STATE s_sdlCache = {};
static bool  s_sdlCacheOk = false;
static bool  s_rumblePending = false;
static WORD  s_rumbleL = 0, s_rumbleR = 0;

static void PadTestFrame();
static void SdlFrame() {
    if (!g_cfg.padExtra) { s_sdlCacheOk = false; return; }
    Lock();
    SdlUpdate();
    PadTestFrame();
    XINPUT_STATE s = {};
    s_sdlCacheOk = SdlState(s);
    s_sdlCache = s;
    if (s_rumblePending && s_cur >= 0 && s_cur < (int)s_pads.size()) SDL_RumbleGamepad(s_pads[s_cur].gc, s_rumbleL, s_rumbleR, 4000);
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
static int s_testLast = -1;   // the last test pad plugged in (dbgPadTest, below)
static bool PadKeysHidden() { return g_cfg.dbgVirtualPad || (g_cfg.dbgPadTest && s_testLast >= 0); }
// dbgPadTest: the keys that plug the test pads in (Ctrl, Shift, 0 to 3) are hidden from the game too, so plugging
// one in is not seen as the keyboard being used (which would show the keyboard's prompts)
static const BYTE kPadTestKeys[] = {DIK_LCONTROL, DIK_RCONTROL, DIK_LSHIFT, DIK_RSHIFT, DIK_0, DIK_1, DIK_2, DIK_3, DIK_6, DIK_7, DIK_8, DIK_9};
static void HideVirtualPadKeys(BYTE* keys) {
    if (PadKeysHidden()) for (const VKey& k : kVPad) keys[k.dik] = 0;
    if (g_cfg.dbgPadTest && s_testLast >= 0) keys[DIK_Z] = keys[DIK_X] = keys[DIK_C] = keys[DIK_V] = 0;
    if (g_cfg.dbgPadTest) for (BYTE k : kPadTestKeys) keys[k] = 0;
}
static bool IsVirtualPadKey(DWORD dik) {
    if (PadKeysHidden()) for (const VKey& k : kVPad) if (k.dik == dik) return true;
    if (g_cfg.dbgPadTest) for (BYTE k : kPadTestKeys) if (k == dik) return true;
    if (g_cfg.dbgPadTest && s_testLast >= 0 && (dik == DIK_Z || dik == DIK_X || dik == DIK_C || dik == DIK_V)) return true;
    return false;
}

// Debug (dbgPadTest=1): pads made in SDL to try the prompts without a real pad. Ctrl+Shift+1 plugs in a DualSense,
// Ctrl+Shift+2 a Switch Pro, Ctrl+Shift+3 an Xbox-style pad, Ctrl+Shift+0 unplugs them; the keys of the debug
// pad below press the last one's buttons (N bottom, M right, Y left, H top, U / O shoulders, G Back, T Start,
// I / K / J / L the d-pad, 1 / 2 / 3 / 4 the left stick, 7 / 8 the triggers), and the game does not see those keys
// meanwhile. 9 starts or stops a swing run (left stick forward and the right trigger held, for repeatable travel
// through the city when measuring), 6 the same with the camera turning slowly right. Numpad 4 / 6 / 8 / 2 or Z / X / C / V: the right stick.
static SDL_JoystickID s_testPads[4] = {};
static bool SDLCALL TestPadRumble(void*, Uint16 low, Uint16 high) {
    static Uint16 l = 0, h = 0; static int n = 0;
    if ((l != low || h != high) && n < 200) { ++n; Log("Pad test: vibration %u %u", low, high); }
    l = low; h = high;
    return true;
}
static void PadTestFrame() {
    if (!g_cfg.dbgPadTest || !s_sdlInit) return;
    static bool prev[4] = {};
    bool cs = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000);
    static const int keys[4] = {'0', '1', '2', '3'};
    for (int k = 0; k < 4; ++k) {
        bool down = cs && (GetAsyncKeyState(keys[k]) & 0x8000);
        if (down && !prev[k]) {
            if (k == 0) {
                for (SDL_JoystickID& d : s_testPads) if (d) { SDL_DetachVirtualJoystick(d); d = 0; }
                s_testLast = -1;
                Log("Pad test: test pads unplugged");
            } else {
                static const struct { Uint16 vid, pid; const char* name; } kinds[3] = {
                    {0x054c, 0x0ce6, "Test DualSense"}, {0x057e, 0x2009, "Test Switch Pro"}, {0x045e, 0x0b12, "Test Xbox-style pad"}};
                SDL_VirtualJoystickDesc desc;
                SDL_INIT_INTERFACE(&desc);
                desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
                desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
                desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
                desc.vendor_id = kinds[k - 1].vid;
                desc.product_id = kinds[k - 1].pid;
                desc.name = kinds[k - 1].name;
                desc.Rumble = &TestPadRumble;
                SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
                Log("Pad test: %s plugged in%s", kinds[k - 1].name, id ? "" : " - failed");
                if (id && SDL_OpenJoystick(id)) { s_testPads[k] = id; s_testLast = k; }   // kept open: its buttons are set below
            }
        }
        prev[k] = down;
    }
    if (s_testLast < 0) return;
    SDL_Joystick* j = SDL_GetJoystickFromID(s_testPads[s_testLast]);
    if (!j) return;
    bool fg = GetForegroundWindow() == g_hwnd && !(GetAsyncKeyState(VK_CONTROL) & 0x8000);
    static const struct { WORD x; SDL_GamepadButton b; } btn[] = {
        {XINPUT_GAMEPAD_A, SDL_GAMEPAD_BUTTON_SOUTH}, {XINPUT_GAMEPAD_B, SDL_GAMEPAD_BUTTON_EAST}, {XINPUT_GAMEPAD_X, SDL_GAMEPAD_BUTTON_WEST},
        {XINPUT_GAMEPAD_Y, SDL_GAMEPAD_BUTTON_NORTH}, {XINPUT_GAMEPAD_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
        {XINPUT_GAMEPAD_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER}, {XINPUT_GAMEPAD_BACK, SDL_GAMEPAD_BUTTON_BACK},
        {XINPUT_GAMEPAD_START, SDL_GAMEPAD_BUTTON_START}, {XINPUT_GAMEPAD_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_UP},
        {XINPUT_GAMEPAD_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN}, {XINPUT_GAMEPAD_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT},
        {XINPUT_GAMEPAD_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT}};
    WORD held = 0; int lx = 0, ly = 0;
    if (fg) for (const VKey& k : kVPad) if (GetAsyncKeyState(k.vk) & 0x8000) { held |= k.btn; if (k.lx) lx = k.lx; if (k.ly) ly = k.ly; }
    static int run = 0; static bool p9 = false, p6 = false;
    bool k9 = fg && (GetAsyncKeyState('9') & 0x8000), k6 = fg && (GetAsyncKeyState('6') & 0x8000);
    if (k9 && !p9) { run = run == 1 ? 0 : 1; Log("Pad test: swing run %s", run ? "on" : "off"); }
    if (k6 && !p6) { run = run == 2 ? 0 : 2; Log("Pad test: turning swing run %s", run ? "on" : "off"); }
    p9 = k9; p6 = k6;
    if (run) ly = 32767;
    auto held1 = [&](int vk) { return fg && (GetAsyncKeyState(vk) & 0x8000) != 0; };   // numpad 4 / 6 / 8 / 2 or Z / X / C / V: the right stick
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTX, (Sint16)(run == 2 ? 7000 : held1(VK_NUMPAD4) || held1('Z') ? -20000 : held1(VK_NUMPAD6) || held1('X') ? 20000 : 0));
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTY, (Sint16)(held1(VK_NUMPAD8) || held1('C') ? -20000 : held1(VK_NUMPAD2) || held1('V') ? 20000 : 0));
    for (auto& m : btn) SDL_SetJoystickVirtualButton(j, m.b, (held & m.x) != 0);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, (Sint16)lx);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTY, (Sint16)-ly);
    // 7 / 8: the left / right trigger, all the way (SDL reads a virtual pad's trigger from the axis' whole range:
    // -32768 is let go, 32767 all the way)
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, fg && (GetAsyncKeyState('7') & 0x8000) ? 32767 : -32768);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, run || (fg && (GetAsyncKeyState('8') & 0x8000)) ? 32767 : -32768);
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
        // the XInput pad counts as used when it is plugged in or something on it moves
        static bool xWas = false;
        bool x = r == ERROR_SUCCESS;
        if (x && (!xWas || PadUsed(st->Gamepad))) s_xActive = GetTickCount();
        xWas = x;
        bool sdl = false;
        if (g_cfg.padExtra) {
            Lock();
            if (s_sdlCacheOk && (!x || (int)(s_sdlActive - s_xActive) > 0)) {
                DWORD pk = st->dwPacketNumber; *st = s_sdlCache; st->dwPacketNumber = pk; sdl = true; r = ERROR_SUCCESS;
            }
            Unlock();
        }
        s_slot0FromSdl = sdl;
        s_slot0Synth = sdl;
        LONG style = sdl ? s_sdlStyle : 0;
        if (g_cfg.dbgPadStyle >= 1 && g_cfg.dbgPadStyle <= 3) style = g_cfg.dbgPadStyle - 1;
        if ((sdl || x) && InterlockedExchange(&g_padStyle, style) != style) Log("Button prompts: %s", style == 1 ? "PlayStation" : style == 2 ? "Nintendo" : "Xbox");
    }
    return r;
}

// ------------------------------------------------------------------ the controller's buttons (Settings > CONTROLLER)
// Each of nine buttons (A, B, X, Y, LB, RB, LT, RT, Back) can do another one's job: the game reads the button whose
// job it is, so it needs no change, and what it shows as that button's prompt is the picture of the button now
// doing it (buttons.cpp). The jobs stay a one-to-one swap, so every job keeps a button. Swap A and B (the mod's
// older setting) is the same as giving A's job to B and B's to A, and is folded into the list once it is changed.
static const WORD kMapBtn[PAD_MAPPED] = {XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
    XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER, 0, 0, XINPUT_GAMEPAD_BACK};   // 6, 7: the triggers
static const WORD kMapVk[PAD_MAPPED] = {VK_PAD_A, VK_PAD_B, VK_PAD_X, VK_PAD_Y, VK_PAD_LSHOULDER, VK_PAD_RSHOULDER,
    VK_PAD_LTRIGGER, VK_PAD_RTRIGGER, VK_PAD_BACK};
static int* MapField(int i) {
    int* f[PAD_MAPPED] = {&g_cfg.mapA, &g_cfg.mapB, &g_cfg.mapX, &g_cfg.mapY, &g_cfg.mapLB, &g_cfg.mapRB, &g_cfg.mapLT, &g_cfg.mapRT, &g_cfg.mapBack};
    return f[i];
}
void PadMap(int out[PAD_MAPPED]) {
    int seen = 0;
    for (int i = 0; i < PAD_MAPPED; ++i) {
        int v = *MapField(i);
        out[i] = v;
        if (v >= 0 && v < PAD_MAPPED) seen |= 1 << v;
    }
    if (seen != (1 << PAD_MAPPED) - 1) for (int i = 0; i < PAD_MAPPED; ++i) out[i] = i;   // not a one-to-one list: as on the pad
    if (g_cfg.swapAB) { int t = out[0]; out[0] = out[1]; out[1] = t; }
}
uint64_t PadMapKey() {
    int m[PAD_MAPPED]; PadMap(m);
    uint64_t k = 0;
    for (int i = 0; i < PAD_MAPPED; ++i) k |= (uint64_t)m[i] << (4 * i);
    return k;
}
static const uint64_t kMapIdentity = 0x876543210ull;
// Going through the buttons for one job (left / right in the menu) swaps with the button's owner as it was when
// that row was first changed, so the buttons passed on the way keep their jobs; PadMapCommit (another row is
// chosen) starts from the buttons as they are then.
static int s_origin[PAD_MAPPED], s_originGame = -1;
void PadMapCommit() { s_originGame = -1; }
void PadMapSet(int game, int pad) {
    if (game < 0 || game >= PAD_MAPPED || pad < 0 || pad >= PAD_MAPPED) return;
    if (s_originGame != game) { PadMap(s_origin); s_originGame = game; }
    int m[PAD_MAPPED];
    memcpy(m, s_origin, sizeof(m));
    for (int j = 0; j < PAD_MAPPED; ++j)
        if (m[j] == pad && j != game) { m[j] = m[game]; break; }
    m[game] = pad;
    for (int i = 0; i < PAD_MAPPED; ++i) *MapField(i) = m[i];
    g_cfg.swapAB = 0;
}
void PadMapReset() {
    for (int i = 0; i < PAD_MAPPED; ++i) *MapField(i) = i;
    g_cfg.swapAB = 0;
    s_originGame = -1;
}
// The pad as the game reads it: each of the game's buttons from the pad's button that does its job.
static void ApplyMap(XINPUT_GAMEPAD& g) {
    int m[PAD_MAPPED]; PadMap(m);
    bool same = true;
    for (int i = 0; i < PAD_MAPPED; ++i) if (m[i] != i) same = false;
    if (same) return;
    BYTE amount[PAD_MAPPED];
    for (int p = 0; p < PAD_MAPPED; ++p)
        amount[p] = p == 6 ? g.bLeftTrigger : p == 7 ? g.bRightTrigger : (g.wButtons & kMapBtn[p]) ? 255 : 0;
    WORD b = g.wButtons;
    for (int i = 0; i < PAD_MAPPED; ++i) b &= ~kMapBtn[i];
    BYTE lt = 0, rt = 0;
    for (int i = 0; i < PAD_MAPPED; ++i) {
        BYTE a = amount[m[i]];
        if (i == 6) lt = a;
        else if (i == 7) rt = a;
        else if (a > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) b |= kMapBtn[i];
    }
    if (g_cfg.dbgPadTest) {   // the triggers as the game gets them, when they are pressed or let go
        static bool was[2];
        bool now[2] = {lt > XINPUT_GAMEPAD_TRIGGER_THRESHOLD, rt > XINPUT_GAMEPAD_TRIGGER_THRESHOLD};
        for (int k = 0; k < 2; ++k)
            if (now[k] != was[k]) { was[k] = now[k]; Log("Pad test: the game's %s %s (%d)", k ? "RT" : "LT", now[k] ? "pressed" : "let go", k ? rt : lt); }
    }
    g.wButtons = b; g.bLeftTrigger = lt; g.bRightTrigger = rt;
}
// A button event of the XInput pad: the pad's button becomes the game's button whose job it does.
static void MapKeystroke(XINPUT_KEYSTROKE* ks) {
    if (!ks || PadMapKey() == kMapIdentity) return;
    int m[PAD_MAPPED]; PadMap(m);
    for (int i = 0; i < PAD_MAPPED; ++i)
        if (ks->VirtualKey == kMapVk[m[i]]) { ks->VirtualKey = kMapVk[i]; return; }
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
    for (auto& p : s_pads) s += p.name + " (through SDL, " + StyleName(p.style) + " buttons)\n";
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
    DWORD r = r_GetKeystroke ? r_GetKeystroke(idx, reserved, ks) : ERROR_DEVICE_NOT_CONNECTED;
    if (r == ERROR_SUCCESS) MapKeystroke(ks);
    return r;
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
    if (abs(g.sThumbRX) > 9000 || abs(g.sThumbRY) > 9000) g_lastStick = GetTickCount();
    if (idx == 0) {
        WORD hide = ComboUpdate(g.wButtons);
        if (s_closeLock) { s_closeLock &= g.wButtons; hide |= s_closeLock; }
        g.wButtons &= ~hide;
        if (GetTickCount() < s_replayUntil) g.wButtons |= s_replayBtn;
    }
    if (g_menuOpen) {
        memset(&g, 0, sizeof(g));
    } else {
        ApplyMap(g);
        if (g_cfg.deadzoneL > 0) Stick(g.sThumbLX, g.sThumbLY, g_cfg.deadzoneL, 1.f, 1.f, false, false);
        if (g_cfg.deadzoneR > 0 || g_cfg.camSensX != 1.f || g_cfg.camSensY != 1.f || g_cfg.stickCurve != 1.f || g_cfg.invertX || g_cfg.invertY) {
            SHORT x = g.sThumbRX, y = g.sThumbRY;
            Stick(x, y, g_cfg.deadzoneR, 1.f, g_cfg.stickCurve, g_cfg.invertX != 0, g_cfg.invertY != 0);
            // above 100% the stick stays as it is and the cameras themselves turn faster (camera.cpp, StickApply)
            g.sThumbRX = Clamp16(x * std::min(g_cfg.camSensX, 1.f));
            g.sThumbRY = Clamp16(y * std::min(g_cfg.camSensY, 1.f));
        }
    }
    if (idx == 0) {
        if (s_slot0Synth) KeyEvents(g);
        else { s_keyHead = s_keyTail = 0; s_keyPrevBtn = 0; s_keyPrevLT = s_keyPrevRT = false; }
    }
    if (g_cfg.dbgPadTest && idx == 0) {
        static int qx = 0, qy = 0, n = 0; int x = g.sThumbRX / 4096, y = g.sThumbRY / 4096;
        if ((x != qx || y != qy) && n < 300) { ++n; qx = x; qy = y; Log("Pad test: the game's right stick %d %d", g.sThumbRX, g.sThumbRY); }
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
    } else if (SUCCEEDED(hr) && inout && od && DevType(d) == 1 && (g_cfg.dbgVirtualPad || g_cfg.dbgPadTest)) {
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
