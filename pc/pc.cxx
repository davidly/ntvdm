#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <string>
#include "crt.hxx"

static HANDLE input, output;
static Screen screen{};
static int cursor=-1;
static const uint32_t *pixels;
static CRT *crt;
static constexpr wchar_t privateTitle[]=L"Local\\IBMPCScreen-";
static constexpr DWORD reportSize=50*81+1;

static int error(const wchar_t *action) {
    DWORD code=GetLastError();
    wchar_t msg[512];
    swprintf_s(msg,L"%s (Windows error %lu)",action,code);
    MessageBoxW(nullptr,msg,L"IBM PC",MB_ICONERROR);
    return 1;
}

static int screenRows=0;

// ntvdm sends DOS video cells as Unicode. Reverse that mapping once so
// every screen character, including the low graphical symbols, uses the ROM.
static std::array<uint8_t,65536> makeGlyphs() {
    std::array<uint8_t,65536> result;
    result.fill('?');
    const wchar_t low[]=L" ☺☻♥♦♣♠•◘○◙♂♀♪♫☼►◄↕‼¶§▬↨↑↓→←∟↔▲▼";
    for (int i=1;i<256;++i) {
        char byte=char(i);
        wchar_t wc;
        if (i<32) wc=low[i];
        else if (i==127) wc=L'⌂';
        else if (!MultiByteToWideChar(437,0,&byte,1,&wc,1)) continue;
        result[wc]=uint8_t(i);
    }
    result[0]=0;
    return result;
}

static bool refresh() {
    static const auto glyphs=makeGlyphs();
    CONSOLE_SCREEN_BUFFER_INFO info;
    CONSOLE_CURSOR_INFO caret;
    CHAR_INFO chars[80*50];
    if (!GetConsoleScreenBufferInfo(output,&info) || !GetConsoleCursorInfo(output,&caret))
        return false;
    SHORT rows=info.dwSize.Y;
    if (rows<25 || rows>50) return false;
    SMALL_RECT rect={0,0,79,SHORT(rows-1)};
    if (!ReadConsoleOutputW(output,chars,{80,rows},{0,0},&rect) ||
        rect.Right!=79 || rect.Bottom!=rows-1) return false;
    int pos=caret.bVisible && GetTickCount64()%534<267 ?
        info.dwCursorPosition.Y*80+info.dwCursorPosition.X : -1;
    bool changed=!pixels || pos!=cursor || rows!=screenRows;
    cursor=pos;
    screenRows=rows;
    for (int i=0;i<80*rows;++i) {
        WORD attr=chars[i].Attributes;
        if (attr&COMMON_LVB_REVERSE_VIDEO) attr=WORD((attr&15)*16+((attr>>4)&15));
        Cell cell={glyphs[chars[i].Char.UnicodeChar],uint8_t(attr)};
        auto& prev=screen[i];
        if (prev.glyph!=cell.glyph || prev.attr!=cell.attr) changed=true;
        prev=cell;
    }
    if (changed) pixels=crt->render(screen,rows,cursor);
    return changed;
}

