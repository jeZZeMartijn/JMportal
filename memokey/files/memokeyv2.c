/*
 * memokey v4 - eenhandige modifier-latch ("hold") voor Windows
 *
 * Gebruik:
 *   1. Druk de TRIGGER (standaard Ctrl + Win) tegelijk in: "SINGLE MODUS".
 *   2. Druk een modifier (Ctrl / Shift / Alt / Win): die blijft virtueel ingedrukt.
 *   3. Druk een gewone toets (bv. W): Ctrl+W wordt verstuurd en alles wordt losgelaten.
 *   Nogmaals de trigger (als er nog niets vastzit) = MULTI-MODUS: kies toetsen,
 *   die na de laatste samen verstuurd worden. Het aantal stel je in het venster in.
 *   Met de muis op een modifier-knop klikken = toggle: blijft aan tot je opnieuw klikt
 *   of de echte toets op het toetsenbord indrukt.
 *   Annuleren: knop "Annuleren" in het venster, Esc (niet in multi-modus), of wachten (multi: time-out).
 *
 * Het venster mag geminimaliseerd worden: het programma blijft werken. In de taakbalk
 * verandert het icoon van kleur:  grijs = uit, oranje = single, groen = vastgezet, blauw = multi.
 *
 * Let op: Ctrl+Alt+Del kan niet vanuit een programma verstuurd worden (Windows blokkeert dat).
 *
 * Bouwen:
 *   gcc -O2 -mwindows -o memokey.exe memokey.c -luser32 -lgdi32
 */

#include <windows.h>
#include <stdio.h>

/* ===================== INSTELLINGEN (hier aanpassen) ===================== */

#define VERSIE        "v4"

/* Trigger: beide toetsen tegelijk. Virtual-key codes (VK_...).
 * Let op: de Fn-toets is voor Windows meestal onzichtbaar. */
#define TRIGGER_A     VK_CONTROL
#define TRIGGER_B     VK_LWIN
#define TRIGGER_NAAM  "Ctrl + Win"

#define CANCEL_KEY    VK_ESCAPE

/* De twee triggertoetsen moeten binnen zoveel milliseconden na elkaar ingedrukt worden
 * (en tegelijk ingedrukt zijn). Hoger = ruimer, lager = strenger. */
#define TRIGGER_MARGIN_MS  500

/* Multi-modus: het aantal toetsen stel je in het venster in (grenzen hieronder) */
#define MULTI_MIN          2
#define MULTI_MAX          8
#define MULTI_START        3
#define MULTI_TIMEOUT_MS   5000

/* Kleuren (rustig, goed leesbaar) */
#define COL_BG        RGB(244, 247, 250)
#define COL_CARD      RGB(255, 255, 255)
#define COL_BORDER    RGB(160, 172, 185)
#define COL_TEXT      RGB(31, 41, 51)
#define COL_MUTED     RGB(82, 96, 109)
#define COL_OFF       RGB(226, 232, 238)     /* uit: lichtgrijs */
#define COL_OFF_ICON  RGB(107, 119, 133)
#define COL_AMBER     RGB(178, 106, 0)       /* single modus */
#define COL_GREEN     RGB(30, 123, 75)       /* vastgezet */
#define COL_BLUE      RGB(31, 95, 168)       /* multi-modus */
#define COL_WHITE     RGB(255, 255, 255)

/* ========================================================================= */

/* Indeling van het venster (pixels) */
#define CW         540
#define PAD        16
#define BANNER_H   84
#define BTN_GAP    12
#define BTN_H      80
#define CANCEL_H   44
#define LOG_LINES  6
#define LOG_LH     20
#define FOOT_H     26

#define BANNER_Y   PAD
#define BTN_Y      (BANNER_Y + BANNER_H + 14)
#define CANCEL_Y   (BTN_Y + BTN_H + 12)
#define PRESS_Y    (CANCEL_Y + CANCEL_H + 10)
#define MULTI_Y    (PRESS_Y + 24 + 8)
#define LOGHEAD_Y  (MULTI_Y + 30 + 8)
#define LOG_Y      (LOGHEAD_Y + 32)
#define LOG_BOX_H  (LOG_LINES * LOG_LH + 10)

#define WIN_STYLE  (WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX)
#define WIN_EXSTYLE (WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_APPWINDOW)

typedef struct { int vk; const char *naam; } Mod;
static const Mod MODS[] = {
    { VK_CONTROL, "Ctrl"  },
    { VK_SHIFT,   "Shift" },
    { VK_MENU,    "Alt"   },
    { VK_LWIN,    "Win"   },
};
#define NMODS ((int)(sizeof(MODS) / sizeof(MODS[0])))
#define BTN_W ((CW - 2 * PAD - (NMODS - 1) * BTN_GAP) / NMODS)

