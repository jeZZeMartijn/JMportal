/* ControlPad: houd Windows ingedrukt en veeg over de touchpad.
   Bouwen: gcc controlpad.c -O2 -municode -mwindows -static -o ControlPad.exe -lhid -lole32 -loleaut32 -lwbemuuid -lcomctl32 -lgdi32

   Linker strook = volume, rechter strook = helderheid, midden = numpad.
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
enum { ID_ENABLED = 100, ID_VOL, ID_BRI, ID_WIDTH, ID_SPEED, ID_OPEN, ID_QUIT, ID_REL, ID_ABS, ID_PADMODE,
       ID_CLICKOUT, ID_ADD, ID_ROW, ID_COL, ID_GRID, ID_DEFAULT, ID_CLEAR, ID_PALETTE = 200 };
enum { PAD_OFF, PAD_WIN, PAD_ALWAYS };
enum { PAGE_CONTROL, PAGE_NUMPAD, PAGE_DEBUG, PAGE_CREDITS };
#define PAD_W 440       /* maat van de tekening */
#define PAD_H 220
#define OFFSET_PX 5     /* ruimte tussen de stroken en de numpad */
#define MAX_ZONES 64
#define TAP_MS 350
#define TAP_MOVE 0.04f
typedef struct { float x, y, w, h; WCHAR label[24]; } Zone;

typedef struct { BOOL used, engaged; int id, side, target; float x, y, rest; ULONGLONG seen, start; float sx, sy; BOOL still, winDown; } Finger;

static Finger fingers[MAX_FINGERS];
static HWND hwnd, hStatus, hEnabled, hVolText, hVol, hBriText, hBri, hWidthText, hWidth, hSpeedText, hSpeed, hLog;
static HHOOK keyHook, mouseHook;
static BOOL enabled = TRUE, winHeld = FALSE, winUsed = FALSE;
static int stripPct = 6, speedPct = 100;
static BOOL absoluteMode = FALSE;
static ULONGLONG blockClickUntil = 0;
static Zone zones[MAX_ZONES];
static int zoneCount = 0, padMode = PAD_WIN, selected = -1, dragMode = 0; /* 1 nieuw, 2 verplaats, 3 grootte */
static float dragX, dragY;
static Zone dragStart;
static int dragEdges = 0, page = PAGE_CONTROL, makePage = -1, ctrlCount = 0, ctrlPage[128];
static HWND ctrls[128], hTabs, hPadMode, hClickOut, hRows, hCols, hTapStatus;
static BOOL clickOutside = TRUE;
static float flashX, flashY;
static ULONGLONG flashUntil = 0;
static WCHAR flashText[24];
static WNDPROC buttonProc;
#define CHOICE_COUNT 26
static const WCHAR *choices[CHOICE_COUNT] = { L"0", L"1", L"2", L"3", L"4", L"5", L"6", L"7", L"8", L"9",
    L"+", L"-", L"*", L"/", L".", L",", L"Enter", L"Backspace", L"Tab", L"Space",
    L"Left", L"Right", L"Up", L"Down", L"Delete", L"Escape" };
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

/* ---------------- Numpadzones (zoals TrackpadNumpad) ---------------- */
/* Zones staan als 0..1 binnen het vlak TUSSEN de stroken, dus ze schalen vanzelf mee. */
static void Area(float *ax, float *ay, float *aw, float *ah) {
    *ax = stripPct / 100.0f + (float)OFFSET_PX / PAD_W;
    *ay = (float)OFFSET_PX / PAD_H;
    *aw = 1 - 2 * *ax;
    *ah = 1 - 2 * *ay;
}

static int ZoneAtLocal(float x, float y) {
    for (int i = zoneCount - 1; i >= 0; i--)
        if (x >= zones[i].x && x <= zones[i].x + zones[i].w && y >= zones[i].y && y <= zones[i].y + zones[i].h) return i;
    return -1;
}

