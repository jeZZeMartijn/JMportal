/* MediaPad - eenvoudige standalone editie, gebaseerd op ControlPad.
   Experimentele Windows Precision Touchpad-versie.
   Compileer met MinGW-w64:
   gcc MediaPad.c -std=c11 -O2 -municode -mwindows -o MediaPad.exe -lhid -lole32 -luuid -lgdi32 -lshell32 -lcomctl32 -lm

   BELANGRIJK: normale muisklikken worden NIET onderschept. Daardoor kan
   de derde tik OOK als normale klik bij Windows aankomen. Dit is een
   testversie; shuffle, repeat en tijdlijn zijn bewust verwijderd.
*/
#ifndef UNICODE
#define UNICODE
#endif
#define _UNICODE
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <commctrl.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <hidusage.h>
#include <stdlib.h>
#include <math.h>
#include <wchar.h>

#define WM_TRAY (WM_APP+1)
#define MAX_F 10
#define TAP_LIMIT 260
#define DEFAULT_TRIPLE_MS 600
#define MIN_TRIPLE_MS 350
#define MAX_TRIPLE_MS 1500
#define MOVE_LIMIT .035f
#define LIFT_LIMIT 110
#define FEEDBACK_MS 2500

typedef struct { int used,id; float x,y,sx,sy; ULONGLONG start,last; int moved; } Finger;
static Finger finger[MAX_F];
static HWND window, hEnabled, hStatus, hLog, hTiming, hTimingText, hReset, hSmaller, hLarger;
static HFONT uiFont;
static HWND hTabs,hInfo,hInstructions,hZoneLabel,hLogLabel;
static int page=1; /* 0 bediening, 1 zones, 2 debugging, 3 info */
static int tripleMs=DEFAULT_TRIPLE_MS;
static BOOL enabled=TRUE;
static int showTouch=1;
static RECT padRect={40,170,640,480};
static NOTIFYICONDATAW nid;
static HICON iconNormal,iconFeedback,iconPrev,iconPlay,iconNext;
static ULONGLONG feedbackEnd;
static int lastZone=-1,tapCount;
static ULONGLONG lastTap,firstTap;
static WCHAR feedback[80]=L"MediaPad";

enum { Z_NONE, Z_PREV, Z_PLAY, Z_NEXT, Z_SEEK };

typedef struct {float x,y,w,h;} Zone;
static Zone zones[4]={{0.f,.15f,.05f,.65f},{.30f,.20f,.40f,.25f},
                      {.95f,.15f,.05f,.65f},{0.f,.90f,1.f,.10f}};
static BOOL snapEnabled=TRUE,gridVisible=TRUE;
static HWND hSnap,hGrid,hAlignRow,hAlignCol;
static int selected=-1,dragMode=0,dragEdges=0;
static float dragX,dragY;
static Zone dragStart;
static WCHAR iniPath[MAX_PATH];
static float clampf(float v,float lo,float hi){return v<lo?lo:v>hi?hi:v;}
static int zoneAt(float x,float y){
    for(int i=3;i>=0;i--)if(x>=zones[i].x && x<=zones[i].x+zones[i].w &&
        y>=zones[i].y && y<=zones[i].y+zones[i].h)return i+1;
    return Z_NONE;
}
static void saveZones(void){
    WritePrivateProfileStringW(L"zones",L"layoutversie",L"4",iniPath);
    WCHAR key[16],value[100];
    for(int i=0;i<4;i++){
        swprintf(key,16,L"zone%d",i);
        swprintf(value,100,L"%d %d %d %d",(int)(zones[i].x*10000),
            (int)(zones[i].y*10000),(int)(zones[i].w*10000),(int)(zones[i].h*10000));
        WritePrivateProfileStringW(L"zones",key,value,iniPath);
    }
}
static void loadZones(void){
    if(GetPrivateProfileIntW(L"zones",L"layoutversie",0,iniPath)!=4)return;
    WCHAR key[16],value[100];int x,y,w,h;
    for(int i=0;i<4;i++){
        swprintf(key,16,L"zone%d",i);
        GetPrivateProfileStringW(L"zones",key,L"",value,100,iniPath);
        if(swscanf(value,L"%d %d %d %d",&x,&y,&w,&h)==4 &&
           x>=0 && y>=0 && w>=500 && h>=500 && x+w<=10000 && y+h<=10000){
            zones[i]=(Zone){x/10000.f,y/10000.f,w/10000.f,h/10000.f};
        }
    }
}
/* Word-achtig magnetisch uitlijnen: randen, middenlijnen en andere zones.
   De drempel is 1.5% van de touchpad, geen vast raster van 5%. */