static HWND  g_hwnd;
static HHOOK g_hook;
static BOOL  g_latched[NMODS];        /* vastgezet via toetsenbord (single modus) */
static BOOL  g_mouseLatched[NMODS];   /* toggle via muis: blijft aan tot je weer klikt */
static BOOL  g_armed;                 /* single modus actief */
static BOOL  g_down[256];
static BOOL  g_swallowUp[256];
static DWORD g_downTick[256];
static int   g_pendVk;     /* triggertoets die wacht: wordt een latch of de 2e trigger */
static BOOL  g_multi;
static int   g_multiMax = MULTI_START;
static int   g_multiKeys[MULTI_MAX];
static int   g_multiCount;
static DWORD g_multiLast;
static char  g_laatste[96];
static char  g_log[LOG_LINES][110];
static BOOL  g_logVisible = FALSE;
static HICON g_iconBig, g_iconSmall;
static int   g_iconState = -1;

/* ---------- hulpfuncties ---------- */

static int ClientH(void)
{
    return g_logVisible ? (LOG_Y + LOG_BOX_H + FOOT_H)
                        : (LOGHEAD_Y + 26 + FOOT_H);
}

static void AddLog(const char *tekst)
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    for (int i = LOG_LINES - 1; i > 0; i--)
        lstrcpyA(g_log[i], g_log[i - 1]);
    snprintf(g_log[0], sizeof(g_log[0]), "%02d:%02d:%02d  %s", t.wHour, t.wMinute, t.wSecond, tekst);
}

static int Norm(int vk)
{
    switch (vk) {
    case VK_LCONTROL: case VK_RCONTROL: return VK_CONTROL;
    case VK_LSHIFT:   case VK_RSHIFT:   return VK_SHIFT;
    case VK_LMENU:    case VK_RMENU:    return VK_MENU;
    case VK_RWIN:                       return VK_LWIN;
    }
    return vk;
}

static int ModIndex(int vk)
{
    for (int i = 0; i < NMODS; i++)
        if (MODS[i].vk == vk) return i;
    return -1;
}

/* vastgezet via toetsenbord */
static BOOL KbLatched(void)
{
    for (int i = 0; i < NMODS; i++)
        if (g_latched[i]) return TRUE;
    return FALSE;
}

/* vastgezet via toetsenbord of muis */
static BOOL AnyLatched(void)
{
    for (int i = 0; i < NMODS; i++)
        if (g_latched[i] || g_mouseLatched[i]) return TRUE;
    return FALSE;
}

static BOOL MouseLatched(void)
{
    for (int i = 0; i < NMODS; i++)
        if (g_mouseLatched[i]) return TRUE;
    return FALSE;
}

static void MultiReset(void)
{
    g_multi = FALSE;
    g_multiCount = 0;
}

static BOOL MultiHas(int vk)
{
    for (int i = 0; i < g_multiCount; i++)
        if (g_multiKeys[i] == vk) return TRUE;
    return FALSE;
}

/* Ruimt toetsenbord-latches, single modus en multi op. Muistoggles blijven staan. */
static void ClearAll(void)
{
    for (int i = 0; i < NMODS; i++) g_latched[i] = FALSE;
    g_armed = FALSE;
    g_pendVk = 0;
    MultiReset();
}

/* Een wachtende triggertoets (Ctrl/Win) werd los gebruikt: zet hem vast of haal hem weg */
static void CommitPending(void)
{
    int mi = ModIndex(g_pendVk);
    g_pendVk = 0;
    if (mi >= 0 && g_armed) {
        char tekst[64];
        g_latched[mi] = !g_latched[mi];
        snprintf(tekst, sizeof(tekst), "%s: HOLD %s", MODS[mi].naam, g_latched[mi] ? "aan" : "uit");
        AddLog(tekst);
    }
}

/* ---------- taakbalk-icoon: gekleurd vierkant met een letter ---------- */

static BYTE g_zeroMask[512];       /* alles 0 = het icoon is volledig ondoorzichtig */

static HICON MakeIcon(int size, COLORREF kleur, const char *letter)
{
    if (size < 16) size = 16;
    if (size > 64) size = 64;

    HDC screen = GetDC(NULL);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP color = CreateCompatibleBitmap(screen, size, size);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, g_zeroMask);
    HGDIOBJ old = SelectObject(dc, color);

    RECT r = { 0, 0, size, size };
    HBRUSH b = CreateSolidBrush(kleur);
    FillRect(dc, &r, b);
    DeleteObject(b);

    /* witte kader binnenin, zodat het vierkant ook in een drukke taakbalk opvalt */
    int inset = size / 8 + 1;
    HPEN pen = CreatePen(PS_SOLID, size >= 32 ? 2 : 1, COL_WHITE);
    HGDIOBJ op = SelectObject(dc, pen);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, inset, inset, size - inset, size - inset);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(pen);

    HFONT f = CreateFontA(-(size * 11 / 20), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
                          0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    HGDIOBJ of = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, COL_WHITE);
    DrawTextA(dc, letter, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, of);
    DeleteObject(f);

    SelectObject(dc, old);
    ICONINFO ii = { TRUE, 0, 0, mask, color };
    HICON icon = CreateIconIndirect(&ii);

    DeleteObject(color);
    DeleteObject(mask);
    DeleteDC(dc);
    ReleaseDC(NULL, screen);
    return icon;
}