static int ZoneAt(float px, float py) {   /* positie op de hele touchpad */
    float ax, ay, aw, ah; Area(&ax, &ay, &aw, &ah);
    return ZoneAtLocal((px - ax) / aw, (py - ay) / ah);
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
    static const WORD vks[] = { VK_RETURN, VK_BACK, VK_TAB, VK_SPACE, VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN, VK_DELETE, VK_ESCAPE };
    /* Met Windows ingedrukt zou "1" Win+1 worden: Windows heel even loslaten. */
    WORD win = (GetAsyncKeyState(VK_LWIN) & 0x8000) ? VK_LWIN : (GetAsyncKeyState(VK_RWIN) & 0x8000) ? VK_RWIN : 0;
    if (win) {
        INPUT up[3] = { Key(VK_LCONTROL, 0), Key(VK_LCONTROL, KEYEVENTF_KEYUP),
                        Key(win, KEYEVENTF_KEYUP | KEYEVENTF_EXTENDEDKEY) };
        SendInput(3, up, sizeof(INPUT));
    }
    BOOL done = FALSE;
    for (int i = 0; i < 10 && !done; i++)
        if (!_wcsicmp(label, choices[16 + i])) { SendVk(vks[i], FALSE); done = TRUE; }
    for (const WCHAR *c = label; !done && *c; c++) {
        SHORT scan = VkKeyScanW(*c);
        if (scan != -1) SendVk(scan & 0xFF, (scan & 0x100) != 0);
    }
    if (win) { INPUT down = Key(win, KEYEVENTF_EXTENDEDKEY); SendInput(1, &down, sizeof(INPUT)); }
}

static void SendClick(void) {
    INPUT in[2] = {0};
    in[0].type = in[1].type = INPUT_MOUSE;
    in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN; in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    in[0].mi.dwExtraInfo = in[1].mi.dwExtraInfo = MY_TAG;
    SendInput(2, in, sizeof(INPUT));
}

static void Release(Finger *f) {
    WCHAR t[100];
    f->used = FALSE;
    BOOL isTap = f->still && f->seen - f->start <= TAP_MS;
    swprintf(t, 100, L"Contact %d UP, duur %dms: %ls", f->id, (int)(f->seen - f->start), isTap ? L"TIK" : L"veeg");
    AddLog(t);
    if (!isTap || !enabled || f->side != SIDE_NONE || padMode == PAD_OFF) return;

    int z = ZoneAt(f->sx, f->sy);
    if (z >= 0 && zones[z].label[0] && (padMode == PAD_ALWAYS || f->winDown)) {
        blockClickUntil = GetTickCount64() + 300;
        SendLabel(zones[z].label);
        flashX = f->sx; flashY = f->sy; flashUntil = GetTickCount64() + 1500;
        wcscpy(flashText, zones[z].label);
        swprintf(t, 100, L"Laatste tik: '%ls'", zones[z].label);
    } else if (clickOutside) {
        SendClick();
        swprintf(t, 100, L"Laatste tik: muisklik");
    } else return;
    SetWindowTextW(hTapStatus, t);
    AddLog(t);
}

static void SaveZones(void) {
    WCHAR key[16], v[100];
    WritePrivateProfileStringW(L"numpad", NULL, NULL, iniPath);
    swprintf(v, 100, L"%d", zoneCount); WritePrivateProfileStringW(L"numpad", L"aantal", v, iniPath);
    for (int i = 0; i < zoneCount; i++) {
        swprintf(key, 16, L"z%d", i);
        swprintf(v, 100, L"%d %d %d %d %ls", (int)(zones[i].x * 10000 + 0.5f), (int)(zones[i].y * 10000 + 0.5f),
                 (int)(zones[i].w * 10000 + 0.5f), (int)(zones[i].h * 10000 + 0.5f), zones[i].label);
        WritePrivateProfileStringW(L"numpad", key, v, iniPath);
    }
}

static void Changed(void) { SaveZones(); InvalidateRect(hwnd, &padRect, FALSE); }

static void Place(Zone *z, float x, float y, float w, float h) { z->x = x; z->y = y; z->w = w; z->h = h; }

static void Grid(int rows, int cols) {
    const float gap = 0.015f;
    float w = (1 - gap * (cols - 1)) / cols, h = (1 - gap * (rows - 1)) / rows;
    zoneCount = 0; selected = -1;
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols && zoneCount < MAX_ZONES; c++) {
            Zone *z = &zones[zoneCount++];
            Place(z, c * (w + gap), r * (h + gap), w, h);
            swprintf(z->label, 24, L"%d", zoneCount);
        }
}