// Send physical make/break events as well as text. DOS apps such as Works
// use standalone Alt and poll raw scans even when there is no WM_CHAR.
static BYTE pressed[256]{};
static void key(UINT vk, LPARAM flags, bool down) {
    if (vk>=256) return;
    WORD scan=WORD((flags>>16)&255);
    bool extended=(flags&(1<<24))!=0;
    UINT side=vk;
    if (vk==VK_SHIFT) side=scan==0x36?VK_RSHIFT:VK_LSHIFT;
    if (vk==VK_CONTROL) side=extended?VK_RCONTROL:VK_LCONTROL;
    if (vk==VK_MENU) side=extended?VK_RMENU:VK_LMENU;
    pressed[side]=down?128:0;
    pressed[VK_SHIFT]=pressed[VK_LSHIFT]|pressed[VK_RSHIFT];
    pressed[VK_CONTROL]=pressed[VK_LCONTROL]|pressed[VK_RCONTROL];
    pressed[VK_MENU]=pressed[VK_LMENU]|pressed[VK_RMENU];

    DWORD mods=extended?ENHANCED_KEY:0;
    if (pressed[VK_SHIFT]) mods|=SHIFT_PRESSED;
    if (pressed[VK_LCONTROL]) mods|=LEFT_CTRL_PRESSED;
    if (pressed[VK_RCONTROL]) mods|=RIGHT_CTRL_PRESSED;
    if (pressed[VK_LMENU]) mods|=LEFT_ALT_PRESSED;
    if (pressed[VK_RMENU]) mods|=RIGHT_ALT_PRESSED;
    if (GetKeyState(VK_CAPITAL)&1) mods|=CAPSLOCK_ON;
    if (GetKeyState(VK_NUMLOCK)&1) mods|=NUMLOCK_ON;
    if (GetKeyState(VK_SCROLL)&1) mods|=SCROLLLOCK_ON;

    INPUT_RECORD rec{};
    rec.EventType=KEY_EVENT;
    auto& k=rec.Event.KeyEvent;
    k.bKeyDown=down;
    k.wRepeatCount=1;
    k.wVirtualKeyCode=WORD(vk);
    k.wVirtualScanCode=scan;
    k.dwControlKeyState=mods;
    if (down) {
        BYTE state[256];
        memcpy(state,pressed,sizeof(state));
        state[VK_CAPITAL]|=GetKeyState(VK_CAPITAL)&1;
        state[VK_NUMLOCK]|=GetKeyState(VK_NUMLOCK)&1;
        wchar_t text[8];
        if (ToUnicode(vk,scan,state,text,8,0)>0) k.uChar.UnicodeChar=text[0];
    }
    DWORD written;
    for (int i=0;i<(down?LOWORD(flags):1);++i)
        WriteConsoleInputW(input,&rec,1,&written);
}

static void toggleFullscreen(HWND hwnd) {
    static WINDOWPLACEMENT saved{sizeof(WINDOWPLACEMENT)};
    LONG_PTR style=GetWindowLongPtrW(hwnd,GWL_STYLE);
    constexpr UINT flags=SWP_FRAMECHANGED|SWP_NOOWNERZORDER;
    if (style & WS_OVERLAPPEDWINDOW) {
        MONITORINFO monitor{sizeof(MONITORINFO)};
        if (!GetWindowPlacement(hwnd,&saved) ||
            !GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor)) return;
        const RECT& r=monitor.rcMonitor;
        SetWindowLongPtrW(hwnd,GWL_STYLE,style & ~LONG_PTR(WS_OVERLAPPEDWINDOW));
        SetWindowPos(hwnd,HWND_TOP,r.left,r.top,r.right-r.left,r.bottom-r.top,flags);
    } else {
        SetWindowLongPtrW(hwnd,GWL_STYLE,style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd,&saved);
        SetWindowPos(hwnd,nullptr,0,0,0,0,flags|SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER);
    }
}

static LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SYSKEYDOWN:
        case WM_KEYDOWN:
            if (wp==VK_F11) {
                if (!(lp & (1<<30))) toggleFullscreen(hwnd);
            } else key(UINT(wp),lp,true);
            return 0;
        case WM_SYSKEYUP:
        case WM_KEYUP:
            if (wp!=VK_F11) key(UINT(wp),lp,false);
            return 0;
        case WM_KILLFOCUS:
            for (UINT vk=1;vk<256;++vk) {
                if (!pressed[vk] || vk==VK_SHIFT || vk==VK_MENU || vk==VK_CONTROL) continue;
                UINT scan=MapVirtualKeyW(vk,MAPVK_VK_TO_VSC_EX);
                UINT code=vk==VK_LSHIFT || vk==VK_RSHIFT ? VK_SHIFT :
                          vk==VK_LCONTROL || vk==VK_RCONTROL ? VK_CONTROL :
                          vk==VK_LMENU || vk==VK_RMENU ? VK_MENU : vk;
                key(code,LPARAM((scan&255)<<16)|(scan>255?1<<24:0),false);
            }
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint;
            HDC dc=BeginPaint(hwnd,&paint);
            RECT rc;
            GetClientRect(hwnd,&rc);
            int w=std::min(rc.right,rc.bottom*4/3), h=w*3/4;
            int x=(rc.right-w)/2,y=(rc.bottom-h)/2;
            if (pixels && w>0 && h>0) {
                BITMAPINFO bmi{};
                bmi.bmiHeader={sizeof(BITMAPINFOHEADER),CRT::width,-CRT::height,1,32,BI_RGB};
                SetStretchBltMode(dc,HALFTONE);
                SetBrushOrgEx(dc,0,0,nullptr);
                StretchDIBits(dc,x,y,w,h,0,0,CRT::width,CRT::height,pixels,&bmi,DIB_RGB_COLORS,SRCCOPY);
                ExcludeClipRect(dc,x,y,x+w,y+h);
            }
            FillRect(dc,&rc,(HBRUSH)GetStockObject(BLACK_BRUSH));
            EndPaint(hwnd,&paint);
            return 0;
        }
        case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}