/* Past icoon en venstertitel aan op de huidige stand (alleen als die veranderd is) */
static void ApplyState(void)
{
    static const COLORREF kleuren[4] = { COL_OFF_ICON, COL_AMBER, COL_GREEN, COL_BLUE };
    static const char *letters[4]    = { "M", "S", "H", "M" };
    static const char *namen[4]      = { "UIT", "SINGLE MODUS", "VASTGEZET", "MULTI MODUS" };

    if (!g_hwnd) return;
    int st = g_multi ? 3 : (AnyLatched() ? 2 : (g_armed ? 1 : 0));
    if (st == g_iconState) return;
    g_iconState = st;

    HICON big   = MakeIcon(GetSystemMetrics(SM_CXICON),   kleuren[st], letters[st]);
    HICON small = MakeIcon(GetSystemMetrics(SM_CXSMICON), kleuren[st], letters[st]);
    SendMessage(g_hwnd, WM_SETICON, ICON_BIG,   (LPARAM)big);
    SendMessage(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)small);
    if (g_iconBig)   DestroyIcon(g_iconBig);
    if (g_iconSmall) DestroyIcon(g_iconSmall);
    g_iconBig = big;
    g_iconSmall = small;

    char titel[64];
    snprintf(titel, sizeof(titel), "memokey - %s", namen[st]);
    SetWindowTextA(g_hwnd, titel);
}

static void Refresh(void)
{
    if (!g_hwnd) return;
    ApplyState();
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static BOOL IsExtended(int vk)
{
    switch (vk) {
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN:
    case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END:
    case VK_PRIOR: case VK_NEXT: case VK_DIVIDE: case VK_NUMLOCK:
    case VK_LWIN: case VK_RWIN: case VK_RCONTROL: case VK_RMENU:
        return TRUE;
    }
    return FALSE;
}

static void KeyName(int vk, char *buf, int size)
{
    switch (vk) {
    case VK_CONTROL: lstrcpynA(buf, "Ctrl",  size); return;
    case VK_SHIFT:   lstrcpynA(buf, "Shift", size); return;
    case VK_MENU:    lstrcpynA(buf, "Alt",   size); return;
    case VK_LWIN:    lstrcpynA(buf, "Win",   size); return;
    case VK_CAPITAL: lstrcpynA(buf, "CapsLock", size); return;
    case VK_ESCAPE:  lstrcpynA(buf, "Esc",   size); return;
    }
    LONG lp = (LONG)MapVirtualKey(vk, MAPVK_VK_TO_VSC) << 16;
    if (IsExtended(vk)) lp |= (1 << 24);
    if (!GetKeyNameTextA(lp, buf, size))
        snprintf(buf, size, "0x%02X", vk);
}

static void AddKey(INPUT *in, int *n, int vk, BOOL up)
{
    INPUT *p = &in[(*n)++];
    ZeroMemory(p, sizeof(*p));
    p->type = INPUT_KEYBOARD;
    p->ki.wVk = (WORD)vk;
    p->ki.wScan = (WORD)MapVirtualKey(vk, MAPVK_VK_TO_VSC);
    if (IsExtended(vk)) p->ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    if (up) p->ki.dwFlags |= KEYEVENTF_KEYUP;
}

/* Stuur de vastgezette modifiers + toets als een combinatie */
static void SendCombo(int vk)
{
    INPUT in[2 * (NMODS + 1)];
    int n = 0;
    char tekst[96] = "";
    char naam[32];

    for (int i = 0; i < NMODS; i++) {
        if (g_latched[i] || g_mouseLatched[i]) {
            AddKey(in, &n, MODS[i].vk, FALSE);
            lstrcatA(tekst, MODS[i].naam);
            lstrcatA(tekst, "+");
        }
    }

    AddKey(in, &n, vk, FALSE);
    AddKey(in, &n, vk, TRUE);

    for (int i = NMODS - 1; i >= 0; i--) {
        if (g_latched[i] || g_mouseLatched[i])
            AddKey(in, &n, MODS[i].vk, TRUE);
    }

    SendInput(n, in, sizeof(INPUT));

    KeyName(vk, naam, sizeof(naam));
    lstrcatA(tekst, naam);
    snprintf(g_laatste, sizeof(g_laatste), "Verstuurd: %s", tekst);
    AddLog(g_laatste);
}

/* Multi-modus: stuur alle gekozen toetsen samen (modifiers eerst, daarna de rest) */
static void SendMulti(void)
{
    INPUT in[2 * MULTI_MAX];
    int n = 0, order[MULTI_MAX], cnt = 0;
    char tekst[110] = "";
    char naam[32];

    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < g_multiCount; i++) {
            BOOL isMod = ModIndex(g_multiKeys[i]) >= 0;
            if ((pass == 0) == isMod)
                order[cnt++] = g_multiKeys[i];
        }

    for (int i = 0; i < cnt; i++) {
        AddKey(in, &n, order[i], FALSE);
        KeyName(order[i], naam, sizeof(naam));
        if (i > 0) lstrcatA(tekst, "+");
        lstrcatA(tekst, naam);
    }

    for (int i = cnt - 1; i >= 0; i--)
        AddKey(in, &n, order[i], TRUE);

    SendInput(n, in, sizeof(INPUT));

    snprintf(g_laatste, sizeof(g_laatste), "Verstuurd: %s", tekst);
    AddLog(g_laatste);
}