static void DefaultGrid(void) {
    static const WCHAR *labels[12] = { L"7", L"8", L"9", L"4", L"5", L"6", L"1", L"2", L"3", L"0", L".", L"Enter" };
    Grid(4, 3);
    for (int i = 0; i < 12; i++) wcscpy(zones[i].label, labels[i]);
}

/* vertical = FALSE: op een rij, TRUE: in een kolom */
static void Align(BOOL vertical) {
    if (!zoneCount) return;
    for (int i = 1; i < zoneCount; i++)          /* sorteren op huidige volgorde */
        for (int j = i; j > 0 && (vertical ? zones[j].y < zones[j - 1].y : zones[j].x < zones[j - 1].x); j--) {
            Zone t = zones[j]; zones[j] = zones[j - 1]; zones[j - 1] = t;
        }
    const float gap = 0.015f;
    float size = (1 - gap * (zoneCount - 1)) / zoneCount;
    for (int i = 0; i < zoneCount; i++) {
        if (vertical) Place(&zones[i], 0.3f, i * (size + gap), 0.4f, size);
        else Place(&zones[i], i * (size + gap), 0.35f, size, 0.3f);
    }
    selected = -1;
}

static void AddZone(void) {
    if (zoneCount >= MAX_ZONES) return;
    float bx = 0, by = 0; int best = 1000;
    for (float y = 0; y <= 0.75f; y += 0.125f)       /* zo leeg mogelijke plek zoeken */
        for (float x = 0; x <= 0.75f; x += 0.125f) {
            int n = 0;
            for (int i = 0; i < zoneCount; i++)
                if (x < zones[i].x + zones[i].w && x + 0.25f > zones[i].x && y < zones[i].y + zones[i].h && y + 0.25f > zones[i].y) n++;
            if (n < best) { best = n; bx = x; by = y; }
        }
    selected = zoneCount++;
    Place(&zones[selected], bx, by, 0.25f, 0.25f);
    zones[selected].label[0] = 0;
}

static void LoadZones(void) {
    int n = GetPrivateProfileIntW(L"numpad", L"aantal", -1, iniPath);
    if (n < 0) { DefaultGrid(); return; }
    WCHAR key[16], v[100];
    for (int i = 0; i < n && zoneCount < MAX_ZONES; i++) {
        int x, y, w, h; Zone z = {0};
        swprintf(key, 16, L"z%d", i);
        GetPrivateProfileStringW(L"numpad", key, L"", v, 100, iniPath);
        if (swscanf(v, L"%d %d %d %d %23ls", &x, &y, &w, &h, z.label) < 4) continue;
        Place(&z, x / 10000.0f, y / 10000.0f, w / 10000.0f, h / 10000.0f);
        zones[zoneCount++] = z;
    }
}

static float Clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static void LocalFromClient(int px, int py, float *x, float *y) {
    float ax, ay, aw, ah; Area(&ax, &ay, &aw, &ah);
    *x = ((float)(px - padRect.left) / (padRect.right - padRect.left) - ax) / aw;
    *y = ((float)(py - padRect.top) / (padRect.bottom - padRect.top) - ay) / ah;
}

/* Welke randen van de geselecteerde zone liggen onder de muis: 1 links, 2 rechts, 4 boven, 8 onder */
static int HandleAt(float x, float y) {
    if (selected < 0) return 0;
    float ax, ay, aw, ah; Area(&ax, &ay, &aw, &ah);
    float tx = S(7) / (aw * (padRect.right - padRect.left)), ty = S(7) / (ah * (padRect.bottom - padRect.top));
    Zone *z = &zones[selected];
    if (x < z->x - tx || x > z->x + z->w + tx || y < z->y - ty || y > z->y + z->h + ty) return 0;
    int e = 0;
    if (fabsf(x - z->x) <= tx) e |= 1; else if (fabsf(x - z->x - z->w) <= tx) e |= 2;
    if (fabsf(y - z->y) <= ty) e |= 4; else if (fabsf(y - z->y - z->h) <= ty) e |= 8;
    return e;
}