static float bestSnap(float value,int axis,int skip,float *distance){
    float best=value;
    float targets[16];int count=0;
    targets[count++]=0.f;targets[count++]=.5f;targets[count++]=1.f;
    for(int i=0;i<4;i++)if(i!=skip){
        Zone z=zones[i];float a=axis==0?z.x:z.y;
        float b=axis==0?z.w:z.h;
        targets[count++]=a;targets[count++]=a+b*.5f;targets[count++]=a+b;
    }
    for(int i=0;i<count;i++){
        float d=fabsf(targets[i]-value);
        if(d<*distance){*distance=d;best=targets[i];}
    }
    return best;
}
static void smartSnap(Zone *z,int mode,int edges){
    const float threshold=.015f;
    if(mode==1){
        float dx=threshold,dy=threshold;
        float xs[]={z->x,z->x+z->w*.5f,z->x+z->w};
        float ys[]={z->y,z->y+z->h*.5f,z->y+z->h};
        float sx=z->x,sy=z->y;
        for(int k=0;k<3;k++){
            float d=dx,t=bestSnap(xs[k],0,selected,&d);
            if(d<dx){dx=d;sx=z->x+t-xs[k];}
            d=dy;t=bestSnap(ys[k],1,selected,&d);
            if(d<dy){dy=d;sy=z->y+t-ys[k];}
        }
        z->x=clampf(sx,0,1-z->w);z->y=clampf(sy,0,1-z->h);
    }else if(mode==2){
        if(edges&1){float d=threshold,t=bestSnap(z->x,0,selected,&d);
            if(d<threshold && t<z->x+z->w-.05f){float end=z->x+z->w;z->x=t;z->w=end-t;}}
        if(edges&2){float d=threshold,t=bestSnap(z->x+z->w,0,selected,&d);
            if(d<threshold && t>z->x+.05f)z->w=t-z->x;}
        if(edges&4){float d=threshold,t=bestSnap(z->y,1,selected,&d);
            if(d<threshold && t<z->y+z->h-.05f){float end=z->y+z->h;z->y=t;z->h=end-t;}}
        if(edges&8){float d=threshold,t=bestSnap(z->y+z->h,1,selected,&d);
            if(d<threshold && t>z->y+.05f)z->h=t-z->y;}
    }
}
static void alignZones(BOOL vertical){
    for(int i=0;i<4;i++){
        Zone *z=&zones[i];
        if(vertical){z->x=.5f-z->w*.5f;z->y=.02f+i*.245f;z->h=.22f;}
        else {z->x=.02f+i*.245f;z->y=.5f-z->h*.5f;z->w=.22f;}
        z->x=clampf(z->x,0,1-z->w);z->y=clampf(z->y,0,1-z->h);
    }
    selected=-1;saveZones();InvalidateRect(window,&padRect,FALSE);
}
static void editZone(UINT msg,int px,int py){
    POINT pt={px,py};
    float x=clampf((float)(px-padRect.left)/(padRect.right-padRect.left),0,1);
    float y=clampf((float)(py-padRect.top)/(padRect.bottom-padRect.top),0,1);
    if(msg==WM_LBUTTONDOWN){
        if(!PtInRect(&padRect,pt))return;
        dragEdges=0;
        if(selected>=0){
            Zone z=zones[selected];float tol=.018f;
            if(x>=z.x-tol && x<=z.x+z.w+tol && y>=z.y-tol && y<=z.y+z.h+tol){
                if(fabsf(x-z.x)<tol)dragEdges|=1;
                if(fabsf(x-(z.x+z.w))<tol)dragEdges|=2;
                if(fabsf(y-z.y)<tol)dragEdges|=4;
                if(fabsf(y-(z.y+z.h))<tol)dragEdges|=8;
            }
        }
        if(dragEdges)dragMode=2;
        else {int z=zoneAt(x,y);selected=z?z-1:-1;dragMode=selected>=0?1:0;}
        if(dragMode){dragX=x;dragY=y;dragStart=zones[selected];SetCapture(window);}
    }else if(dragMode && selected>=0){
        Zone o=dragStart,*z=&zones[selected];
        if(dragMode==1){
            z->x=clampf(o.x+x-dragX,0,1-o.w);
            z->y=clampf(o.y+y-dragY,0,1-o.h);
        }else{
            if(dragEdges&1){z->x=clampf(o.x+x-dragX,0,o.x+o.w-.05f);z->w=o.x+o.w-z->x;}
            if(dragEdges&2)z->w=clampf(o.w+x-dragX,.05f,1-o.x);
            if(dragEdges&4){z->y=clampf(o.y+y-dragY,0,o.y+o.h-.05f);z->h=o.y+o.h-z->y;}
            if(dragEdges&8)z->h=clampf(o.h+y-dragY,.05f,1-o.y);
        }
        if(snapEnabled)smartSnap(z,dragMode,dragEdges);
        if(msg==WM_LBUTTONUP){dragMode=0;ReleaseCapture();saveZones();}
    }
    InvalidateRect(window,&padRect,FALSE);
}
/* Kleine eigen systeemvakiconen, volledig in Win32 GDI gemaakt. */
static HICON makeIcon(const WCHAR *label,COLORREF bg){
    HDC screen=GetDC(NULL),dc=CreateCompatibleDC(screen);
    HBITMAP color=CreateCompatibleBitmap(screen,32,32);
    HBITMAP mask=CreateBitmap(32,32,1,1,NULL);
    HGDIOBJ old=SelectObject(dc,color);
    RECT r={0,0,32,32};HBRUSH brush=CreateSolidBrush(bg);
    FillRect(dc,&r,brush);DeleteObject(brush);
    SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(255,255,255));
    HFONT font=CreateFontW(-18,0,0,0,FW_BOLD,0,0,0,DEFAULT_CHARSET,0,0,
        CLEARTYPE_QUALITY,0,L"Segoe UI");
    HGDIOBJ oldFont=SelectObject(dc,font);
    DrawTextW(dc,label,-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
    SelectObject(dc,oldFont);DeleteObject(font);
    SelectObject(dc,old);DeleteDC(dc);ReleaseDC(NULL,screen);
    HDC mdc=CreateCompatibleDC(NULL);HGDIOBJ om=SelectObject(mdc,mask);
    PatBlt(mdc,0,0,32,32,BLACKNESS);SelectObject(mdc,om);DeleteDC(mdc);
    ICONINFO ii={0};ii.fIcon=TRUE;ii.hbmMask=mask;ii.hbmColor=color;
    HICON result=CreateIconIndirect(&ii);
    DeleteObject(mask);DeleteObject(color);return result;
}
static void updateTimingText(void){
    WCHAR text[100];swprintf(text,100,L"Max. tijd voor 3 tikken: %d ms",tripleMs);
    if(hTimingText)SetWindowTextW(hTimingText,text);
}