/* Multi-modus: een toets toevoegen; bij de laatste wordt alles verstuurd */
static void MultiAdd(int vk)
{
    char naam[32], tekst[64];

    if (g_multiCount >= g_multiMax || MultiHas(vk)) return;
    g_multiKeys[g_multiCount++] = vk;
    g_multiLast = GetTickCount();

    KeyName(vk, naam, sizeof(naam));
    snprintf(tekst, sizeof(tekst), "Multi: %s gekozen (%d/%d)", naam, g_multiCount, g_multiMax);
    AddLog(tekst);

    if (g_multiCount >= g_multiMax) {
        SendMulti();
        MultiReset();
    }
    Refresh();
}

/* ---------- keyboard hook ---------- */

static LRESULT CALLBACK HookProc(int code, WPARAM w, LPARAM l)
{
    if (code < 0) return CallNextHookEx(g_hook, code, w, l);

    KBDLLHOOKSTRUCT *k = (KBDLLHOOKSTRUCT *)l;
    if (k->flags & LLKHF_INJECTED)            /* onze eigen toetsen negeren */
        return CallNextHookEx(g_hook, code, w, l);

    int  vk = Norm((int)k->vkCode);
    BOOL up = (w == WM_KEYUP || w == WM_SYSKEYUP);
    if (vk < 0 || vk > 255) return CallNextHookEx(g_hook, code, w, l);

    if (up) {
        g_down[vk] = FALSE;
        if (g_pendVk == vk) CommitPending();     /* los gedrukt zonder partner: vastzetten */
        Refresh();
        if (g_swallowUp[vk]) { g_swallowUp[vk] = FALSE; return 1; }
        return CallNextHookEx(g_hook, code, w, l);
    }

    BOOL repeat = g_down[vk];
    g_down[vk] = TRUE;
    DWORD now = GetTickCount();
    if (!repeat) {
        char naam[32], tekst[64];
        g_downTick[vk] = now;
        KeyName(vk, naam, sizeof(naam));
        snprintf(tekst, sizeof(tekst), "Toets: %s", naam);
        AddLog(tekst);
        Refresh();
    }
    if (repeat && g_swallowUp[vk]) return 1;

    /* Multi-modus: elke toets (ook Ctrl, Win, Esc...) wordt een deel van de combinatie */
    if (g_multi) {
        if (repeat) return CallNextHookEx(g_hook, code, w, l);
        MultiAdd(vk);
        g_swallowUp[vk] = TRUE;
        Refresh();
        return 1;
    }

    /* Wacht een triggertoets nog op zijn partner? Alleen de partner (binnen de marge) laat hem wachten. */
    if (g_pendVk && !repeat) {
        int partner = (g_pendVk == TRIGGER_A) ? TRIGGER_B : TRIGGER_A;
        if (!(vk == partner && now - g_downTick[g_pendVk] <= TRIGGER_MARGIN_MS))
            CommitPending();
    }

    /* Trigger: A en B tegelijk, binnen de marge van elkaar */
    if ((vk == TRIGGER_A && g_down[TRIGGER_B] && now - g_downTick[TRIGGER_B] <= TRIGGER_MARGIN_MS) ||
        (vk == TRIGGER_B && g_down[TRIGGER_A] && now - g_downTick[TRIGGER_A] <= TRIGGER_MARGIN_MS)) {
        if (!repeat) {
            g_pendVk = 0;
            if (g_armed && !KbLatched()) {
                /* tweede trigger: multi-modus */
                g_armed = FALSE;
                g_multi = TRUE;
                g_multiCount = 0;
                g_multiLast = now;
                g_laatste[0] = 0;
                AddLog("Trigger 2x: multi-modus, kies toetsen");
            } else if (KbLatched()) {
                ClearAll();
                lstrcpyA(g_laatste, "Geannuleerd");
                AddLog("Trigger: geannuleerd, HOLD uit");
            } else {
                g_armed = TRUE;
                g_laatste[0] = 0;
                AddLog("Trigger: single modus");
            }
            Refresh();
        }
        if (vk == TRIGGER_B) { g_swallowUp[vk] = TRUE; return 1; }
        return CallNextHookEx(g_hook, code, w, l);
    }

    /* Annuleren (muistoggles blijven staan) */
    if (vk == CANCEL_KEY && (g_armed || KbLatched())) {
        ClearAll();
        lstrcpyA(g_laatste, "Geannuleerd");
        AddLog("Esc: geannuleerd, HOLD uit");
        g_swallowUp[vk] = TRUE;
        Refresh();
        return 1;
    }

    int mi = ModIndex(vk);

    /* De echte toets van een muistoggle indrukken zet die toggle uit */
    if (mi >= 0 && g_mouseLatched[mi] && !repeat) {
        char tekst[64];
        g_mouseLatched[mi] = FALSE;
        snprintf(tekst, sizeof(tekst), "%s: HOLD uit", MODS[mi].naam);
        AddLog(tekst);
        g_swallowUp[vk] = TRUE;
        Refresh();
        return 1;
    }

    /* Single modus en een triggertoets (Ctrl/Win) alleen: eerst even wachten, het kan de 2e trigger zijn */
    if (g_armed && !repeat && (vk == TRIGGER_A || vk == TRIGGER_B) && mi >= 0) {
        g_pendVk = vk;
        g_swallowUp[vk] = TRUE;
        return 1;
    }

    /* Modifier tijdens single modus: latch aan/uit */
    if (mi >= 0) {
        if (g_armed && !repeat) {
            char tekst[64];
            g_latched[mi] = !g_latched[mi];
            snprintf(tekst, sizeof(tekst), "%s: HOLD %s", MODS[mi].naam, g_latched[mi] ? "aan" : "uit");
            AddLog(tekst);
            g_swallowUp[vk] = TRUE;
            Refresh();
            return 1;
        }
        return CallNextHookEx(g_hook, code, w, l);
    }

    /* Gewone toets: combinatie versturen */
    if (AnyLatched()) {
        SendCombo(vk);
        ClearAll();                 /* muistoggles blijven aan */
        g_swallowUp[vk] = TRUE;
        Refresh();
        return 1;
    }

    if (g_armed) { g_armed = FALSE; Refresh(); }
    return CallNextHookEx(g_hook, code, w, l);
}