/* button: 0 beweeg, 1 links neer, 2 links op, 3 rechts */
static void EditZones(int button, int px, int py) {
    POINT p = { px, py };
    float x, y; LocalFromClient(px, py, &x, &y);
    x = Clamp(x, 0, 1); y = Clamp(y, 0, 1);
    if (page != PAGE_NUMPAD) return;
    if (button == 3 && PtInRect(&padRect, p)) {
        int z = ZoneAtLocal(x, y);
        if (z < 0) return;
        memmove(&zones[z], &zones[z + 1], (zoneCount - z - 1) * sizeof zones[0]);
        zoneCount--; selected = -1; Changed();
    } else if (button == 1 && PtInRect(&padRect, p)) {
        SetFocus(hwnd);
        dragEdges = HandleAt(x, y);
        if (dragEdges) dragMode = 3;
        else if ((selected = ZoneAtLocal(x, y)) >= 0) dragMode = 2;
        else {
            if (zoneCount >= MAX_ZONES) return;
            selected = zoneCount++;
            Place(&zones[selected], x, y, 0, 0);
            zones[selected].label[0] = 0;
            dragMode = 1;
        }
        dragX = x; dragY = y; dragStart = zones[selected];
        SetCapture(hwnd);
    } else if (dragMode && selected >= 0) {
        Zone *z = &zones[selected], o = dragStart;
        if (dragMode == 1)
            Place(z, x < dragX ? x : dragX, y < dragY ? y : dragY, fabsf(x - dragX), fabsf(y - dragY));
        else if (dragMode == 2) {
            z->x = Clamp(o.x + x - dragX, 0, 1 - o.w);
            z->y = Clamp(o.y + y - dragY, 0, 1 - o.h);
        } else {
            const float min = 0.06f;
            if (dragEdges & 1) { z->x = Clamp(o.x + x - dragX, 0, o.x + o.w - min); z->w = o.x + o.w - z->x; }
            if (dragEdges & 2) z->w = Clamp(o.w + x - dragX, min, 1 - o.x);
            if (dragEdges & 4) { z->y = Clamp(o.y + y - dragY, 0, o.y + o.h - min); z->h = o.y + o.h - z->y; }
            if (dragEdges & 8) z->h = Clamp(o.h + y - dragY, min, 1 - o.y);
        }
        if (button == 2) {
            if (dragMode == 1 && (z->w < 0.05f || z->h < 0.05f)) { zoneCount--; selected = -1; }
            dragMode = 0; ReleaseCapture(); SaveZones();
        }
        InvalidateRect(hwnd, &padRect, FALSE);
        return;
    }
    InvalidateRect(hwnd, &padRect, FALSE);
}

/* Palet: klik zet de toets op de geselecteerde zone, slepen op een plek in de tekening. */
static void DropLabel(const WCHAR *label, POINT p, BOOL onPad) {
    if (onPad) {
        float x, y; LocalFromClient(p.x, p.y, &x, &y);
        selected = ZoneAtLocal(x, y);
        if (selected < 0) {
            if (zoneCount >= MAX_ZONES) return;
            selected = zoneCount++;
            Place(&zones[selected], Clamp(x - 0.125f, 0, 0.75f), Clamp(y - 0.125f, 0, 0.75f), 0.25f, 0.25f);
        }
    }
    if (selected < 0) return;
    wcscpy(zones[selected].label, label);
    Changed();
}

static LRESULT CALLBACK PaletteProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_LBUTTONUP) {
        POINT p; GetCursorPos(&p);
        RECT r; GetWindowRect(h, &r);
        BOOL onSelf = PtInRect(&r, p);
        ScreenToClient(hwnd, &p);
        BOOL onPad = PtInRect(&padRect, p);
        if (onSelf || onPad) DropLabel(choices[GetDlgCtrlID(h) - ID_PALETTE], p, onPad);
    }
    return CallWindowProcW(buttonProc, h, msg, wp, lp);
}

static BOOL StripFingerDown(void) {
    for (int i = 0; i < MAX_FINGERS; i++)
        if (fingers[i].used && fingers[i].side != SIDE_NONE) return TRUE;
    return FALSE;
}