static void setTrayIcon(HICON icon,const WCHAR *tip) {
    nid.uFlags=NIF_ICON|NIF_TIP;
    nid.hIcon=icon;
    wcsncpy(nid.szTip,tip,127);nid.szTip[127]=0;
    Shell_NotifyIconW(NIM_MODIFY,&nid);
    /* Het pictogram in de venstertaakbalk verandert tegelijk mee. */
    SendMessageW(window,WM_SETICON,ICON_SMALL,(LPARAM)icon);
    SendMessageW(window,WM_SETICON,ICON_BIG,(LPARAM)icon);
}
static void showFeedback(const WCHAR *text,HICON actionIcon) {
    wcsncpy(feedback,text,79);feedback[79]=0;
    feedbackEnd=GetTickCount64()+FEEDBACK_MS;
    setTrayIcon(actionIcon?actionIcon:iconFeedback,feedback);
    if(hLog){SendMessageW(hLog,LB_INSERTSTRING,0,(LPARAM)feedback);
      if(SendMessageW(hLog,LB_GETCOUNT,0,0)>80)SendMessageW(hLog,LB_DELETESTRING,80,0);}
}
static void mediaKey(WORD vk) {
    INPUT in[2]={0};
    in[0].type=in[1].type=INPUT_KEYBOARD;
    in[0].ki.wVk=in[1].ki.wVk=vk;
    in[1].ki.dwFlags=KEYEVENTF_KEYUP;
    SendInput(2,in,sizeof(INPUT));
}
/* Spotify-sneltoetsen vereisen een actief Spotify-venster.
   Zoek op procesnaam in plaats van op de veranderlijke venstertitel. */
