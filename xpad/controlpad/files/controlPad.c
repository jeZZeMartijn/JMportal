/* ControlPad: houd Windows ingedrukt en veeg over de touchpad.
   Bouwen: gcc controlpad.c -O2 -municode -mwindows -static -o ControlPad.exe -lhid -lole32 -loleaut32 -lwbemuuid -lcomctl32 -lgdi32

   Linker strook = volume, rechter strook = helderheid.
   Touchpad-parsing gebaseerd op TrackpadNumpad / emoacht/RawInput.Touchpad. */
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <objbase.h>
#include <oleauto.h>
#include <servprov.h>
#include <shellapi.h>
#include <commctrl.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <wbemidl.h>
#include <hidusage.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#define MAX_FINGERS 10
#define LIFT_MS 120
#define MY_TAG ((ULONG_PTR)0x43504144)   /* markeert eigen toetsaanslagen */
#define WM_TRAY (WM_APP + 1)
#define WM_BRIGHT (WM_APP + 2)
enum { SIDE_NONE, SIDE_VOLUME, SIDE_BRIGHT };
enum { ID_ENABLED = 100, ID_VOL, ID_BRI, ID_WIDTH, ID_SPEED, ID_OPEN, ID_QUIT, ID_REL, ID_ABS, ID_PADMODE, ID_EDIT, ID_LABEL, ID_GRID, ID_CLEAR };
enum { PAD_OFF, PAD_WIN, PAD_ALWAYS };
#define MAX_ZONES 64
#define TAP_MS 350
#define TAP_MOVE 0.04f
typedef struct { float x, y, w, h; WCHAR label[24]; } Zone;

typedef struct { BOOL used, engaged; int id, side, target; float x, y, rest; ULONGLONG seen, start; float sx, sy; BOOL tap; } Finger;

static Finger fingers[MAX_FINGERS];
static HWND hwnd, hStatus, hEnabled, hVolText, hVol, hBriText, hBri, hWidthText, hWidth, hSpeedText, hSpeed, hLog;
static HHOOK keyHook, mouseHook;
static BOOL enabled = TRUE, winHeld = FALSE, winUsed = FALSE;
static int stripPct = 6, speedPct = 100;
static BOOL absoluteMode = FALSE;
static ULONGLONG blockClickUntil = 0;
static Zone zones[MAX_ZONES];
static int zoneCount = 0, padMode = PAD_WIN, selected = -1, dragMode = 0; /* 1 nieuw, 2 verplaats, 3 grootte */
static BOOL editMode = FALSE;
static float dragX, dragY;
static Zone dragStart;
static HWND hPadMode, hEdit, hLabel;
static double scale = 1.0;
static RECT padRect;
static WCHAR iniPath[MAX_PATH];
static HFONT font;

#define S(v) ((int)((v) * scale))

static void AddLog(const WCHAR *text) {
    WCHAR line[200]; SYSTEMTIME t; GetLocalTime(&t);
    swprintf(line, 200, L"%02d:%02d:%02d  %ls", t.wHour, t.wMinute, t.wSecond, text);
    SendMessageW(hLog, LB_INSERTSTRING, 0, (LPARAM)line);
    if (SendMessageW(hLog, LB_GETCOUNT, 0, 0) > 100) SendMessageW(hLog, LB_DELETESTRING, 100, 0);
}

/* ---------------- Volume (Core Audio, voor uitlezen en schuif) ---------------- */
static IAudioEndpointVolume *OpenEndpoint(void) {
    IMMDeviceEnumerator *en = NULL; IMMDevice *dev = NULL; IAudioEndpointVolume *ep = NULL;
    if (FAILED(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)&en))) return NULL;
    if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eMultimedia, &dev))) {
        IMMDevice_Activate(dev, &IID_IAudioEndpointVolume, CLSCTX_ALL, NULL, (void **)&ep);
        IMMDevice_Release(dev);
    }
    IMMDeviceEnumerator_Release(en);
    return ep;
}

static int GetVolume(void) {
    IAudioEndpointVolume *ep = OpenEndpoint(); float level = 0;
    if (!ep) return -1;
    IAudioEndpointVolume_GetMasterVolumeLevelScalar(ep, &level);
    IAudioEndpointVolume_Release(ep);
    return (int)(level * 100 + 0.5f);
}

static void SetVolume(int value) {
    IAudioEndpointVolume *ep = OpenEndpoint();
    if (!ep) return;
    IAudioEndpointVolume_SetMasterVolumeLevelScalar(ep, value / 100.0f, NULL);
    IAudioEndpointVolume_Release(ep);
}

/* Zelfde weg als de volumetoetsen, dus met het echte Windows-venster. 1 stap = 2%. */
static void VolumeSteps(int steps) {
    int cmd = steps > 0 ? APPCOMMAND_VOLUME_UP : APPCOMMAND_VOLUME_DOWN;
    for (int i = 0; i < abs(steps); i++)
        SendMessageW(hwnd, WM_APPCOMMAND, (WPARAM)hwnd, MAKELPARAM(0, cmd));
}

/* Absoluut: exacte waarde zetten en toch het Windows-venster tonen. */
static void VolumeTo(int target) {
    int dir = target >= 50 ? 1 : -1;
    SetVolume(target - 2 * dir);
    VolumeSteps(dir);
    SetVolume(target);
}