static LRESULT CALLBACK MouseProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && ((const MSLLHOOKSTRUCT *)lp)->dwExtraInfo == MY_TAG)
        return CallNextHookEx(NULL, code, wp, lp);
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
        f->still = TRUE;
        f->winDown = WinActive();
        if (f->winDown && padMode != PAD_OFF && f->side == SIDE_NONE && ZoneAt(x, y) >= 0) winUsed = TRUE;
        WCHAR t[80]; swprintf(t, 80, L"Contact %d DOWN x=%d%% y=%d%%", id, (int)(x * 100), (int)(y * 100)); AddLog(t);
    }
    float dy = f->y - y;
    f->x = x; f->y = y; f->seen = GetTickCount64();

    if (fabsf(x - f->sx) > TAP_MOVE || fabsf(y - f->sy) > TAP_MOVE) f->still = FALSE;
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
        if (click) { Finger *f = FindFinger((int)id); if (f) f->still = FALSE; }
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
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | style, S(x), S(y), S(w), S(h),
                             hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);
    if (makePage >= 0 && ctrlCount < 128) { ctrls[ctrlCount] = c; ctrlPage[ctrlCount++] = makePage; }
    if (makePage < 0 || makePage == page) ShowWindow(c, SW_SHOW);
    return c;
}

static HWND Slider(int y, int id, int min, int max, int value) {
    HWND s = Make(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS, 12, y, 440, 28, id);
    SendMessageW(s, TBM_SETRANGE, TRUE, MAKELPARAM(min, max));
    SendMessageW(s, TBM_SETPOS, TRUE, value);
    return s;
}

static void ShowPage(int p) {
    page = p;
    for (int i = 0; i < ctrlCount; i++) ShowWindow(ctrls[i], ctrlPage[i] == p ? SW_SHOW : SW_HIDE);
    InvalidateRect(hwnd, NULL, TRUE);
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

static void Fill(HDC dc, const RECT *r, COLORREF color) {
    HBRUSH b = CreateSolidBrush(color); FillRect(dc, r, b); DeleteObject(b);
}

static void Frame(HDC dc, const RECT *r, COLORREF color) {
    HBRUSH b = CreateSolidBrush(color); FrameRect(dc, r, b); DeleteObject(b);
}

static void Dot(HDC dc, int x, int y, COLORREF color) {
    HBRUSH b = CreateSolidBrush(color), old = SelectObject(dc, b);
    SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, x - S(12), y - S(12), x + S(12), y + S(12));
    SelectObject(dc, old); DeleteObject(b);
}