static bool start(const std::wstring& path, std::wstring cmd, PROCESS_INFORMATION& pi,
                  wchar_t *title=nullptr) {
    STARTUPINFOW si{};
    si.cb=sizeof(si);
    if (title) {
        si.lpTitle=title;
        si.dwFlags=STARTF_USECOUNTCHARS;
        si.dwXCountChars=80;
        si.dwYCountChars=25;
    }
    if (!CreateProcessW(path.c_str(),cmd.data(),nullptr,nullptr,FALSE,
                        title ? CREATE_NO_WINDOW : 0,nullptr,nullptr,&si,&pi)) return false;
    CloseHandle(pi.hThread);
    return true;
}

static int waitFor(PROCESS_INFORMATION& pi) {
    WaitForSingleObject(pi.hProcess,INFINITE);
    DWORD result=1;
    GetExitCodeProcess(pi.hProcess,&result);
    CloseHandle(pi.hProcess);
    return int(result);
}

// The private console disappears on exit. Preserve diagnostics, -p reports
// and short-lived programs' final text for an interactive caller.
static void saveFinalText(const wchar_t *name) {
    std::wstring text;
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(output,&info)) return;
    for (SHORT row=0; row<info.dwSize.Y && row<50; ++row) {
        wchar_t line[80];
        DWORD count=0;
        if (!ReadConsoleOutputCharacterW(output,line,80,{0,row},&count)) break;
        while (count && line[count-1]==L' ') --count;
        text.append(line,count);
        text+=L"\n";
    }
    size_t end=text.find_last_not_of(L"\r\n");
    if (end==std::wstring::npos) return;
    text.resize(end+1);
    text+=L"\n";
    HANDLE mapping=OpenFileMappingW(FILE_MAP_WRITE,FALSE,name);
    if (!mapping) return;
    auto dest=static_cast<wchar_t*>(MapViewOfFile(mapping,FILE_MAP_WRITE,0,0,0));
    if (dest) {
        wcscpy_s(dest,reportSize,text.c_str());
        UnmapViewOfFile(dest);
    }
    CloseHandle(mapping);
}

static int run(const std::wstring& emulator,const std::wstring& command, bool performance, const wchar_t *name) {
    SetProcessDPIAware();
    input=GetStdHandle(STD_INPUT_HANDLE);
    output=GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFOEX info{};
    info.cbSize=sizeof(info);
    if (!GetConsoleScreenBufferInfoEx(output,&info)) return error(L"Cannot open private console");
    info.dwSize=info.dwMaximumWindowSize={80,25};
    info.srWindow={0,0,80,25};
    info.wAttributes=7;
    SetConsoleScreenBufferInfoEx(output,&info);
    SMALL_RECT full={0,0,79,24};
    SetConsoleWindowInfo(output,TRUE,&full);
    SetConsoleScreenBufferSize(output,{80,25});
    if (!GetConsoleScreenBufferInfoEx(output,&info) || info.dwSize.X!=80 || info.dwSize.Y!=25)
        return error(L"Cannot set private console to 80 x 25");
    SetConsoleOutputCP(437);
    SetConsoleCP(437);
    SetConsoleMode(output,ENABLE_PROCESSED_OUTPUT|ENABLE_WRAP_AT_EOL_OUTPUT|
                          ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    HINSTANCE instance=GetModuleHandleW(nullptr);
    auto resource=FindResourceW(instance,MAKEINTRESOURCEW(101),RT_RCDATA);
    auto font=static_cast<const uint8_t*>(LockResource(LoadResource(instance,resource)));
    if (!font || SizeofResource(instance,resource)!=2048) return error(L"Missing character ROM");
    CRT display(font);
    crt=&display;
    WNDCLASSW wc{};
    wc.hInstance=instance;
    wc.lpfnWndProc=windowProc;
    wc.lpszClassName=L"IBMPCCRT";
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    wc.style=CS_HREDRAW|CS_VREDRAW;
    if (!RegisterClassW(&wc)) return error(L"Cannot register window");
    RECT area{};
    SystemParametersInfoW(SPI_GETWORKAREA,0,&area,0);
    int scale=std::min({320L,(area.right-area.left)*9/40,(area.bottom-area.top)*9/30});
    RECT rect={0,0,4*scale,3*scale};
    AdjustWindowRect(&rect,WS_OVERLAPPEDWINDOW,FALSE);
    HWND hwnd=CreateWindowW(wc.lpszClassName,L"IBM PC",WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,CW_USEDEFAULT,rect.right-rect.left,rect.bottom-rect.top,
        nullptr,nullptr,instance,nullptr);
    if (!hwnd) return error(L"Cannot create CRT window");
    PROCESS_INFORMATION child{};
    if (!start(emulator,command,child)) return error(L"Cannot launch ntvdm.exe");
    ULONGLONG started=GetTickCount64();
    ShowWindow(hwnd,SW_SHOW);
    bool done=false;
    while (!done) {
        if (WaitForSingleObject(child.hProcess,0)==WAIT_OBJECT_0) break;
        if (refresh()) InvalidateRect(hwnd,nullptr,FALSE);
        MsgWaitForMultipleObjects(1,&child.hProcess,FALSE,25,QS_ALLINPUT);
        MSG msg;
        while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            if (msg.message==WM_QUIT) { done=true; break; }
            DispatchMessageW(&msg);
        }
    }
    if (done) TerminateProcess(child.hProcess,1);
    int result=waitFor(child);
    if (!done && (performance || result || GetTickCount64()-started<500)) saveFinalText(name);
    return result;
}