/* ---------------- Helderheidsvenster van Windows (niet gedocumenteerd) -------- */
static void ShowBrightnessFlyout(void) {
    static const GUID clsidShell = {0xC2F03A33,0x21F5,0x47FA,{0xB4,0xBB,0x15,0x63,0x62,0xA2,0xF2,0x39}};
    static const GUID iidFlyout = {0x41f9d2fb,0x7834,0x4ab6,{0x8b,0x1b,0x73,0xe7,0x40,0x64,0xb4,0x65}};
    typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOW *);
    OSVERSIONINFOW os = { sizeof os };
    RtlGetVersionFn getVersion = (RtlGetVersionFn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    if (getVersion) getVersion(&os);
    BOOL win11 = os.dwBuildNumber >= 22000;

    HWND host = FindWindowW(L"NativeHWNDHost", L"");
    if (!host) { /* laat de shell het venster aanmaken */
        IServiceProvider *sp = NULL; IUnknown *flyout = NULL;
        if (SUCCEEDED(CoCreateInstance(&clsidShell, NULL, CLSCTX_LOCAL_SERVER, &IID_IServiceProvider, (void **)&sp))) {
            if (SUCCEEDED(IServiceProvider_QueryService(sp, &iidFlyout, &iidFlyout, (void **)&flyout))) {
                typedef HRESULT (STDMETHODCALLTYPE *ShowFn)(IUnknown *, int, UINT);
                ShowFn show = (ShowFn)(*(void ***)flyout)[3];
                show(flyout, win11 ? 3 : 0, 0);
                IUnknown_Release(flyout);
            }
            IServiceProvider_Release(sp);
        }
        host = FindWindowW(L"NativeHWNDHost", L"");
    }
    if (host) PostMessageW(host, RegisterWindowMessageW(L"SHELLHOOK"), win11 ? 0x38 : 0x37, 0);
}

/* ---------------- Helderheid (WMI op eigen thread, want traag) ---------------- */
static CRITICAL_SECTION brightLock;
static HANDLE brightEvent;
static int brightDelta = 0, brightAbs = -1;

static void RequestBrightness(int delta, int absolute) {
    EnterCriticalSection(&brightLock);
    if (absolute >= 0) { brightAbs = absolute; brightDelta = 0; } else brightDelta += delta;
    LeaveCriticalSection(&brightLock);
    SetEvent(brightEvent);
}

static IWbemClassObject *FirstObject(IWbemServices *svc, const WCHAR *cls) {
    WCHAR q[100]; swprintf(q, 100, L"SELECT * FROM %ls", cls);
    BSTR lang = SysAllocString(L"WQL"), query = SysAllocString(q);
    IEnumWbemClassObject *en = NULL; IWbemClassObject *obj = NULL; ULONG n = 0;
    if (SUCCEEDED(IWbemServices_ExecQuery(svc, lang, query, WBEM_FLAG_FORWARD_ONLY, NULL, &en))) {
        IEnumWbemClassObject_Next(en, WBEM_INFINITE, 1, &obj, &n);
        IEnumWbemClassObject_Release(en);
    }
    SysFreeString(lang); SysFreeString(query);
    return n ? obj : NULL;
}

static int ReadBrightness(IWbemServices *svc) {
    IWbemClassObject *o = FirstObject(svc, L"WmiMonitorBrightness");
    int value = -1; VARIANT v; VariantInit(&v);
    if (!o) return -1;
    if (SUCCEEDED(IWbemClassObject_Get(o, L"CurrentBrightness", 0, &v, NULL, NULL)) && v.vt == VT_UI1) value = v.bVal;
    VariantClear(&v); IWbemClassObject_Release(o);
    return value;
}

static void WriteBrightness(IWbemServices *svc, int value) {
    IWbemClassObject *inst = FirstObject(svc, L"WmiMonitorBrightnessMethods"), *cls = NULL, *sig = NULL, *params = NULL;
    BSTR className = SysAllocString(L"WmiMonitorBrightnessMethods"), method = SysAllocString(L"WmiSetBrightness");
    VARIANT path, v; VariantInit(&path); VariantInit(&v);
    if (inst
        && SUCCEEDED(IWbemClassObject_Get(inst, L"__PATH", 0, &path, NULL, NULL))
        && SUCCEEDED(IWbemServices_GetObject(svc, className, 0, NULL, &cls, NULL))
        && SUCCEEDED(IWbemClassObject_GetMethod(cls, method, 0, &sig, NULL))
        && SUCCEEDED(IWbemClassObject_SpawnInstance(sig, 0, &params))) {
        v.vt = VT_I4; v.lVal = 0;               IWbemClassObject_Put(params, L"Timeout", 0, &v, 0);
        v.vt = VT_UI1; v.bVal = (BYTE)value;    IWbemClassObject_Put(params, L"Brightness", 0, &v, 0);
        IWbemServices_ExecMethod(svc, path.bstrVal, method, 0, NULL, params, NULL, NULL);
    }
    VariantClear(&path);
    if (params) IWbemClassObject_Release(params);
    if (sig) IWbemClassObject_Release(sig);
    if (cls) IWbemClassObject_Release(cls);
    if (inst) IWbemClassObject_Release(inst);
    SysFreeString(className); SysFreeString(method);
}

static DWORD WINAPI BrightnessThread(LPVOID unused) {
    (void)unused;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IWbemLocator *loc = NULL; IWbemServices *svc = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER, &IID_IWbemLocator, (void **)&loc))) {
        BSTR ns = SysAllocString(L"ROOT\\WMI");
        if (SUCCEEDED(IWbemLocator_ConnectServer(loc, ns, NULL, NULL, NULL, 0, NULL, NULL, &svc)))
            CoSetProxyBlanket((IUnknown *)svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL,
                              RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
        SysFreeString(ns);
    }
    while (WaitForSingleObject(brightEvent, INFINITE) == WAIT_OBJECT_0) {
        EnterCriticalSection(&brightLock);
        int delta = brightDelta, absolute = brightAbs;
        brightDelta = 0; brightAbs = -1;
        LeaveCriticalSection(&brightLock);

        BOOL byUser = delta != 0 || absolute >= 0;
        int current = svc ? ReadBrightness(svc) : -1;
        if (current >= 0 && byUser) {
            current = (absolute >= 0 ? absolute : current) + delta;
            current = current < 0 ? 0 : current > 100 ? 100 : current;
            WriteBrightness(svc, current);
        }
        PostMessageW(hwnd, WM_BRIGHT, (WPARAM)current, byUser);
    }
    return 0;
}