/* Dezelfde tekening op beide tabbladen: stroken, zones en vingers. */
static void Paint(HDC dc) {
    HDC mem = CreateCompatibleDC(dc);
    int w = padRect.right - padRect.left, h = padRect.bottom - padRect.top;
    HBITMAP bmp = CreateCompatibleBitmap(dc, w, h), old = SelectObject(mem, bmp);
    RECT all = {0, 0, w, h}, left = {0, 0, w * stripPct / 100, h}, right = {w - w * stripPct / 100, 0, w, h};
    FillRect(mem, &all, GetStockObject(WHITE_BRUSH));
    Fill(mem, &left, RGB(160, 205, 255));
    Fill(mem, &right, RGB(255, 210, 140));
    Frame(mem, &all, RGB(128, 128, 128));
    SelectObject(mem, font); SetBkMode(mem, TRANSPARENT);

    float ax, ay, aw, ah; Area(&ax, &ay, &aw, &ah);
    for (int i = 0; i < zoneCount && padMode != PAD_OFF; i++) {
        RECT z = { (int)((ax + zones[i].x * aw) * w), (int)((ay + zones[i].y * ah) * h),
                   (int)((ax + (zones[i].x + zones[i].w) * aw) * w), (int)((ay + (zones[i].y + zones[i].h) * ah) * h) };
        BOOL sel = page == PAGE_NUMPAD && i == selected;
        Fill(mem, &z, sel ? RGB(220, 238, 255) : RGB(245, 245, 245));
        Frame(mem, &z, sel ? RGB(30, 144, 255) : RGB(150, 150, 150));
        DrawTextW(mem, zones[i].label, -1, &z, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (sel)
            for (int gx = 0; gx < 3; gx++)
                for (int gy = 0; gy < 3; gy++) {
                    if (gx == 1 && gy == 1) continue;
                    int cx = z.left + (z.right - z.left) * gx / 2, cy = z.top + (z.bottom - z.top) * gy / 2;
                    RECT grip = { cx - S(4), cy - S(4), cx + S(4), cy + S(4) };
                    Fill(mem, &grip, RGB(30, 144, 255));
                }
    }
    for (int i = 0; i < MAX_FINGERS; i++)
        if (fingers[i].used)
            Dot(mem, (int)(fingers[i].x * w), (int)(fingers[i].y * h),
                fingers[i].engaged ? RGB(46, 139, 87) : RGB(30, 144, 255));
    if (GetTickCount64() < flashUntil) {
        int x = (int)(flashX * w), y = (int)(flashY * h);
        RECT r = { x - S(40), y - S(12), x + S(40), y + S(12) };
        Dot(mem, x, y, RGB(60, 179, 113));
        DrawTextW(mem, flashText, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    BitBlt(dc, padRect.left, padRect.top, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

static void Tray(DWORD action) {
    NOTIFYICONDATAW n = { .cbSize = sizeof n };
    n.hWnd = hwnd; n.uID = 1; n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    n.uCallbackMessage = WM_TRAY; n.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wcscpy(n.szTip, L"ControlPad");
    Shell_NotifyIconW(action, &n);
}

static void Open(void) { ShowWindow(hwnd, SW_RESTORE); SetForegroundWindow(hwnd); UpdateVolumeControls(); RequestBrightness(0, -1); }

static void SaveInt(const WCHAR *key, int value) {
    WCHAR t[16]; swprintf(t, 16, L"%d", value);
    WritePrivateProfileStringW(L"ControlPad", key, t, iniPath);
}

static void SaveSettings(void) {
    SaveInt(L"strook", stripPct);
    SaveInt(L"gevoeligheid", speedPct);
    SaveInt(L"absoluut", absoluteMode);
    SaveInt(L"numpad", padMode);
    SaveInt(L"klikbuiten", clickOutside);
}

static int LoadInt(const WCHAR *key, int def, int min, int max) {
    int v = (int)GetPrivateProfileIntW(L"ControlPad", key, def, iniPath);
    return v < min ? min : v > max ? max : v;
}

static void OnCommand(int id, int code) {
    if (id >= ID_PALETTE) return;   /* palet wordt in PaletteProc afgehandeld */
    switch (id) {
    case ID_ENABLED: enabled = Button_GetCheck(hEnabled) == BST_CHECKED; return;
    case ID_REL: case ID_ABS: absoluteMode = id == ID_ABS; UpdateLabels(); SaveSettings(); return;
    case ID_PADMODE:
        if (code != CBN_SELCHANGE) return;
        padMode = (int)SendMessageW(hPadMode, CB_GETCURSEL, 0, 0);
        SaveSettings(); break;
    case ID_CLICKOUT: clickOutside = Button_GetCheck(hClickOut) == BST_CHECKED; SaveSettings(); return;
    case ID_ADD: AddZone(); SaveZones(); break;
    case ID_ROW: Align(FALSE); SaveZones(); break;
    case ID_COL: Align(TRUE); SaveZones(); break;
    case ID_GRID: case ID_DEFAULT: case ID_CLEAR:
        if (zoneCount && MessageBoxW(hwnd, L"Dit vervangt je huidige zones. Doorgaan?", L"Bevestigen",
                                     MB_YESNO | MB_ICONQUESTION) != IDYES) return;
        if (id == ID_GRID) Grid((int)SendMessageW(hRows, CB_GETCURSEL, 0, 0) + 1, (int)SendMessageW(hCols, CB_GETCURSEL, 0, 0) + 1);
        else if (id == ID_DEFAULT) DefaultGrid();
        else { zoneCount = 0; selected = -1; }
        SaveZones(); break;
    case ID_OPEN: Open(); return;
    case ID_QUIT: DestroyWindow(hwnd); return;
    default: return;
    }
    InvalidateRect(hwnd, &padRect, FALSE);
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
        if (page <= PAGE_NUMPAD) InvalidateRect(h, &padRect, FALSE);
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
    case WM_NOTIFY:
        if (((NMHDR *)lp)->hwndFrom == hTabs && ((NMHDR *)lp)->code == TCN_SELCHANGE)
            ShowPage(TabCtrl_GetCurSel(hTabs));
        return 0;
    case WM_LBUTTONDOWN: EditZones(1, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_LBUTTONUP:   EditZones(2, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_MOUSEMOVE:   if (dragMode) EditZones(0, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_RBUTTONDOWN: EditZones(3, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_HSCROLL: {
        HWND s = (HWND)lp; int v = (int)SendMessageW(s, TBM_GETPOS, 0, 0);
        if (s == hVol) { SetVolume(v); UpdateVolumeControls(); }
        else if (s == hBri) RequestBrightness(0, v);
        else if (s == hWidth) { stripPct = v; InvalidateRect(h, &padRect, FALSE); }
        else if (s == hSpeed) speedPct = v;
        UpdateLabels();
        if (s == hWidth || s == hSpeed) SaveSettings();
        return 0;
    }
    case WM_COMMAND:
        OnCommand(LOWORD(wp), HIWORD(wp));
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
        if (page <= PAGE_NUMPAD) Paint(dc);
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

static void BuildUi(void) {
    makePage = -1;
    hTabs = Make(WC_TABCONTROLW, L"", WS_CLIPSIBLINGS, 0, 0, 464, 28, 0);
    static const WCHAR *tabs[4] = { L"Regeling", L"Numpad", L"Debugging", L"Credits" };
    for (int i = 0; i < 4; i++) {
        TCITEMW item = { .mask = TCIF_TEXT, .pszText = (WCHAR *)tabs[i] };
        SendMessageW(hTabs, TCM_INSERTITEMW, i, (LPARAM)&item);
    }
    SetRect(&padRect, S(12), S(12 + 80), S(12 + PAD_W), S(12 + 80 + PAD_H));

    makePage = PAGE_CONTROL;
    hStatus = Make(L"STATIC", L"Windows-toets: los", 0, 12, 36, 440, 20, 0);
    hEnabled = Make(L"BUTTON", L"ControlPad actief", BS_AUTOCHECKBOX, 12, 62, 150, 22, ID_ENABLED);
    Button_SetCheck(hEnabled, BST_CHECKED);
    Make(L"BUTTON", L"Relatief (schuiven)", BS_AUTORADIOBUTTON | WS_GROUP, 170, 62, 135, 22, ID_REL);
    Make(L"BUTTON", L"Absoluut (positie)", BS_AUTORADIOBUTTON, 312, 62, 140, 22, ID_ABS);
    CheckRadioButton(hwnd, ID_REL, ID_ABS, absoluteMode ? ID_ABS : ID_REL);
    hVolText = Make(L"STATIC", L"Volume:", 0, 12, 320, 440, 18, 0);
    hVol = Slider(338, ID_VOL, 0, 100, 0);
    hBriText = Make(L"STATIC", L"Helderheid: ...", 0, 12, 372, 440, 18, 0);
    hBri = Slider(390, ID_BRI, 0, 100, 0);
    hWidthText = Make(L"STATIC", L"", 0, 12, 424, 440, 18, 0);
    hWidth = Slider(442, ID_WIDTH, 5, 30, stripPct);
    hSpeedText = Make(L"STATIC", L"", 0, 12, 476, 440, 18, 0);
    hSpeed = Slider(494, ID_SPEED, 25, 300, speedPct);

    makePage = PAGE_NUMPAD;
    hTapStatus = Make(L"STATIC", L"Tik op een zone om te testen", 0, 12, 36, 440, 20, 0);
    hPadMode = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 12, 60, 180, 120, ID_PADMODE);
    SendMessageW(hPadMode, CB_ADDSTRING, 0, (LPARAM)L"Numpad uit");
    SendMessageW(hPadMode, CB_ADDSTRING, 0, (LPARAM)L"Numpad met Windows");
    SendMessageW(hPadMode, CB_ADDSTRING, 0, (LPARAM)L"Numpad altijd");
    SendMessageW(hPadMode, CB_SETCURSEL, padMode, 0);
    hClickOut = Make(L"BUTTON", L"Andere tik = muisklik", BS_AUTOCHECKBOX, 205, 61, 240, 22, ID_CLICKOUT);
    Button_SetCheck(hClickOut, clickOutside ? BST_CHECKED : BST_UNCHECKED);
    Make(L"STATIC", L"Sleep op een lege plek voor een nieuwe zone. Klik of sleep een toets uit het palet. "
                    L"Blauwe vierkantjes: vergroten. Rechtsklik: verwijderen.", 0, 12, 316, 440, 36, 0);
    for (int i = 0; i < CHOICE_COUNT; i++) {
        HWND b = Make(L"BUTTON", choices[i], 0, 12 + (i % 7) * 63, 356 + (i / 7) * 30, 61, 28, ID_PALETTE + i);
        buttonProc = (WNDPROC)SetWindowLongPtrW(b, GWLP_WNDPROC, (LONG_PTR)PaletteProc);
    }
    Make(L"BUTTON", L"+ Nieuwe zone", 0, 12, 486, 144, 28, ID_ADD);
    Make(L"BUTTON", L"Op rij zetten", 0, 160, 486, 144, 28, ID_ROW);
    Make(L"BUTTON", L"Op kolom zetten", 0, 308, 486, 144, 28, ID_COL);
    Make(L"STATIC", L"Rijen:", 0, 12, 527, 40, 20, 0);
    hRows = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 54, 522, 50, 220, 0);
    Make(L"STATIC", L"Kolommen:", 0, 120, 527, 70, 20, 0);
    hCols = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 192, 522, 50, 220, 0);
    for (int i = 1; i <= 8; i++) {
        WCHAR n[4]; swprintf(n, 4, L"%d", i);
        SendMessageW(hRows, CB_ADDSTRING, 0, (LPARAM)n);
        SendMessageW(hCols, CB_ADDSTRING, 0, (LPARAM)n);
    }
    SendMessageW(hRows, CB_SETCURSEL, 2, 0);
    SendMessageW(hCols, CB_SETCURSEL, 2, 0);
    Make(L"BUTTON", L"Raster genereren", 0, 308, 520, 144, 28, ID_GRID);
    Make(L"BUTTON", L"Standaard numpad", 0, 12, 556, 216, 28, ID_DEFAULT);
    Make(L"BUTTON", L"Alles wissen", 0, 236, 556, 216, 28, ID_CLEAR);

    makePage = PAGE_DEBUG;
    hLog = Make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOINTEGRALHEIGHT, 12, 40, 440, 612, 0);

    makePage = PAGE_CREDITS;
    Make(L"STATIC",
         L"ControlPad\n\n"
         L"Volume en helderheid via de randen van je touchpad, met in het midden een instelbaar "
         L"tikpaneel uit TrackpadNumpad.\n\n"
         L"HID-parsing van de Precision Touchpad gebaseerd op het uitzoekwerk van "
         L"emoacht/RawInput.Touchpad (github.com/emoacht/RawInput.Touchpad).\n\n"
         L"Gebouwd en getest samen, stap voor stap, door Jesse.", 0, 16, 44, 432, 260, 0);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show) {
    (void)prev; (void)cmd; (void)show;
    CreateMutexW(NULL, TRUE, L"ControlPad.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    SetProcessDPIAware();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    CoInitializeSecurity(NULL, -1, NULL, NULL, RPC_C_AUTHN_LEVEL_DEFAULT, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE, NULL);
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_BAR_CLASSES | ICC_STANDARD_CLASSES | ICC_TAB_CLASSES };
    InitCommonControlsEx(&icc);

    GetModuleFileNameW(NULL, iniPath, MAX_PATH - 4);
    WCHAR *dot = wcsrchr(iniPath, L'.');
    if (dot) wcscpy(dot, L".ini");
    stripPct = LoadInt(L"strook", 6, 5, 30);
    speedPct = LoadInt(L"gevoeligheid", 100, 25, 300);
    absoluteMode = LoadInt(L"absoluut", 0, 0, 1);
    padMode = LoadInt(L"numpad", PAD_WIN, PAD_OFF, PAD_ALWAYS);
    clickOutside = LoadInt(L"klikbuiten", 1, 0, 1);
    LoadZones();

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
    BuildUi();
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