/* ---------- GUI ---------- */

static RECT BtnRect(int i)
{
    RECT r;
    r.left   = PAD + i * (BTN_W + BTN_GAP);
    r.top    = BTN_Y;
    r.right  = r.left + BTN_W;
    r.bottom = r.top + BTN_H;
    return r;
}

static RECT CancelRect(void)
{
    RECT r = { PAD, CANCEL_Y, CW - PAD, CANCEL_Y + CANCEL_H };
    return r;
}

static RECT LogButtonRect(void)
{
    RECT r = { CW - 130, LOGHEAD_Y, CW - PAD, LOGHEAD_Y + 26 };
    return r;
}

/* Knop "Uitleg" rechtsboven in de statusbalk */
static RECT UitlegRect(void)
{
    RECT r = { CW - PAD - 18 - 84, BANNER_Y + 10, CW - PAD - 18, BANNER_Y + 38 };
    return r;
}

/* Popup met korte uitleg */
static void ToonUitleg(HWND hwnd)
{
    MessageBoxA(hwnd,
        "memokey houdt een toets (Ctrl, Shift, Alt of Win) voor je vast, "
        "zodat je combinaties met een hand kunt typen.\n\n"
        "SINGLE MODUS\n"
        "1. Druk " TRIGGER_NAAM " tegelijk in.\n"
        "2. Druk een modifier: die blijft vast.\n"
        "3. Druk een gewone toets (bv. W): Ctrl+W wordt verstuurd.\n\n"
        "MULTI-MODUS\n"
        "Druk " TRIGGER_NAAM " nogmaals in single modus. Kies dan het ingestelde "
        "aantal toetsen; na de laatste worden ze samen verstuurd.\n\n"
        "MUISTOGGLE\n"
        "Klik op een modifier-knop: die blijft aan tot je opnieuw klikt of de "
        "echte toets indrukt.\n\n"
        "ANNULEREN\n"
        "Esc, de knop Annuleren, of wachten (multi-modus).\n\n"
        "Het venster mag geminimaliseerd worden, het programma blijft werken.\n"
        "in de taakbalk is de 1e letter van de modus af te lezen aan de letter in het programma-icoon;\n"
        "single --> 's' & oranje en multi --> 'm' & blauw", 
        "memokey - uitleg",
        MB_OK | MB_ICONINFORMATION | MB_TOPMOST);
} 

/* Invoerveld voor het aantal multi-toetsen:  [-]  3  [+] */
static RECT StepPlusRect(void)
{
    RECT r = { CW - PAD - 30, MULTI_Y, CW - PAD, MULTI_Y + 30 };
    return r;
}

static RECT StepValueRect(void)
{
    RECT p = StepPlusRect();
    RECT r = { p.left - 6 - 44, MULTI_Y, p.left - 6, MULTI_Y + 30 };
    return r;
}

static RECT StepMinusRect(void)
{
    RECT v = StepValueRect();
    RECT r = { v.left - 6 - 30, MULTI_Y, v.left - 6, MULTI_Y + 30 };
    return r;
}

static BOOL AnythingActive(void)
{
    return g_armed || AnyLatched() || g_multi;
}