/* ---------------- Windows-toets en muis ---------------- */
static BOOL WinActive(void) {
    return winHeld && ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000);
}

static INPUT Key(WORD vk, DWORD flags) {
    INPUT in = {0};
    in.type = INPUT_KEYBOARD; in.ki.wVk = vk; in.ki.dwFlags = flags; in.ki.dwExtraInfo = MY_TAG;
    return in;
}

static LRESULT CALLBACK KeyProc(int code, WPARAM wp, LPARAM lp) {
    const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)lp;
    if (code == HC_ACTION && k->dwExtraInfo != MY_TAG && (k->vkCode == VK_LWIN || k->vkCode == VK_RWIN)) {
        if (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN) {
            if (!winHeld) { winHeld = TRUE; winUsed = FALSE; }
        } else {
            winHeld = FALSE;
            if (winUsed) {
                /* Loslaten vervangen door Ctrl-tik + loslaten: dan blijft het Startmenu dicht. */
                INPUT in[3] = { Key(VK_LCONTROL, 0), Key(VK_LCONTROL, KEYEVENTF_KEYUP),
                                Key((WORD)k->vkCode, KEYEVENTF_KEYUP | KEYEVENTF_EXTENDEDKEY) };
                winUsed = FALSE;
                if (SendInput(3, in, sizeof(INPUT)) == 3) return 1;
            }
        }
    }
    return CallNextHookEx(NULL, code, wp, lp);
}

/* ---------------- Numpadzones ---------------- */
static int ZoneAt(float x, float y) {
    for (int i = zoneCount - 1; i >= 0; i--)
        if (x >= zones[i].x && x <= zones[i].x + zones[i].w && y >= zones[i].y && y <= zones[i].y + zones[i].h) return i;
    return -1;
}

static void SendVk(WORD vk, BOOL shift) {
    INPUT in[4]; int n = 0;
    DWORD ext = (vk >= VK_PRIOR && vk <= VK_DOWN) || vk == VK_DELETE ? KEYEVENTF_EXTENDEDKEY : 0;
    if (shift) in[n++] = Key(VK_SHIFT, 0);
    in[n++] = Key(vk, ext);
    in[n++] = Key(vk, ext | KEYEVENTF_KEYUP);
    if (shift) in[n++] = Key(VK_SHIFT, KEYEVENTF_KEYUP);
    SendInput(n, in, sizeof(INPUT));
}

static void SendLabel(const WCHAR *label) {
    static const struct { const WCHAR *name; WORD vk; } named[] = {
        {L"Enter", VK_RETURN}, {L"Backspace", VK_BACK}, {L"Tab", VK_TAB}, {L"Space", VK_SPACE},
        {L"Left", VK_LEFT}, {L"Right", VK_RIGHT}, {L"Up", VK_UP}, {L"Down", VK_DOWN},
        {L"Delete", VK_DELETE}, {L"Escape", VK_ESCAPE} };
    /* Met Windows ingedrukt zou "1" Win+1 worden: Windows heel even loslaten. */
    WORD win = (GetAsyncKeyState(VK_LWIN) & 0x8000) ? VK_LWIN : (GetAsyncKeyState(VK_RWIN) & 0x8000) ? VK_RWIN : 0;
    if (win) {
        INPUT up[3] = { Key(VK_LCONTROL, 0), Key(VK_LCONTROL, KEYEVENTF_KEYUP),
                        Key(win, KEYEVENTF_KEYUP | KEYEVENTF_EXTENDEDKEY) };
        SendInput(3, up, sizeof(INPUT));
    }
    BOOL done = FALSE;
    for (size_t i = 0; i < sizeof named / sizeof named[0] && !done; i++)
        if (!_wcsicmp(label, named[i].name)) { SendVk(named[i].vk, FALSE); done = TRUE; }
    for (const WCHAR *c = label; !done && *c; c++) {
        SHORT scan = VkKeyScanW(*c);
        if (scan != -1) SendVk(scan & 0xFF, (scan & 0x100) != 0);
    }
    if (win) { INPUT down = Key(win, KEYEVENTF_EXTENDEDKEY); SendInput(1, &down, sizeof(INPUT)); }
}

static void Release(Finger *f) {
    f->used = FALSE;
    if (!f->tap || !enabled || editMode || f->seen - f->start > TAP_MS) return;
    int z = ZoneAt(f->sx, f->sy);
    if (z < 0 || !zones[z].label[0]) return;
    blockClickUntil = GetTickCount64() + 300;
    SendLabel(zones[z].label);
    WCHAR t[60]; swprintf(t, 60, L"Toets %ls", zones[z].label); AddLog(t);
}

static void SaveZones(void) {
    WCHAR key[16], v[100];
    WritePrivateProfileStringW(L"zones", NULL, NULL, iniPath);
    swprintf(v, 100, L"%d", zoneCount); WritePrivateProfileStringW(L"zones", L"aantal", v, iniPath);
    for (int i = 0; i < zoneCount; i++) {
        swprintf(key, 16, L"z%d", i);
        swprintf(v, 100, L"%d %d %d %d %ls", (int)(zones[i].x * 1000), (int)(zones[i].y * 1000),
                 (int)(zones[i].w * 1000), (int)(zones[i].h * 1000), zones[i].label);
        WritePrivateProfileStringW(L"zones", key, v, iniPath);
    }
}