/* Alleen de drie universele Windows-mediatoetsen, geen vensterwissel. */
static void executeZone(int zone,float tapX){
    (void)tapX;
    switch(zone){
    case Z_PREV:mediaKey(VK_MEDIA_PREV_TRACK);showFeedback(L"Vorig nummer",iconPrev);break;
    case Z_PLAY:mediaKey(VK_MEDIA_PLAY_PAUSE);showFeedback(L"Afspelen / pauzeren",iconPlay);break;
    case Z_NEXT:mediaKey(VK_MEDIA_NEXT_TRACK);showFeedback(L"Volgend nummer",iconNext);break;
    case Z_SEEK:{
        float d=fabsf(tapX-.5f)*2.f;
        if(d<.08f)return;
        int count=1+(int)(d*4.f);if(count>5)count=5;
        int cmd=tapX<.5f?APPCOMMAND_MEDIA_REWIND:APPCOMMAND_MEDIA_FAST_FORWARD;
        for(int i=0;i<count;i++)SendMessageW(window,WM_APPCOMMAND,(WPARAM)window,MAKELPARAM(0,cmd));
        showFeedback(tapX<.5f?L"Terugspoelen (Windows)":L"Vooruitspoelen (Windows)",iconFeedback);
        break;
    }
    }
}
static Finger *findFinger(int id) {
    for(int i=0;i<MAX_F;i++)if(finger[i].used && finger[i].id==id)return &finger[i];
    return NULL;
}
static void releaseFinger(Finger *f) {
    if(!f || !f->used)return;
    f->used=0;
    ULONGLONG now=GetTickCount64();
    if(f->moved || now-f->start>TAP_LIMIT){tapCount=0;lastZone=-1;return;}
    int zone=zoneAt(f->sx,f->sy);
    if(zone==Z_NONE || !enabled){tapCount=0;lastZone=-1;return;}
    if(zone==lastZone && now-firstTap<=(ULONGLONG)tripleMs)tapCount++;
    else {tapCount=1;firstTap=now;}
    lastZone=zone;lastTap=now;
    if(tapCount>=3){tapCount=0;lastZone=-1;firstTap=0;executeZone(zone,f->sx);
        if(hStatus)SetWindowTextW(hStatus,feedback);
    }
}
static void touch(int id,float x,float y) {
    Finger *f=findFinger(id);
    ULONGLONG now=GetTickCount64();
    if(!f){
        for(int i=0;i<MAX_F;i++)if(!finger[i].used){f=&finger[i];break;}
        if(!f)return;
        ZeroMemory(f,sizeof(*f));f->used=1;f->id=id;
        f->sx=x;f->sy=y;f->start=now;
    }
    f->x=x;f->y=y;f->last=now;
    if(fabsf(x-f->sx)>MOVE_LIMIT || fabsf(y-f->sy)>MOVE_LIMIT){
        f->moved=1;tapCount=0;lastZone=-1;
    }
}
static int compareLinks(const void *a,const void *b){return *(const USHORT*)a-*(const USHORT*)b;}
static void parseReport(PHIDP_PREPARSED_DATA pre,HIDP_VALUE_CAPS *caps,USHORT n,PCHAR data,ULONG size) {
    USHORT links[32];int countLinks=0;LONG maxX=0,maxY=0;ULONG contacts=0;
    for(USHORT i=0;i<n;i++){
        USHORT usage=caps[i].IsRange?caps[i].Range.UsageMin:caps[i].NotRange.Usage;
        if(caps[i].UsagePage==1 && usage==0x30)maxX=caps[i].LogicalMax;
        if(caps[i].UsagePage==1 && usage==0x31)maxY=caps[i].LogicalMax;
        if(caps[i].UsagePage==0x0d && usage==0x51 && countLinks<32){
            USHORT link=caps[i].LinkCollection;int exists=0;
            for(int j=0;j<countLinks;j++)if(links[j]==link)exists=1;
            if(!exists)links[countLinks++]=link;
        }
    }
    if(maxX<=0 || maxY<=0)return;
    qsort(links,countLinks,sizeof(links[0]),compareLinks);
    HidP_GetUsageValue(HidP_Input,0x0d,0,0x54,&contacts,pre,data,size);
    for(int i=0;i<countLinks;i++){
        if(contacts && (ULONG)i>=contacts)break;
        ULONG id=0,x=0,y=0;USAGE on[16];ULONG non=16;int tip=0;
        USHORT link=links[i];
        if(HidP_GetUsageValue(HidP_Input,0x0d,link,0x51,&id,pre,data,size)!=HIDP_STATUS_SUCCESS)continue;
        if(HidP_GetUsages(HidP_Input,0x0d,link,on,&non,pre,data,size)==HIDP_STATUS_SUCCESS)
            for(ULONG j=0;j<non;j++)if(on[j]==0x42)tip=1;
        if(!tip){if(contacts)releaseFinger(findFinger((int)id));continue;}
        if(HidP_GetUsageValue(HidP_Input,1,link,0x30,&x,pre,data,size)!=HIDP_STATUS_SUCCESS)continue;
        if(HidP_GetUsageValue(HidP_Input,1,link,0x31,&y,pre,data,size)!=HIDP_STATUS_SUCCESS)continue;
        touch((int)id,(float)x/maxX,(float)y/maxY);
    }
}
static void handleRaw(HRAWINPUT handle) {
    UINT size=0,preSize=0;
    if(GetRawInputData(handle,RID_INPUT,NULL,&size,sizeof(RAWINPUTHEADER))!=0 || !size)return;
    RAWINPUT *raw=malloc(size);if(!raw)return;
    if(GetRawInputData(handle,RID_INPUT,raw,&size,sizeof(RAWINPUTHEADER))==size && raw->header.dwType==RIM_TYPEHID){
        GetRawInputDeviceInfoW(raw->header.hDevice,RIDI_PREPARSEDDATA,NULL,&preSize);
        PHIDP_PREPARSED_DATA pre=preSize?malloc(preSize):NULL;
        HIDP_CAPS info;
        if(pre && GetRawInputDeviceInfoW(raw->header.hDevice,RIDI_PREPARSEDDATA,pre,&preSize)!=(UINT)-1 &&
           HidP_GetCaps(pre,&info)==HIDP_STATUS_SUCCESS && info.NumberInputValueCaps){
            USHORT n=info.NumberInputValueCaps;
            HIDP_VALUE_CAPS *caps=malloc(n*sizeof(*caps));
            if(caps && HidP_GetValueCaps(HidP_Input,caps,&n,pre)==HIDP_STATUS_SUCCESS){
                for(DWORD i=0;i<raw->data.hid.dwCount;i++)
                    parseReport(pre,caps,n,(PCHAR)raw->data.hid.bRawData+i*raw->data.hid.dwSizeHid,raw->data.hid.dwSizeHid);
            }
            free(caps);
        }
        free(pre);
    }
    free(raw);
}