/* Afgeronde rechthoek met vulling en (binnenin getekende) rand */
static void RoundBox(HDC dc, RECT r, COLORREF fill, COLORREF border, int bw, int rad)
{
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = bw > 0 ? CreatePen(PS_INSIDEFRAME, bw, border) : (HPEN)GetStockObject(NULL_PEN);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(b);
    if (bw > 0) DeleteObject(p);
}

static void Txt(HDC dc, const char *t, RECT r, UINT flags, HFONT f, COLORREF c)
{
    SelectObject(dc, f);
    SetTextColor(dc, c);
    DrawTextA(dc, t, -1, &r, flags | DT_SINGLELINE | DT_END_ELLIPSIS);
}

static void Paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(hwnd, &ps);
    RECT cr;
    GetClientRect(hwnd, &cr);

    /* tekenen in het geheugen en in een keer naar het scherm: geen geflikker */
    HDC dc = CreateCompatibleDC(wdc);
    HBITMAP bmp = CreateCompatibleBitmap(wdc, cr.right, cr.bottom);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);

    HBRUSH bg = CreateSolidBrush(COL_BG);
    FillRect(dc, &cr, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);

    HFONT fTitle = CreateFontA(-30, 0, 0, 0, FW_BOLD,     0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    HFONT fSub   = CreateFontA(-17, 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    HFONT fBtn   = CreateFontA(-22, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    HFONT fSmall = CreateFontA(-14, 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    HFONT fHead  = CreateFontA(-14, 0, 0, 0, FW_BOLD,     0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    HFONT fMono  = CreateFontA(-13, 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Consolas");

    /* --- statusbalk --- */
    RECT banner = { PAD, BANNER_Y, CW - PAD, BANNER_Y + BANNER_H };
    const char *titel;
    char sub[220];
    COLORREF fill, tekst, subTekst;

    if (g_multi) {
        titel = "MULTI-MODUS";
        fill = COL_BLUE; tekst = COL_WHITE; subTekst = COL_WHITE;
        snprintf(sub, sizeof(sub), "Kies toets %d van %d.   Gekozen: ", g_multiCount + 1, g_multiMax);
        if (g_multiCount == 0) lstrcatA(sub, "-");
        for (int i = 0; i < g_multiCount; i++) {
            char naam[32];
            KeyName(g_multiKeys[i], naam, sizeof(naam));
            if (i > 0) lstrcatA(sub, " + ");
            lstrcatA(sub, naam);
        }
    } else if (AnyLatched()) {
        titel = "VASTGEZET";
        fill = COL_GREEN; tekst = COL_WHITE; subTekst = COL_WHITE;
        sub[0] = 0;
        for (int i = 0; i < NMODS; i++)
            if (g_latched[i] || g_mouseLatched[i]) {
                if (sub[0]) lstrcatA(sub, " + ");
                lstrcatA(sub, MODS[i].naam);
            }
        lstrcatA(sub, "   -   druk nu een toets");
    } else if (g_armed) {
        titel = "SINGLE MODUS";
        fill = COL_AMBER; tekst = COL_WHITE; subTekst = COL_WHITE;
        lstrcpyA(sub, "Kies Ctrl, Shift, Alt of Win.   Nogmaals " TRIGGER_NAAM ": multi-modus");
    } else {
        titel = "UIT";
        fill = COL_OFF; tekst = COL_TEXT; subTekst = COL_MUTED;
        if (g_laatste[0]) lstrcpyA(sub, g_laatste);
        else lstrcpyA(sub, "Druk " TRIGGER_NAAM " om te beginnen");
    }
    RoundBox(dc, banner, fill, fill, 0, 16);
    RECT t1 = { banner.left + 18, banner.top + 8,  banner.right - 18, banner.top + 50 };
    RECT t2 = { banner.left + 18, banner.top + 50, banner.right - 18, banner.bottom - 8 };
    Txt(dc, titel, t1, DT_LEFT | DT_VCENTER, fTitle, tekst);
    Txt(dc, sub,   t2, DT_LEFT | DT_VCENTER, fSub, subTekst);

    /* --- uitlegknop (rechtsboven in de balk) --- */
    RECT ub = UitlegRect();
    RoundBox(dc, ub, COL_CARD, COL_BORDER, 1, 8);
    Txt(dc, "Uitleg", ub, DT_CENTER | DT_VCENTER, fSmall, COL_TEXT);

    /* --- modifier-knoppen --- */
    for (int i = 0; i < NMODS; i++) {
        RECT r = BtnRect(i);
        BOOL sel = g_latched[i] || g_mouseLatched[i] || (g_multi && MultiHas(MODS[i].vk));
        COLORREF bfill = sel ? COL_GREEN : COL_CARD;
        COLORREF bborder = sel ? COL_GREEN : (g_multi ? COL_BLUE : (g_armed ? COL_AMBER : COL_BORDER));
        int bw = (!sel && (g_multi || g_armed)) ? 4 : 2;
        COLORREF btxt = sel ? COL_WHITE : COL_TEXT;
        RoundBox(dc, r, bfill, bborder, bw, 14);
        if (sel) {
            RECT a = { r.left, r.top + 12, r.right, r.top + 46 };
            RECT b = { r.left, r.top + 46, r.right, r.bottom - 8 };
            Txt(dc, MODS[i].naam, a, DT_CENTER | DT_VCENTER, fBtn, btxt);
            Txt(dc, g_multi ? "gekozen" : "vast", b, DT_CENTER | DT_VCENTER, fSmall, btxt);
        } else {
            Txt(dc, MODS[i].naam, r, DT_CENTER | DT_VCENTER, fBtn, btxt);
        }
    }

    /* --- annuleerknop --- */
    RECT cb = CancelRect();
    BOOL active = AnythingActive();
    RoundBox(dc, cb, COL_CARD, active ? COL_TEXT : RGB(205, 213, 221), 2, 12);
    Txt(dc, "Annuleren - alles loslaten", cb, DT_CENTER | DT_VCENTER, fBtn,
        active ? COL_TEXT : RGB(150, 160, 170));

    /* --- ingedrukte toetsen --- */
    char pressed[256] = "Nu ingedrukt: ";
    BOOL any = FALSE;
    for (int i = 1; i < 256; i++) {
        if (!g_down[i]) continue;
        char naam[32];
        KeyName(i, naam, sizeof(naam));
        if (any) lstrcatA(pressed, " + ");
        lstrcatA(pressed, naam);
        any = TRUE;
    }
    if (!any) lstrcatA(pressed, "-");
    RECT pr = { PAD, PRESS_Y, CW - PAD, PRESS_Y + 24 };
    Txt(dc, pressed, pr, DT_LEFT | DT_VCENTER, fSmall, COL_MUTED);

    /* --- aantal toetsen voor multi-modus: [-] 3 [+] --- */
    {
        RECT lbl = { PAD, MULTI_Y, StepMinusRect().left - 8, MULTI_Y + 30 };
        Txt(dc, "Aantal toetsen in multi-modus:", lbl, DT_LEFT | DT_VCENTER, fSmall, COL_TEXT);

        BOOL lock = g_multi;
        COLORREF bc = lock ? RGB(205, 213, 221) : COL_BORDER;
        COLORREF tc = lock ? RGB(150, 160, 170) : COL_TEXT;
        char num[8];
        snprintf(num, sizeof(num), "%d", g_multiMax);

        RECT rm = StepMinusRect(), rv = StepValueRect(), rp = StepPlusRect();
        RoundBox(dc, rm, COL_CARD, bc, 1, 8);
        RoundBox(dc, rv, COL_CARD, bc, 1, 8);
        RoundBox(dc, rp, COL_CARD, bc, 1, 8);
        Txt(dc, "-", rm, DT_CENTER | DT_VCENTER, fBtn, g_multiMax > MULTI_MIN ? tc : RGB(190, 198, 206));
        Txt(dc, num, rv, DT_CENTER | DT_VCENTER, fHead, tc);
        Txt(dc, "+", rp, DT_CENTER | DT_VCENTER, fBtn, g_multiMax < MULTI_MAX ? tc : RGB(190, 198, 206));
    }

    /* --- logboek (inklapbaar) --- */
    RECT lh = { PAD, LOGHEAD_Y, 250, LOGHEAD_Y + 26 };
    Txt(dc, "debug memory", lh, DT_LEFT | DT_VCENTER, fHead, COL_MUTED);

    RECT lb = LogButtonRect();
    RoundBox(dc, lb, COL_CARD, COL_BORDER, 1, 8);
    Txt(dc, g_logVisible ? "Verbergen" : "Tonen", lb, DT_CENTER | DT_VCENTER, fSmall, COL_TEXT);

    if (g_logVisible) {
        RECT lr = { PAD, LOG_Y, CW - PAD, LOG_Y + LOG_BOX_H };
        RoundBox(dc, lr, COL_CARD, RGB(205, 213, 221), 1, 8);
        for (int i = 0; i < LOG_LINES; i++) {
            if (!g_log[i][0]) continue;
            RECT tr = { lr.left + 10, lr.top + 5 + i * LOG_LH, lr.right - 10, lr.top + 5 + (i + 1) * LOG_LH };
            Txt(dc, g_log[i], tr, DT_LEFT | DT_VCENTER, fMono, i == 0 ? COL_TEXT : COL_MUTED);
        }
    }

    /* --- voetregel: versie links, naam rechts, klein en subtiel --- */
    RECT fl = { PAD, cr.bottom - FOOT_H + 4, 200, cr.bottom - 4 };
    Txt(dc, "memokey " VERSIE, fl, DT_LEFT | DT_VCENTER, fSmall, RGB(150, 150, 150));
    RECT fr = { CW - 260, cr.bottom - FOOT_H + 4, CW - 10, cr.bottom - 4 };
    Txt(dc, "\xA9 Jesse van der Ham", fr, DT_RIGHT | DT_VCENTER, fSmall, RGB(150, 150, 150));

    DeleteObject(fTitle); DeleteObject(fSub); DeleteObject(fBtn);
    DeleteObject(fSmall); DeleteObject(fHead); DeleteObject(fMono);

    BitBlt(wdc, 0, 0, cr.right, cr.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

static void ResizeWindow(HWND hwnd)
{
    RECT r = { 0, 0, CW, ClientH() };
    AdjustWindowRectEx(&r, WIN_STYLE, FALSE, WIN_EXSTYLE);
    SetWindowPos(hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l)
{
    switch (msg) {
    case WM_PAINT:
        Paint(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;          /* klik steelt geen focus van andere app */
    case WM_TIMER:
        if (g_multi && GetTickCount() - g_multiLast > MULTI_TIMEOUT_MS) {
            MultiReset();
            lstrcpyA(g_laatste, "Multi-modus: time-out");
            AddLog("Multi-modus: time-out, geannuleerd");
            Refresh();
        }
        return 0;
    case WM_LBUTTONDOWN: {
        POINT p = { (short)LOWORD(l), (short)HIWORD(l) };

        /* uitleg-popup */
        RECT ub = UitlegRect();
        if (PtInRect(&ub, p)) {
            ToonUitleg(hwnd);
            return 0;
        }

        /* annuleerknop: laat echt alles los, ook muistoggles */
        RECT cb = CancelRect();
        if (PtInRect(&cb, p)) {
            if (AnythingActive()) {
                ClearAll();
                for (int i = 0; i < NMODS; i++) g_mouseLatched[i] = FALSE;
                lstrcpyA(g_laatste, "Geannuleerd");
                AddLog("Knop: geannuleerd, HOLD uit");
                Refresh();
            }
            return 0;
        }

        /* logboek in- of uitklappen */
        RECT lb = LogButtonRect();
        if (PtInRect(&lb, p)) {
            g_logVisible = !g_logVisible;
            ResizeWindow(hwnd);
            Refresh();
            return 0;
        }

        /* aantal multi-toetsen aanpassen (niet tijdens multi-modus) */
        RECT sm = StepMinusRect(), sp = StepPlusRect();
        if (PtInRect(&sm, p) || PtInRect(&sp, p)) {
            if (!g_multi) {
                if (PtInRect(&sm, p) && g_multiMax > MULTI_MIN) g_multiMax--;
                if (PtInRect(&sp, p) && g_multiMax < MULTI_MAX) g_multiMax++;
                Refresh();
            }
            return 0;
        }

        /* modifier-knoppen */
        for (int i = 0; i < NMODS; i++) {
            RECT r = BtnRect(i);
            if (!PtInRect(&r, p)) continue;

            if (g_multi) {
                MultiAdd(MODS[i].vk);
                return 0;
            }

            char tekst[64];
            g_mouseLatched[i] = !g_mouseLatched[i];   /* echte toggle: blijft aan tot je weer klikt */
            g_armed = FALSE;
            g_pendVk = 0;
            g_laatste[0] = 0;
            snprintf(tekst, sizeof(tekst), "Knop %s: HOLD %s",
                     MODS[i].naam, g_mouseLatched[i] ? "aan" : "uit");
            AddLog(tekst);
            Refresh();
            return 0;
        }
        return 0;
    }
    case WM_CLOSE:
        /* Voorkomt dat het programma per ongeluk stopt: minimaliseren kan altijd. */
        if (MessageBoxA(hwnd,
                "Als je het programma afsluit, werkt het programma niet meer.\n\n"
                "Wil je alleen het venster wegdoen? Gebruik dan de knop Minimaliseren.\n\n"
                "Echt afsluiten?",
                "memokey afsluiten", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
            return 0;
        break;
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, w, l);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    (void)prev; (void)cmd; (void)show;

    WNDCLASSA wc = {0};
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = inst;
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = "memokeyWnd";
    RegisterClassA(&wc);

    RECT r = { 0, 0, CW, ClientH() };
    AdjustWindowRectEx(&r, WIN_STYLE, FALSE, WIN_EXSTYLE);

    g_hwnd = CreateWindowExA(WIN_EXSTYLE, wc.lpszClassName, "memokey", WIN_STYLE,
                             100, 100,
                             r.right - r.left, r.bottom - r.top,
                             NULL, NULL, inst, NULL);
    ApplyState();
    ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
    SetTimer(g_hwnd, 1, 250, NULL);    /* controleert de time-out van de multi-modus */

    g_hook = SetWindowsHookExA(WH_KEYBOARD_LL, HookProc, inst, 0);
    if (!g_hook) {
        MessageBoxA(NULL, "Keyboard hook mislukt.", "memokey", MB_ICONERROR);
        return 1;
    }

    MSG m;
    while (GetMessage(&m, NULL, 0, 0)) {
        TranslateMessage(&m);
        DispatchMessage(&m);
    }
    UnhookWindowsHookEx(g_hook);
    return 0;
}