static void DefaultGrid(void) {
    static const WCHAR *labels[12] = { L"7", L"8", L"9", L"4", L"5", L"6", L"1", L"2", L"3", L"0", L".", L"Enter" };
    zoneCount = 12; selected = -1;
    for (int i = 0; i < 12; i++) {
        Zone z = { 0.20f + (i % 3) * 0.205f, 0.04f + (i / 3) * 0.235f, 0.19f, 0.215f, L"" };
        wcscpy(z.label, labels[i]);
        zones[i] = z;
    }
}

static void LoadZones(void) {
    int n = GetPrivateProfileIntW(L"zones", L"aantal", -1, iniPath);
    if (n < 0) { DefaultGrid(); return; }
    WCHAR key[16], v[100];
    for (int i = 0; i < n && zoneCount < MAX_ZONES; i++) {
        int x, y, w, h; Zone z = {0};
        swprintf(key, 16, L"z%d", i);
        GetPrivateProfileStringW(L"zones", key, L"", v, 100, iniPath);
        if (swscanf(v, L"%d %d %d %d %23ls", &x, &y, &w, &h, z.label) < 4) continue;
        z.x = x / 1000.0f; z.y = y / 1000.0f; z.w = w / 1000.0f; z.h = h / 1000.0f;
        zones[zoneCount++] = z;
    }
}

static float Clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Muisbewerking van zones in de tekening. button: 0 beweeg, 1 links neer, 2 links op, 3 rechts */
static void EditZones(int button, int px, int py) {
    float w = (float)(padRect.right - padRect.left), h = (float)(padRect.bottom - padRect.top);
    float x = Clamp((px - padRect.left) / w, 0, 1), y = Clamp((py - padRect.top) / h, 0, 1);
    POINT p = { px, py };
    if (!editMode) return;
    if (button == 3 && PtInRect(&padRect, p)) {
        int z = ZoneAt(x, y);
        if (z < 0) return;
        memmove(&zones[z], &zones[z + 1], (zoneCount - z - 1) * sizeof zones[0]);
        zoneCount--; selected = -1; SaveZones();
    } else if (button == 1 && PtInRect(&padRect, p)) {
        SetFocus(hwnd);
        selected = ZoneAt(x, y);
        if (selected < 0) {
            if (zoneCount >= MAX_ZONES) return;
            Zone z = { x, y, 0, 0, L"" };
            zones[selected = zoneCount++] = z;
            dragMode = 1;
        } else {
            Zone *z = &zones[selected];
            dragMode = (z->x + z->w - x) * w < S(14) && (z->y + z->h - y) * h < S(14) ? 3 : 2;
        }
        dragX = x; dragY = y; dragStart = zones[selected];
        SetWindowTextW(hLabel, zones[selected].label);
        SetCapture(hwnd);
    } else if (dragMode && selected >= 0) {
        Zone *z = &zones[selected];
        if (dragMode == 1) {
            z->x = x < dragX ? x : dragX; z->y = y < dragY ? y : dragY;
            z->w = x < dragX ? dragX - x : x - dragX; z->h = y < dragY ? dragY - y : y - dragY;
        } else if (dragMode == 2) {
            z->x = Clamp(dragStart.x + x - dragX, 0, 1 - z->w);
            z->y = Clamp(dragStart.y + y - dragY, 0, 1 - z->h);
        } else {
            z->w = Clamp(dragStart.w + x - dragX, 0.06f, 1 - z->x);
            z->h = Clamp(dragStart.h + y - dragY, 0.06f, 1 - z->y);
        }
        if (button == 2) {
            if (z->w < 0.04f || z->h < 0.04f) { zoneCount--; selected = -1; }   /* alleen een klik */
            dragMode = 0; ReleaseCapture(); SaveZones();
        }
    }
    InvalidateRect(hwnd, &padRect, FALSE);
}

static BOOL StripFingerDown(void) {
    for (int i = 0; i < MAX_FINGERS; i++)
        if (fingers[i].used && fingers[i].side != SIDE_NONE) return TRUE;
    return FALSE;
}

static LRESULT CALLBACK MouseProc(int code, WPARAM wp, LPARAM lp) {
    /* een tik geeft de klik pas na het loslaten: die ook tegenhouden */
    if (code == HC_ACTION && (wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN) && GetTickCount64() < blockClickUntil)
        return 1;
    if (code == HC_ACTION && (wp == WM_MOUSEMOVE || wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN)
        && enabled && StripFingerDown() && WinActive())
        return 1;
    return CallNextHookEx(NULL, code, wp, lp);
}

/* ---------------- Vingers ---------------- */
static Finger *FindFinger(int id) {
    for (int i = 0; i < MAX_FINGERS; i++)
        if (fingers[i].used && fingers[i].id == id) return &fingers[i];
    return NULL;
}

static void RemoveLifted(void) {
    ULONGLONG now = GetTickCount64();
    for (int i = 0; i < MAX_FINGERS; i++)
        if (fingers[i].used && now - fingers[i].seen > LIFT_MS) Release(&fingers[i]);
}