int wmain(int argc,wchar_t **argv) {
    wchar_t filename[32768];
    if (!GetModuleFileNameW(nullptr,filename,32768)) return error(L"Cannot locate pc.exe");
    std::wstring dir(filename);
    dir.resize(dir.find_last_of(L'\\')+1);
    std::wstring emulator=dir+L"ntvdm.exe";
    if (GetFileAttributesW(emulator.c_str())==INVALID_FILE_ATTRIBUTES)
        emulator=dir+L"..\\ntvdm.exe";

    // Keep the original tail, including empty arguments and embedded quotes.
    const wchar_t *tail=GetCommandLineW();
    bool quoted=false;
    while (*tail && (quoted || (*tail!=L' ' && *tail!=L'\t'))) {
        if (*tail==L'"') quoted=!quoted;
        ++tail;
    }
    bool performance=false, help=argc==1, mode=false;
    for (int i=1; i<argc && (argv[i][0]=='-' || argv[i][0]=='/'); ++i) {
        switch (argv[i][1]) {
            case 'p': case 'P': case 'm': case 'M': performance=true; break;
            case '?': case 'v': case 'V': help=true; break;
            case 'C': case 'c': mode=true; break;
        }
    }
    // Default to video memory even for guests that never call the video BIOS.
    // Keep the private buffer on exit so short-lived commands can return text.
    std::wstring command=L"\""+emulator+L"\"";
    if (!help) command+=mode ? L" -d" : L" -C -d";
    command+=tail;
    STARTUPINFOW si{};
    GetStartupInfoW(&si);
    if (si.lpTitle && !wcsncmp(si.lpTitle,privateTitle,wcslen(privateTitle)))
        return run(emulator,command,performance,si.lpTitle);

    // A console-subsystem process started with CREATE_NO_WINDOW gets a real,
    // invisible console. Its child shares that console, never the caller's.
    PROCESS_INFORMATION pi{};
    if (help) {
        if (!start(emulator,command,pi)) return error(L"Cannot launch ntvdm.exe");
        return waitFor(pi);
    }
    // Use the private console title to identify the return buffer without
    // consuming any command-line arguments or inheriting standard handles.
    std::wstring name=privateTitle+std::to_wstring(GetCurrentProcessId());
    HANDLE mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,
                                      reportSize*sizeof(wchar_t),name.c_str());
    if (!mapping || GetLastError()==ERROR_ALREADY_EXISTS) return error(L"Cannot create output buffer");
    if (!start(filename,GetCommandLineW(),pi,name.data())) return error(L"Cannot start IBM PC");
    int result=waitFor(pi);
    auto text=static_cast<const wchar_t*>(MapViewOfFile(mapping,FILE_MAP_READ,0,0,0));
    if (text) {
        wprintf(L"%.*ls",int(reportSize),text);
        UnmapViewOfFile(text);
    }
    CloseHandle(mapping);
    return result;
}