static void paintPad(HDC dc){
    HBRUSH white=CreateSolidBrush(RGB(250,250,250));
    FillRect(dc,&padRect,white);DeleteObject(white);
    FrameRect(dc,&padRect,(HBRUSH)GetStockObject(BLACK_BRUSH));
    const WCHAR *names[]={L"Vorig",L"Play / Pauze",L"Volgend"};
    int width=padRect.right-padRect.left,height=padRect.bottom-padRect.top;
    SetBkMode(dc,TRANSPARENT);
    if(page==1 && gridVisible){
        HPEN pen=CreatePen(PS_DOT,1,RGB(220,225,232));HGDIOBJ old=SelectObject(dc,pen);
        for(int j=1;j<20;j++){
            int gx=padRect.left+width*j/20,gy=padRect.top+height*j/20;
            MoveToEx(dc,gx,padRect.top,NULL);LineTo(dc,gx,padRect.bottom);
            MoveToEx(dc,padRect.left,gy,NULL);LineTo(dc,padRect.right,gy);
        }
        SelectObject(dc,old);DeleteObject(pen);
    }
    for(int i=0;i<4;i++){
        RECT r={padRect.left+(int)(zones[i].x*width),padRect.top+(int)(zones[i].y*height),
                padRect.left+(int)((zones[i].x+zones[i].w)*width),padRect.top+(int)((zones[i].y+zones[i].h)*height)};
        HBRUSH b=CreateSolidBrush(i==selected?RGB(175,216,255):RGB(216,232,247));FillRect(dc,&r,b);DeleteObject(b);
        FrameRect(dc,&r,(HBRUSH)GetStockObject(GRAY_BRUSH));
        DrawTextW(dc,names[i],-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
        if(i==selected && page==1){
            HBRUSH grip=CreateSolidBrush(RGB(30,144,255));
            for(int gx=0;gx<3;gx++)for(int gy=0;gy<3;gy++){
                if(gx==1 && gy==1)continue;
                int cx=r.left+(r.right-r.left)*gx/2;
                int cy=r.top+(r.bottom-r.top)*gy/2;
                RECT box={cx-5,cy-5,cx+5,cy+5};FillRect(dc,&box,grip);
            }
            DeleteObject(grip);
        }
    }
    /* Live contactpunten uit de echte touchpad-rapporten. */
    if(showTouch){
        HBRUSH dot=CreateSolidBrush(RGB(20,125,225));
        HGDIOBJ oldBrush=SelectObject(dc,dot);
        HGDIOBJ oldPen=SelectObject(dc,GetStockObject(NULL_PEN));
        for(int i=0;i<MAX_F;i++)if(finger[i].used){
            int x=padRect.left+(int)(finger[i].x*width);
            int y=padRect.top+(int)(finger[i].y*height);
            Ellipse(dc,x-9,y-9,x+9,y+9);
        }
        SelectObject(dc,oldPen);SelectObject(dc,oldBrush);DeleteObject(dot);
    }
}
static void applyFont(HWND h){if(h && uiFont)SendMessageW(h,WM_SETFONT,(WPARAM)uiFont,TRUE);}
static HWND uiControl(const WCHAR *cls,const WCHAR *text,DWORD style,int x,int y,int w,int h,int id,HINSTANCE inst){
    HWND c=CreateWindowW(cls,text,WS_CHILD|WS_VISIBLE|style,x,y,w,h,window,(HMENU)(INT_PTR)id,inst,NULL);
    applyFont(c);return c;
}
static void defaultZones(void){
    zones[0]=(Zone){0.f,.15f,.05f,.65f};
    zones[1]=(Zone){.30f,.20f,.40f,.25f};
    zones[2]=(Zone){.95f,.15f,.05f,.65f};
    zones[3]=(Zone){0.f,.90f,1.f,.10f};
    selected=-1;saveZones();InvalidateRect(window,&padRect,FALSE);
}
static void resizeSelected(float factor){
    if(selected<0)return;
    Zone *z=&zones[selected];float cx=z->x+z->w*.5f,cy=z->y+z->h*.5f;
    float w=clampf(z->w*factor,.05f,1.f),h=clampf(z->h*factor,.05f,1.f);
    z->x=clampf(cx-w*.5f,0,1-w);z->y=clampf(cy-h*.5f,0,1-h);z->w=w;z->h=h;
    saveZones();InvalidateRect(window,&padRect,FALSE);
}
static void createUi(HINSTANCE inst){
    uiFont=CreateFontW(-17,0,0,0,FW_NORMAL,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
    hTabs=uiControl(WC_TABCONTROLW,L"",WS_CLIPSIBLINGS,20,15,620,34,300,inst);
    const WCHAR *tabs[]={L"Bediening",L"Zones",L"Debugging",L"Info"};
    for(int i=0;i<4;i++){
        TCITEMW item={0};item.mask=TCIF_TEXT;item.pszText=(WCHAR*)tabs[i];
        TabCtrl_InsertItem(hTabs,i,&item);
    }
    TabCtrl_SetCurSel(hTabs,page);
    hEnabled=uiControl(L"BUTTON",L"MediaPad actief",BS_AUTOCHECKBOX,40,65,185,28,101,inst);
    SendMessageW(hEnabled,BM_SETCHECK,BST_CHECKED,0);
    hInstructions=uiControl(L"STATIC",L"Drie tikken op een zone = mediaactie. Normale muisbediening blijft werken.",0,40,102,600,24,0,inst);
    hZoneLabel=uiControl(L"STATIC",L"Selecteer een zone. Versleep om te verplaatsen, blauwe vierkantjes om te schalen.",0,40,136,600,24,0,inst);
    hStatus=uiControl(L"STATIC",L"Status: actief",0,40,505,600,26,0,inst);
    hReset=uiControl(L"BUTTON",L"Standaardindeling",BS_PUSHBUTTON,40,543,175,32,201,inst);
    hSmaller=uiControl(L"BUTTON",L"Zone kleiner",BS_PUSHBUTTON,225,543,145,32,202,inst);
    hLarger=uiControl(L"BUTTON",L"Zone groter",BS_PUSHBUTTON,380,543,145,32,203,inst);
    hSnap=uiControl(L"BUTTON",L"Magnetisch uitlijnen",BS_AUTOCHECKBOX,40,585,200,26,210,inst);
    SendMessageW(hSnap,BM_SETCHECK,BST_CHECKED,0);
    hGrid=uiControl(L"BUTTON",L"Hulpraster tonen",BS_AUTOCHECKBOX,250,585,175,26,211,inst);
    SendMessageW(hGrid,BM_SETCHECK,BST_CHECKED,0);
    hAlignRow=uiControl(L"BUTTON",L"Op rij",BS_PUSHBUTTON,40,621,175,30,212,inst);
    hAlignCol=uiControl(L"BUTTON",L"Op kolom",BS_PUSHBUTTON,225,621,175,30,213,inst);
    hTimingText=uiControl(L"STATIC",L"",0,40,597,600,22,0,inst);
    hTiming=uiControl(TRACKBAR_CLASSW,L"",TBS_HORZ|TBS_NOTICKS,40,626,600,32,102,inst);
    SendMessageW(hTiming,TBM_SETRANGE,TRUE,MAKELPARAM(MIN_TRIPLE_MS,MAX_TRIPLE_MS));
    SendMessageW(hTiming,TBM_SETPOS,TRUE,tripleMs);updateTimingText();
    hLogLabel=uiControl(L"STATIC",L"Laatste acties",0,40,76,600,22,0,inst);
    hLog=CreateWindowExW(WS_EX_CLIENTEDGE,L"LISTBOX",L"",WS_CHILD|WS_VISIBLE|WS_VSCROLL|LBS_NOINTEGRALHEIGHT,
        40,105,600,510,window,NULL,inst,NULL);applyFont(hLog);
    hInfo=uiControl(L"STATIC",
        L"MediaPad\n\nDrie tikken binnen dezelfde zone bedienen je muziek.\n"
        L"Vorig nummer, afspelen/pauzeren en volgend nummer gebruiken Windows-mediatoetsen.\n\n"
        L"Zones zijn verplaatsbaar en schaalbaar. Je instellingen worden opgeslagen in MediaPad.ini.\n\n"
        L"Geen Spotify API, geen extra runtime, geen vensterwisselingen.",
        SS_LEFT,40,85,590,250,0,inst);
}

static void showPage(int p){
    page=p;
    BOOL controls=(p==0 || p==1);
    ShowWindow(hEnabled,controls?SW_SHOW:SW_HIDE);
    ShowWindow(hInstructions,controls?SW_SHOW:SW_HIDE);
    ShowWindow(hStatus,controls?SW_SHOW:SW_HIDE);
    ShowWindow(hZoneLabel,p==1?SW_SHOW:SW_HIDE);
    ShowWindow(hReset,p==1?SW_SHOW:SW_HIDE);
    ShowWindow(hSmaller,p==1?SW_SHOW:SW_HIDE);
    ShowWindow(hLarger,p==1?SW_SHOW:SW_HIDE);
    ShowWindow(hSnap,p==1?SW_SHOW:SW_HIDE);
    ShowWindow(hGrid,p==1?SW_SHOW:SW_HIDE);
    ShowWindow(hAlignRow,p==1?SW_SHOW:SW_HIDE);
    ShowWindow(hAlignCol,p==1?SW_SHOW:SW_HIDE);
    ShowWindow(hTiming,p==0?SW_SHOW:SW_HIDE);
    ShowWindow(hTimingText,p==0?SW_SHOW:SW_HIDE);
    ShowWindow(hLog,p==2?SW_SHOW:SW_HIDE);
    ShowWindow(hLogLabel,p==2?SW_SHOW:SW_HIDE);
    ShowWindow(hInfo,p==3?SW_SHOW:SW_HIDE);
    InvalidateRect(window,NULL,TRUE);
}
static LRESULT CALLBACK proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg){
    case WM_INPUT:handleRaw((HRAWINPUT)lp);break;
    case WM_LBUTTONDOWN:if(page==1)editZone(msg,GET_X_LPARAM(lp),GET_Y_LPARAM(lp));return 0;
    case WM_MOUSEMOVE:if(page==1 && dragMode)editZone(msg,GET_X_LPARAM(lp),GET_Y_LPARAM(lp));return 0;
    case WM_LBUTTONUP:if(page==1 && dragMode)editZone(msg,GET_X_LPARAM(lp),GET_Y_LPARAM(lp));return 0;
    case WM_NOTIFY:
        if(((NMHDR*)lp)->hwndFrom==hTabs && ((NMHDR*)lp)->code==TCN_SELCHANGE){
            showPage(TabCtrl_GetCurSel(hTabs));return 0;
        }
        break;
    case WM_HSCROLL:
        if((HWND)lp==hTiming){
            tripleMs=(int)SendMessageW(hTiming,TBM_GETPOS,0,0);
            if(tripleMs<MIN_TRIPLE_MS)tripleMs=MIN_TRIPLE_MS;
            if(tripleMs>MAX_TRIPLE_MS)tripleMs=MAX_TRIPLE_MS;
            updateTimingText();tapCount=0;lastZone=-1;
            WCHAR value[20];swprintf(value,20,L"%d",tripleMs);
            WritePrivateProfileStringW(L"MediaPad",L"tripleMs",value,iniPath);
        }
        return 0;
    case WM_COMMAND:
        if(LOWORD(wp)==101){enabled=SendMessageW(hEnabled,BM_GETCHECK,0,0)==BST_CHECKED;
            tapCount=0;lastZone=-1;return 0;}
        if(LOWORD(wp)==210){snapEnabled=SendMessageW(hSnap,BM_GETCHECK,0,0)==BST_CHECKED;return 0;}
        if(LOWORD(wp)==211){gridVisible=SendMessageW(hGrid,BM_GETCHECK,0,0)==BST_CHECKED;
            InvalidateRect(hwnd,&padRect,FALSE);return 0;}
        if(LOWORD(wp)==212){alignZones(FALSE);return 0;}
        if(LOWORD(wp)==213){alignZones(TRUE);return 0;}
        if(LOWORD(wp)==201){
            if(MessageBoxW(hwnd,L"Standaardindeling herstellen?",L"MediaPad",MB_YESNO|MB_ICONQUESTION)==IDYES)defaultZones();return 0;
        }
        if(LOWORD(wp)==202){resizeSelected(.9f);return 0;}
        if(LOWORD(wp)==203){resizeSelected(1.1f);return 0;}
        if(LOWORD(wp)==100){DestroyWindow(hwnd);return 0;}
        break;
    case WM_PAINT:{
        PAINTSTRUCT ps;HDC dc=BeginPaint(hwnd,&ps);
        HDC mem=CreateCompatibleDC(dc);
        RECT client;GetClientRect(hwnd,&client);
        HBITMAP bmp=CreateCompatibleBitmap(dc,client.right,client.bottom);
        HGDIOBJ old=SelectObject(mem,bmp);
        FillRect(mem,&client,(HBRUSH)(COLOR_BTNFACE+1));
        if(page<=1)paintPad(mem);
        if(page<=1)BitBlt(dc,padRect.left,padRect.top,padRect.right-padRect.left,padRect.bottom-padRect.top,
               mem,padRect.left,padRect.top,SRCCOPY);
        SelectObject(mem,old);DeleteObject(bmp);DeleteDC(mem);
        EndPaint(hwnd,&ps);return 0;
    }
    case WM_CLOSE:DestroyWindow(hwnd);return 0;
    case WM_TIMER:{
        ULONGLONG now=GetTickCount64();
        for(int i=0;i<MAX_F;i++)if(finger[i].used && now-finger[i].last>LIFT_LIMIT)releaseFinger(&finger[i]);
        if(feedbackEnd && now>=feedbackEnd){feedbackEnd=0;setTrayIcon(iconNormal,L"MediaPad");}
        if(IsWindowVisible(hwnd) && page<=1)InvalidateRect(hwnd,&padRect,FALSE);
        break;
    }
    case WM_TRAY:
        if(lp==WM_LBUTTONDBLCLK){ShowWindow(hwnd,SW_SHOW);SetForegroundWindow(hwnd);return 0;}
        if(lp==WM_RBUTTONUP){
            POINT p;GetCursorPos(&p);HMENU menu=CreatePopupMenu();
            AppendMenuW(menu,MF_STRING,100,L"Afsluiten");
            SetForegroundWindow(hwnd);TrackPopupMenu(menu,TPM_RIGHTBUTTON,p.x,p.y,0,hwnd,NULL);
            DestroyMenu(menu);
        }break;
    case WM_DESTROY:
        KillTimer(hwnd,1);if(uiFont)DeleteObject(uiFont);Shell_NotifyIconW(NIM_DELETE,&nid);
        {HICON icons[]={iconNormal,iconFeedback,iconPrev,iconPlay,iconNext};
         for(int i=0;i<5;i++)if(icons[i])DestroyIcon(icons[i]);}
        PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE previous,PWSTR cmd,int show) {
    (void)previous;(void)cmd;(void)show;
    HANDLE mutex=CreateMutexW(NULL,TRUE,L"MediaPad.SingleInstance");
    if(GetLastError()==ERROR_ALREADY_EXISTS)return 0;
    SetProcessDPIAware();
    GetModuleFileNameW(NULL,iniPath,MAX_PATH-4);
    WCHAR *ext=wcsrchr(iniPath,L'.');if(ext)wcscpy(ext,L".ini");
    loadZones();
    tripleMs=GetPrivateProfileIntW(L"MediaPad",L"tripleMs",DEFAULT_TRIPLE_MS,iniPath);
    if(tripleMs<MIN_TRIPLE_MS)tripleMs=MIN_TRIPLE_MS;
    if(tripleMs>MAX_TRIPLE_MS)tripleMs=MAX_TRIPLE_MS;
    INITCOMMONCONTROLSEX icc={sizeof(icc),ICC_BAR_CLASSES|ICC_TAB_CLASSES|ICC_STANDARD_CLASSES};InitCommonControlsEx(&icc);
    WNDCLASSW wc={0};wc.hInstance=instance;wc.lpfnWndProc=proc;wc.lpszClassName=L"MediaPadHidden";
    wc.hbrBackground=(HBRUSH)(COLOR_BTNFACE+1);wc.hCursor=LoadCursorW(NULL,IDC_ARROW);
    if(!RegisterClassW(&wc))return 1;
    window=CreateWindowExW(0,wc.lpszClassName,L"MediaPad",WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX,
        CW_USEDEFAULT,CW_USEDEFAULT,685,735,NULL,NULL,instance,NULL);
    if(!window)return 1;
    createUi(instance);showPage(page);ShowWindow(window,SW_SHOW);UpdateWindow(window);
    iconNormal=makeIcon(L"MP",RGB(25,89,155));
    iconFeedback=makeIcon(L"!",RGB(95,105,120));
    iconPrev=makeIcon(L"<<",RGB(25,105,180));
    iconPlay=makeIcon(L">||",RGB(28,145,100));
    iconNext=makeIcon(L">>",RGB(25,105,180));
    ZeroMemory(&nid,sizeof(nid));nid.cbSize=sizeof(nid);nid.hWnd=window;nid.uID=1;
    nid.uFlags=NIF_ICON|NIF_TIP|NIF_MESSAGE;nid.uCallbackMessage=WM_TRAY;
    nid.hIcon=iconNormal;wcscpy(nid.szTip,L"MediaPad");
    Shell_NotifyIconW(NIM_ADD,&nid);
    SendMessageW(window,WM_SETICON,ICON_SMALL,(LPARAM)iconNormal);
    SendMessageW(window,WM_SETICON,ICON_BIG,(LPARAM)iconNormal);
    RAWINPUTDEVICE rid={0x0d,0x05,RIDEV_INPUTSINK,window};
    if(!RegisterRawInputDevices(&rid,1,sizeof(rid))){
        MessageBoxW(NULL,L"Touchpad Raw Input kon niet worden geregistreerd.",L"MediaPad",MB_ICONERROR);
        DestroyWindow(window);return 1;
    }
    SetTimer(window,1,30,NULL);
    MSG msg;while(GetMessageW(&msg,NULL,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);}
    if(mutex)CloseHandle(mutex);
    return 0;
}