static void Touch(int id, float x, float y) {
    Finger *f = FindFinger(id);
    if (!f) {
        for (int i = 0; i < MAX_FINGERS && !f; i++) if (!fingers[i].used) f = &fingers[i];
        if (!f) return;
        float strip = stripPct / 100.0f;
        ZeroMemory(f, sizeof *f);
        f->used = TRUE; f->id = id; f->y = y;
        /* alleen de plek waar de vinger neerkomt bepaalt de strook */
        f->side = x <= strip ? SIDE_VOLUME : x >= 1 - strip ? SIDE_BRIGHT : SIDE_NONE;
        f->sx = x; f->sy = y; f->start = GetTickCount64();
        f->tap = f->side == SIDE_NONE && (padMode == PAD_ALWAYS || (padMode == PAD_WIN && WinActive()));
        if (f->tap && padMode == PAD_WIN && ZoneAt(x, y) >= 0) winUsed = TRUE;
    }
    float dy = f->y - y;
    f->x = x; f->y = y; f->seen = GetTickCount64();

    if (fabsf(x - f->sx) > TAP_MOVE || fabsf(y - f->sy) > TAP_MOVE) f->tap = FALSE;
    if (f->side == SIDE_NONE) return;
    if (!enabled || !WinActive()) { f->engaged = FALSE; f->rest = 0; return; }
    BOOL first = !f->engaged;
    if (first) { f->engaged = TRUE; f->target = -1; winUsed = TRUE; }
    blockClickUntil = f->seen + 300;

    if (absoluteMode) {
        /* bovenste en onderste 6% tellen als 100 en 0 */
        int target = (int)((0.94f - y) / 0.88f * 100 + 0.5f);
        target = target < 0 ? 0 : target > 100 ? 100 : target;
        if (target == f->target) return;
        f->target = target;
        if (f->side == SIDE_VOLUME) {
            VolumeTo(target);
            WCHAR t[40]; swprintf(t, 40, L"Volume %d%%", target); AddLog(t);
        } else {
            RequestBrightness(0, target);
        }
        return;
    }
    if (first) return;

    f->rest += dy * speedPct;
    if (f->side == SIDE_VOLUME) {
        int steps = (int)(f->rest / 2);
        if (!steps) return;
        f->rest -= steps * 2;
        VolumeSteps(steps);
        WCHAR t[40]; swprintf(t, 40, L"Volume %d%%", GetVolume()); AddLog(t);
    } else {
        int step = (int)f->rest;
        if (!step) return;
        f->rest -= step;
        RequestBrightness(step, -1);
    }
}

/* ---------------- HID ---------------- */
static int CompareUsh(const void *a, const void *b) { return *(const USHORT *)a - *(const USHORT *)b; }

static void ParseReport(PHIDP_PREPARSED_DATA pre, const HIDP_VALUE_CAPS *vc, USHORT n, PCHAR rep, ULONG len) {
    USHORT links[32]; int nl = 0; LONG maxX = 0, maxY = 0; ULONG count = 0;
    for (USHORT i = 0; i < n; i++) {
        USHORT usage = vc[i].IsRange ? vc[i].Range.UsageMin : vc[i].NotRange.Usage;
        if (vc[i].UsagePage == 0x01 && usage == 0x30) maxX = vc[i].LogicalMax;
        if (vc[i].UsagePage == 0x01 && usage == 0x31) maxY = vc[i].LogicalMax;
        if (vc[i].UsagePage == 0x0D && usage == 0x51 && nl < 32) links[nl++] = vc[i].LinkCollection;
    }
    if (maxX <= 0 || maxY <= 0) return;
    qsort(links, nl, sizeof links[0], CompareUsh);
    HidP_GetUsageValue(HidP_Input, 0x0D, 0, 0x54, &count, pre, rep, len);

    USAGE pressed[8]; ULONG np = 8;
    BOOL click = HidP_GetUsages(HidP_Input, 0x09, 0, pressed, &np, pre, rep, len) == HIDP_STATUS_SUCCESS && np > 0;

    for (int i = 0; i < nl; i++) {
        if (count && (ULONG)i >= count) break;
        ULONG id, x, y; USAGE on[16]; ULONG non = 16; BOOL tip = FALSE;
        if (HidP_GetUsageValue(HidP_Input, 0x0D, links[i], 0x51, &id, pre, rep, len) != HIDP_STATUS_SUCCESS) continue;
        if (HidP_GetUsages(HidP_Input, 0x0D, links[i], on, &non, pre, rep, len) == HIDP_STATUS_SUCCESS)
            for (ULONG u = 0; u < non; u++) if (on[u] == 0x42) tip = TRUE;
        if (!tip) { Finger *f = count ? FindFinger((int)id) : NULL; if (f) Release(f); continue; }
        if (HidP_GetUsageValue(HidP_Input, 0x01, links[i], 0x30, &x, pre, rep, len) != HIDP_STATUS_SUCCESS) continue;
        if (HidP_GetUsageValue(HidP_Input, 0x01, links[i], 0x31, &y, pre, rep, len) != HIDP_STATUS_SUCCESS) continue;
        Touch((int)id, (float)x / maxX, (float)y / maxY);
        if (click) { Finger *f = FindFinger((int)id); if (f) f->tap = FALSE; }
    }
}

static void HandleRawInput(HRAWINPUT handle) {
    UINT size = 0, preSize = 0;
    GetRawInputData(handle, RID_INPUT, NULL, &size, sizeof(RAWINPUTHEADER));
    if (!size) return;
    RAWINPUT *raw = malloc(size);
    if (!raw) return;
    if (GetRawInputData(handle, RID_INPUT, raw, &size, sizeof(RAWINPUTHEADER)) == size && raw->header.dwType == RIM_TYPEHID) {
        GetRawInputDeviceInfoW(raw->header.hDevice, RIDI_PREPARSEDDATA, NULL, &preSize);
        PHIDP_PREPARSED_DATA pre = preSize ? malloc(preSize) : NULL;
        HIDP_CAPS caps;
        if (pre && GetRawInputDeviceInfoW(raw->header.hDevice, RIDI_PREPARSEDDATA, pre, &preSize) != (UINT)-1
            && HidP_GetCaps(pre, &caps) == HIDP_STATUS_SUCCESS && caps.NumberInputValueCaps) {
            USHORT n = caps.NumberInputValueCaps;
            HIDP_VALUE_CAPS *vc = malloc(n * sizeof *vc);
            if (vc && HidP_GetValueCaps(HidP_Input, vc, &n, pre) == HIDP_STATUS_SUCCESS) {
                RemoveLifted();
                for (DWORD r = 0; r < raw->data.hid.dwCount; r++)
                    ParseReport(pre, vc, n, (PCHAR)raw->data.hid.bRawData + r * raw->data.hid.dwSizeHid, raw->data.hid.dwSizeHid);
            }
            free(vc);
        }
        free(pre);
    }
    free(raw);
}

/* ---------------- Venster ---------------- */
static HWND Make(const WCHAR *cls, const WCHAR *text, DWORD style, int x, int y, int w, int h, int id) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h),
                             hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);
    return c;
}

static HWND Slider(int y, int id, int min, int max, int value) {
    HWND s = Make(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS, 12, y, 440, 28, id);
    SendMessageW(s, TBM_SETRANGE, TRUE, MAKELPARAM(min, max));
    SendMessageW(s, TBM_SETPOS, TRUE, value);
    return s;
}

static void UpdateLabels(void) {
    WCHAR t[60];
    swprintf(t, 60, L"Strookbreedte: %d%%", stripPct); SetWindowTextW(hWidthText, t);
    if (absoluteMode) swprintf(t, 60, L"Gevoeligheid: niet gebruikt bij absoluut");
    else swprintf(t, 60, L"Gevoeligheid: %d%%", speedPct);
    SetWindowTextW(hSpeedText, t);
    EnableWindow(hSpeed, !absoluteMode);
}

static void UpdateVolumeControls(void) {
    WCHAR t[60]; int v = GetVolume();
    if (v < 0) swprintf(t, 60, L"Volume: geen audio-apparaat");
    else swprintf(t, 60, L"Volume: %d%%", v);
    SetWindowTextW(hVolText, t);
    EnableWindow(hVol, v >= 0);
    if (v >= 0 && GetCapture() != hVol) SendMessageW(hVol, TBM_SETPOS, TRUE, v);
}

static void Paint(HDC dc) {
    HDC mem = CreateCompatibleDC(dc);
    int w = padRect.right - padRect.left, h = padRect.bottom - padRect.top;
    HBITMAP bmp = CreateCompatibleBitmap(dc, w, h), old = SelectObject(mem, bmp);
    RECT all = {0, 0, w, h}, left = {0, 0, w * stripPct / 100, h}, right = {w - w * stripPct / 100, 0, w, h};
    HBRUSH blue = CreateSolidBrush(RGB(210, 232, 255)), orange = CreateSolidBrush(RGB(255, 235, 200));
    HBRUSH green = CreateSolidBrush(RGB(46, 139, 87)), gray = CreateSolidBrush(RGB(128, 128, 128));
    FillRect(mem, &all, GetStockObject(WHITE_BRUSH));
    FillRect(mem, &left, blue); FillRect(mem, &right, orange);
    FrameRect(mem, &all, gray);
    SelectObject(mem, font); SetBkMode(mem, TRANSPARENT);
    TextOutW(mem, S(4), S(4), L"Volume", 6);
    SetTextAlign(mem, TA_RIGHT); TextOutW(mem, w - S(4), S(4), L"Licht", 5);
    SetTextAlign(mem, TA_LEFT);
    if (padMode != PAD_OFF || editMode) {
        HBRUSH dark = CreateSolidBrush(RGB(170, 170, 170)), hi = CreateSolidBrush(RGB(30, 144, 255));
        for (int i = 0; i < zoneCount; i++) {
            RECT z = { (int)(zones[i].x * w), (int)(zones[i].y * h),
                       (int)((zones[i].x + zones[i].w) * w), (int)((zones[i].y + zones[i].h) * h) };
            FrameRect(mem, &z, editMode && i == selected ? hi : dark);
            DrawTextW(mem, zones[i].label, -1, &z, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            if (editMode) { RECT grip = { z.right - S(8), z.bottom - S(8), z.right, z.bottom }; FillRect(mem, &grip, hi); }
        }
        DeleteObject(dark); DeleteObject(hi);
    }
    SelectObject(mem, GetStockObject(NULL_PEN));
    for (int i = 0; i < MAX_FINGERS; i++) {
        if (!fingers[i].used) continue;
        int x = (int)(fingers[i].x * w), y = (int)(fingers[i].y * h);
        SelectObject(mem, fingers[i].engaged ? green : gray);
        Ellipse(mem, x - S(12), y - S(12), x + S(12), y + S(12));
    }
    BitBlt(dc, padRect.left, padRect.top, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp); DeleteObject(blue); DeleteObject(orange); DeleteObject(green); DeleteObject(gray);
    DeleteDC(mem);
}

static void Tray(DWORD action) {
    NOTIFYICONDATAW n = { sizeof n };
    n.hWnd = hwnd; n.uID = 1; n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    n.uCallbackMessage = WM_TRAY; n.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wcscpy(n.szTip, L"ControlPad");
    Shell_NotifyIconW(action, &n);
}

static void Open(void) { ShowWindow(hwnd, SW_RESTORE); SetForegroundWindow(hwnd); UpdateVolumeControls(); RequestBrightness(0, -1); }

static void SaveSettings(void) {
    WCHAR t[16];
    swprintf(t, 16, L"%d", stripPct); WritePrivateProfileStringW(L"ControlPad", L"strook", t, iniPath);
    swprintf(t, 16, L"%d", speedPct); WritePrivateProfileStringW(L"ControlPad", L"gevoeligheid", t, iniPath);
    WritePrivateProfileStringW(L"ControlPad", L"absoluut", absoluteMode ? L"1" : L"0", iniPath);
    swprintf(t, 16, L"%d", padMode); WritePrivateProfileStringW(L"ControlPad", L"numpad", t, iniPath);
}

static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    static UINT taskbarCreated;
    static int ticks;
    if (taskbarCreated && msg == taskbarCreated) { Tray(NIM_ADD); return 0; }
    switch (msg) {
    case WM_CREATE:
        taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
        return 0;
    case WM_INPUT:
        HandleRawInput((HRAWINPUT)lp);
        break;
    case WM_TIMER:
        RemoveLifted();
        if (!IsWindowVisible(h)) return 0;
        {
            static int last = -1; int now = WinActive() ? 1 : 0;
            if (now != last) { SetWindowTextW(hStatus, now ? L"Windows-toets: ingedrukt, vegen werkt" : L"Windows-toets: los"); last = now; }
        }
        InvalidateRect(h, &padRect, FALSE);
        if (++ticks % 16 == 0) UpdateVolumeControls();
        if (ticks % 100 == 0) RequestBrightness(0, -1);
        return 0;
    case WM_BRIGHT: {
        int v = (int)wp; WCHAR t[60];
        if (v < 0) swprintf(t, 60, L"Helderheid: niet ondersteund");
        else swprintf(t, 60, L"Helderheid: %d%%", v);
        SetWindowTextW(hBriText, t);
        EnableWindow(hBri, v >= 0);
        if (v >= 0 && GetCapture() != hBri) SendMessageW(hBri, TBM_SETPOS, TRUE, v);
        if (lp) { AddLog(t); if (v >= 0) ShowBrightnessFlyout(); }
        return 0;
    }
    case WM_LBUTTONDOWN: EditZones(1, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_LBUTTONUP:   EditZones(2, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_MOUSEMOVE:   if (dragMode) EditZones(0, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_RBUTTONDOWN: EditZones(3, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_HSCROLL: {
        HWND s = (HWND)lp; int v = (int)SendMessageW(s, TBM_GETPOS, 0, 0);
        if (s == hVol) { SetVolume(v); UpdateVolumeControls(); }
        else if (s == hBri) RequestBrightness(0, v);
        else if (s == hWidth) stripPct = v;
        else if (s == hSpeed) speedPct = v;
        UpdateLabels();
        if (s == hWidth || s == hSpeed) SaveSettings();
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == ID_ENABLED) enabled = Button_GetCheck(hEnabled) == BST_CHECKED;
        else if (LOWORD(wp) == ID_REL || LOWORD(wp) == ID_ABS) {
            absoluteMode = LOWORD(wp) == ID_ABS;
            UpdateLabels();
            SaveSettings();
        }
        else if (LOWORD(wp) == ID_PADMODE && HIWORD(wp) == CBN_SELCHANGE) {
            padMode = (int)SendMessageW(hPadMode, CB_GETCURSEL, 0, 0);
            SaveSettings(); InvalidateRect(h, &padRect, FALSE);
        }
        else if (LOWORD(wp) == ID_EDIT) {
            editMode = Button_GetCheck(hEdit) == BST_CHECKED;
            selected = -1; InvalidateRect(h, &padRect, FALSE);
        }
        else if (LOWORD(wp) == ID_LABEL && (HIWORD(wp) == CBN_SELCHANGE || HIWORD(wp) == CBN_EDITCHANGE) && selected >= 0) {
            if (HIWORD(wp) == CBN_SELCHANGE)
                SendMessageW(hLabel, CB_GETLBTEXT, SendMessageW(hLabel, CB_GETCURSEL, 0, 0), (LPARAM)zones[selected].label);
            else GetWindowTextW(hLabel, zones[selected].label, 24);
            SaveZones(); InvalidateRect(h, &padRect, FALSE);
        }
        else if (LOWORD(wp) == ID_GRID || LOWORD(wp) == ID_CLEAR) {
            if (MessageBoxW(h, L"Huidige zones vervangen?", L"ControlPad", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                if (LOWORD(wp) == ID_GRID) DefaultGrid(); else { zoneCount = 0; selected = -1; }
                SaveZones(); InvalidateRect(h, &padRect, FALSE);
            }
        }
        else if (LOWORD(wp) == ID_OPEN) Open();
        else if (LOWORD(wp) == ID_QUIT) DestroyWindow(h);
        return 0;
    case WM_TRAY:
        if (lp == WM_LBUTTONDBLCLK) Open();
        else if (lp == WM_RBUTTONUP) {
            POINT p; GetCursorPos(&p);
            HMENU m = CreatePopupMenu();
            AppendMenuW(m, MF_STRING, ID_OPEN, L"Openen");
            AppendMenuW(m, MF_STRING, ID_QUIT, L"Afsluiten");
            SetForegroundWindow(h);
            TrackPopupMenu(m, TPM_RIGHTBUTTON, p.x, p.y, 0, h, NULL);
            DestroyMenu(m);
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        Paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(h);         /* kruisje sluit echt af */
        return 0;
    case WM_DESTROY:
        Tray(NIM_DELETE);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show) {
    (void)prev; (void)cmd; (void)show;
    CreateMutexW(NULL, TRUE, L"ControlPad.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    SetProcessDPIAware();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    CoInitializeSecurity(NULL, -1, NULL, NULL, RPC_C_AUTHN_LEVEL_DEFAULT, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE, NULL);
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_BAR_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    GetModuleFileNameW(NULL, iniPath, MAX_PATH - 4);
    WCHAR *dot = wcsrchr(iniPath, L'.');
    if (dot) wcscpy(dot, L".ini");
    stripPct = GetPrivateProfileIntW(L"ControlPad", L"strook", 6, iniPath);
    speedPct = GetPrivateProfileIntW(L"ControlPad", L"gevoeligheid", 100, iniPath);
    stripPct = stripPct < 5 ? 5 : stripPct > 30 ? 30 : stripPct;
    absoluteMode = GetPrivateProfileIntW(L"ControlPad", L"absoluut", 0, iniPath) != 0;
    padMode = GetPrivateProfileIntW(L"ControlPad", L"numpad", PAD_WIN, iniPath);
    if (padMode < PAD_OFF || padMode > PAD_ALWAYS) padMode = PAD_WIN;
    LoadZones();
    speedPct = speedPct < 25 ? 25 : speedPct > 300 ? 300 : speedPct;

    HDC screen = GetDC(NULL);
    scale = GetDeviceCaps(screen, LOGPIXELSX) / 96.0;
    ReleaseDC(NULL, screen);

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = L"ControlPad";
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW); wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT r = {0, 0, S(464), S(664)};
    AdjustWindowRect(&r, style, FALSE);
    hwnd = CreateWindowExW(0, L"ControlPad", L"ControlPad", style, CW_USEDEFAULT, CW_USEDEFAULT,
                           r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);

    font = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    hStatus = Make(L"STATIC", L"Windows-toets: los", 0, 12, 10, 440, 20, 0);
    hEnabled = Make(L"BUTTON", L"ControlPad actief", BS_AUTOCHECKBOX, 12, 34, 150, 22, ID_ENABLED);
    Make(L"BUTTON", L"Relatief (schuiven)", BS_AUTORADIOBUTTON | WS_GROUP, 170, 34, 135, 22, ID_REL);
    Make(L"BUTTON", L"Absoluut (positie)", BS_AUTORADIOBUTTON, 312, 34, 140, 22, ID_ABS);
    CheckRadioButton(hwnd, ID_REL, ID_ABS, absoluteMode ? ID_ABS : ID_REL);
    Button_SetCheck(hEnabled, BST_CHECKED);
    SetRect(&padRect, S(12), S(62), S(452), S(282));
    hPadMode = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 12, 290, 160, 120, ID_PADMODE);
    SendMessageW(hPadMode, CB_ADDSTRING, 0, (LPARAM)L"Numpad uit");
    SendMessageW(hPadMode, CB_ADDSTRING, 0, (LPARAM)L"Numpad met Windows");
    SendMessageW(hPadMode, CB_ADDSTRING, 0, (LPARAM)L"Numpad altijd");
    SendMessageW(hPadMode, CB_SETCURSEL, padMode, 0);
    hEdit = Make(L"BUTTON", L"Zones bewerken", BS_AUTOCHECKBOX, 185, 290, 130, 24, ID_EDIT);
    hLabel = Make(L"COMBOBOX", L"", CBS_DROPDOWN | WS_VSCROLL, 322, 290, 130, 220, ID_LABEL);
    static const WCHAR *choices[] = { L"0", L"1", L"2", L"3", L"4", L"5", L"6", L"7", L"8", L"9", L"+", L"-", L"*", L"/",
        L".", L",", L"Enter", L"Backspace", L"Tab", L"Space", L"Left", L"Right", L"Up", L"Down", L"Delete", L"Escape" };
    for (size_t i = 0; i < sizeof choices / sizeof choices[0]; i++) SendMessageW(hLabel, CB_ADDSTRING, 0, (LPARAM)choices[i]);
    Make(L"BUTTON", L"Standaard numpad", 0, 185, 318, 130, 24, ID_GRID);
    Make(L"BUTTON", L"Zones wissen", 0, 322, 318, 130, 24, ID_CLEAR);
    hVolText = Make(L"STATIC", L"Volume:", 0, 12, 348, 440, 18, 0);
    hVol = Slider(366, ID_VOL, 0, 100, 0);
    hBriText = Make(L"STATIC", L"Helderheid: ...", 0, 12, 398, 440, 18, 0);
    hBri = Slider(416, ID_BRI, 0, 100, 0);
    hWidthText = Make(L"STATIC", L"", 0, 12, 448, 440, 18, 0);
    hWidth = Slider(466, ID_WIDTH, 5, 30, stripPct);
    hSpeedText = Make(L"STATIC", L"", 0, 12, 498, 440, 18, 0);
    hSpeed = Slider(516, ID_SPEED, 25, 300, speedPct);
    hLog = Make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOINTEGRALHEIGHT, 12, 552, 440, 100, 0);
    UpdateLabels();

    InitializeCriticalSection(&brightLock);
    brightEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    CreateThread(NULL, 0, BrightnessThread, NULL, 0, NULL);

    keyHook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyProc, inst, 0);
    mouseHook = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, inst, 0);
    RAWINPUTDEVICE rid = { 0x0D, 0x05, RIDEV_INPUTSINK, hwnd };
    if (!keyHook || !mouseHook || !RegisterRawInputDevices(&rid, 1, sizeof rid))
        MessageBoxW(hwnd, L"Koppelen aan toetsenbord of touchpad is mislukt.", L"ControlPad", MB_ICONERROR);

    Tray(NIM_ADD);
    SetTimer(hwnd, 1, 30, NULL);
    Open();

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    UnhookWindowsHookEx(keyHook);
    UnhookWindowsHookEx(mouseHook);
    return 0;
}
