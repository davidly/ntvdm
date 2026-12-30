// SDL2 host for the in-process DOS machine.
#define SDL_MAIN_HANDLED
#if defined(_MSC_VER) && defined(__clang__) && __clang_major__ >= 22
// Load Clang's built-in _m_prefetch before SDL2 can define its fallback.
#include <intrin.h>
#endif
#include <SDL.h>
#include <deque>
#include <set>
#include "crt.hxx"
#include "font.inc"
#include "keyboard.hxx"
#include "host.hxx"
#include "pit.hxx"
#ifdef PC_SMOKE
#include "smoke.hxx"
#endif

namespace pc {
Mouse pointer;
static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *monitor,*board;
static bool visible=true,paint=true,dirty=true;
static int windowWidth,windowHeight;
static bool windowKeyboard;
static Keyboard keyboard;
static std::deque<TerminalKey> input;
static std::set<SDL_Keycode> held,latched;
static SDL_Keycode clicked;
static Uint32 repeatAt,lastPoll,lastFrame,lastPresent;
static bool caps,num,scroll;

static int kittyKey(SDL_Keycode k) {
    if (k>=SDLK_F1 && k<=SDLK_F12) return 57364+k-SDLK_F1;
    if (k>=SDLK_KP_1 && k<=SDLK_KP_9) return 57400+k-SDLK_KP_1;
    switch (k) {
        case SDLK_BACKSPACE: return 127;
        case SDLK_INSERT: return 57348;
        case SDLK_DELETE: return 57349;
        case SDLK_LEFT: return 57350;
        case SDLK_RIGHT: return 57351;
        case SDLK_UP: return 57352;
        case SDLK_DOWN: return 57353;
        case SDLK_PAGEUP: return 57354;
        case SDLK_PAGEDOWN: return 57355;
        case SDLK_HOME: return 57356;
        case SDLK_END: return 57357;
        case SDLK_CAPSLOCK: return 57358;
        case SDLK_SCROLLLOCK: return 57359;
        case SDLK_NUMLOCKCLEAR: return 57360;
        case SDLK_KP_0: return 57399;
        case SDLK_KP_PERIOD: return 57409;
        case SDLK_KP_DIVIDE: return 57410;
        case SDLK_KP_MULTIPLY: return 57411;
        case SDLK_KP_MINUS: return 57412;
        case SDLK_KP_PLUS: return 57413;
        case SDLK_KP_ENTER: return 57414;
        case SDLK_LSHIFT: return 57441;
        case SDLK_LCTRL: return 57442;
        case SDLK_LALT: return 57443;
        case SDLK_RSHIFT: return 57447;
        case SDLK_RCTRL: return 57448;
        case SDLK_RALT: return 57449;
    }
    return k>0 && k<128 ? k : 0;
}

bool ready() { return !input.empty(); }

bool next(TerminalKey &key) {
    if (!ready()) return false;
    key=input.front();
    input.pop_front();
    return true;
}

static bool down(SDL_Keycode k) {
    return held.count(k) || latched.count(k) || clicked==k;
}

static void send(SDL_Keycode k,bool press,bool repeat=false) {
    unsigned code=kittyKey(k);
    if (!code || (repeat && input.size()>=32)) return;
    dirty=true;
    if (press && !repeat) {
        if (k==SDLK_CAPSLOCK) caps=!caps;
        if (k==SDLK_NUMLOCKCLEAR) num=!num;
        if (k==SDLK_SCROLLLOCK) scroll=!scroll;
    }
    bool shift=down(SDLK_LSHIFT)||down(SDLK_RSHIFT);
    bool alt=down(SDLK_LALT)||down(SDLK_RALT);
    bool ctrl=down(SDLK_LCTRL)||down(SDLK_RCTRL);
    // With Num Lock off the PC keypad sends navigation scan codes.
    if ((!num || shift) && code>=57399 && code<=57409) {
        static const unsigned nav[]={57425,57424,57420,57422,57417,57427,57418,57423,57419,57421,57426};
        code=nav[code-57399];
    }
    TerminalKey event;
    event.key=code;
    event.mods=unsigned(shift) | (alt<<1) | (ctrl<<2) | (caps<<6) | (num<<7);
    event.event=!press ? 3 : repeat ? 2 : 1;
    input.push_back(event);
}

static void releaseMouse() {
    if (clicked) {
        auto k=clicked;
        clicked=0;
        if (!down(k)) send(k,false);
    }
    while (!latched.empty()) {
        auto k=*latched.begin();
        latched.erase(k);
        if (!down(k)) send(k,false);
    }
}

static void mouse(SDL_Keycode k) {
    if (!k) return;
    if (k==SDLK_LSHIFT || k==SDLK_RSHIFT || k==SDLK_LCTRL || k==SDLK_LALT) {
        if (!latched.erase(k)) latched.insert(k);
        if (!held.count(k)) send(k,down(k));
    } else {
        clicked=k;
        repeatAt=SDL_GetTicks()+450;
        send(k,true);
    }
}

static int height() { return CRT::height+(visible ? Keyboard::height : 0); }

static void resize() {
    SDL_RenderSetLogicalSize(renderer,CRT::width,height());
    if (!(SDL_GetWindowFlags(window)&SDL_WINDOW_FULLSCREEN)) {
        SDL_Rect area{0,0,1280,960};
        SDL_GetDisplayUsableBounds(SDL_GetWindowDisplayIndex(window),&area);
        float scale=std::min({1.f,area.w*.95f/CRT::width,(area.h-60.f)/height()});
        SDL_SetWindowSize(window,int(CRT::width*scale),int(height()*scale));
        SDL_SetWindowPosition(window,SDL_WINDOWPOS_CENTERED,SDL_WINDOWPOS_CENTERED);
    }
    paint=dirty=true;
}

// One mono square wave. SDL owns the callback thread. Changes to the
// oscillator from the CPU thread are protected by the device lock.
class Speaker {
    static constexpr int rate=48000;
    SDL_AudioDeviceID device=0;
    bool unavailable=false;
    unsigned divisor=0,phase=0,bellSamples=0;
    int level=0;

    static void SDLCALL callback(void *data,Uint8 *buffer,int bytes) {
        auto &s=*static_cast<Speaker *>(data);
        auto samples=reinterpret_cast<Sint16 *>(buffer);
        for (int i=0;i<bytes/2;++i) {
            unsigned count=s.divisor;
            if (s.bellSamples) {
                --s.bellSamples;
                count=1331; // BIOS bell, about 896 Hz
            }
            int target=0;
            if (count && count*rate>2*PIT::hz) {
                unsigned period=count*rate;
                target=s.phase<period/2 ? 3000 : -3000;
                s.phase+=PIT::hz;
                if (s.phase>=period) s.phase-=period;
            }
            // Soften the square wave edges and decay to zero on release.
            s.level=(3*s.level+target)/4;
            samples[i]=Sint16(s.level);
        }
    }

    bool open() {
        if (device) return true;
        if (unavailable) return false;
        SDL_AudioSpec spec{};
        spec.freq=rate;
        spec.format=AUDIO_S16SYS;
        spec.channels=1;
        spec.samples=256;
        spec.callback=callback;
        spec.userdata=this;
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
            device=SDL_OpenAudioDevice(nullptr,0,&spec,nullptr,0);
        if (!device) {
            fprintf(stderr,"PC speaker unavailable: %s\n",SDL_GetError());
            unavailable=true;
            return false;
        }
        SDL_PauseAudioDevice(device,0);
        return true;
    }
public:
    void set(unsigned count,bool bell) {
        if ((!device && !bell && !count) || !open()) return;
        SDL_LockAudioDevice(device);
        if (bell) bellSamples=rate/10;
        else divisor=count;
        phase=0;
        SDL_UnlockAudioDevice(device);
    }
    void close() {
        if (!device) return;
        // A DOS program can print BEL immediately before terminating.
        Uint32 start=SDL_GetTicks();
        while (SDL_GetTicks()-start<150) {
            SDL_LockAudioDevice(device);
            bool pending=bellSamples!=0;
            SDL_UnlockAudioDevice(device);
            if (!pending) break;
            SDL_Delay(5);
        }
        SDL_CloseAudioDevice(device);
    }
};

static Speaker speaker;
void tone(unsigned divisor) { speaker.set(divisor,false); }
void bell() { speaker.set(0,true); }

void close() {
    speaker.close();
    SDL_DestroyTexture(board);
    SDL_DestroyTexture(monitor);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
}

bool open() {
#ifdef PC_SMOKE
    if (!smokeCGA() || !smokeVGA() || !smokeRaster()) {
        fprintf(stderr,"Video scanline test failed\n");
        return false;
    }
#endif
    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_WINDOWS_NO_CLOSE_ON_ALT_F4,"1");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY,"linear");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        window=SDL_CreateWindow("IBM PC",SDL_WINDOWPOS_CENTERED,SDL_WINDOWPOS_CENTERED,
            800,600,SDL_WINDOW_RESIZABLE|SDL_WINDOW_ALLOW_HIGHDPI|SDL_WINDOW_HIDDEN);
        if (window) renderer=SDL_CreateRenderer(window,-1,0);
        if (renderer) {
            monitor=SDL_CreateTexture(renderer,SDL_PIXELFORMAT_RGB888,SDL_TEXTUREACCESS_STREAMING,CRT::width,CRT::height);
            board=SDL_CreateTexture(renderer,SDL_PIXELFORMAT_RGB888,SDL_TEXTUREACCESS_STREAMING,CRT::width,Keyboard::height);
        }
    }
    if (!monitor || !board) {
        fprintf(stderr,"IBM PC: %s\n",SDL_GetError());
        close();
        return false;
    }
    resize();
    SDL_ShowWindow(window);
    SDL_StopTextInput();
    return true;
}

// Windows accelerates relative PS/2 motion independently of the host.
// Once captured, SDL must keep reporting deltas beyond the CRT edges.
static bool captured=false, released=false;
static int remainderX=0,remainderY=0;

static void capturePointer(bool enable) {
    if (captured==enable) return;
#ifndef PC_SMOKE
    // The headless test driver supplies synthetic relative events itself.
    if (SDL_SetRelativeMouseMode(enable ? SDL_TRUE : SDL_FALSE)) {
        fprintf(stderr,"Relative mouse: %s\n",SDL_GetError());
        return;
    }
#endif
    captured=enable;
    released=!enable;
    SDL_SetWindowTitle(window,enable ? "IBM PC - Ctrl+F12 releases mouse" : "IBM PC");
    remainderX=remainderY=0;
    if (!enable) {
        for (int i=0;i<3;++i) pointer.button(i,false);
        pointer.leave();
    }
}

static void relativeMotion(int dx,int dy) {
    // Preserve fractional mickeys when scaling slow movements.
    remainderX+=dx*640;
    remainderY-=dy*pointer.height;
    int x=remainderX/CRT::width, y=remainderY/CRT::height;
    remainderX%=CRT::width;
    remainderY%=CRT::height;
    if (x || y) pointer.ps2.send(x,y,pointer.buttons);
}

static void trackPointer(int x,int y) {
    int u,v;
    if (CRT::locate(x,y,pointer.height,u,v)) {
        if (!pointer.inside) pointer.dirty=true;
        pointer.inside=true;
        if (!released) pointer.move(u,v);
    } else pointer.leave();
}

static void mouseButton(const SDL_MouseButtonEvent &event) {
    int index=event.button==SDL_BUTTON_LEFT ? 0 : event.button==SDL_BUTTON_RIGHT ? 1 :
              event.button==SDL_BUTTON_MIDDLE ? 2 : -1;
    if (index<0) return;
    bool press=event.type==SDL_MOUSEBUTTONDOWN;
    if (!captured) trackPointer(event.x,event.y);
    if (!press) {
        pointer.button(index,false); // release even after dragging off the CRT
        if (index==0 && clicked) releaseMouse();
    } else if (captured || pointer.inside) {
        if (pointer.ps2.enabled) capturePointer(true);
        pointer.button(index,true);
    } else if (index==0 && visible) {
        mouse(keyboard.hit(event.x,event.y));
    }
}

bool poll() {
    Uint32 now=SDL_GetTicks();
    if (now-lastPoll<4) return true;
    lastPoll=now;
    if (!pointer.ps2.enabled) {
        capturePointer(false);
        released=false;
    }
    SDL_Event e;
#ifdef PC_SMOKE
    while (smokePoll(window,&e)) {
#else
    while (SDL_PollEvent(&e)) {
#endif
        if (e.type==SDL_QUIT) return false;
        if (e.type==SDL_WINDOWEVENT) {
            paint=true;
            if (e.window.event==SDL_WINDOWEVENT_LEAVE) pointer.leave();
            if (e.window.event==SDL_WINDOWEVENT_FOCUS_LOST) {
                capturePointer(false);
                releaseMouse();
                pointer.leave();
                for (int i=0;i<3;++i) pointer.button(i,false);
                while (!held.empty()) {
                    auto k=*held.begin();
                    held.erase(k);
                    send(k,false);
                }
            }
        } else if (e.type==SDL_KEYDOWN || e.type==SDL_KEYUP) {
            auto k=e.key.keysym.sym;
            bool press=e.type==SDL_KEYDOWN;
            if (k==SDLK_F11 || k==SDLK_F12) {
                if (!press || e.key.repeat) continue;
                if (k==SDLK_F12) {
                    if (pointer.ps2.enabled && (e.key.keysym.mod&KMOD_CTRL)) {
                        capturePointer(false);
                        continue;
                    }
                    releaseMouse();
                    visible=!visible;
                    resize();
                } else {
                    bool full=SDL_GetWindowFlags(window)&SDL_WINDOW_FULLSCREEN;
                    if (!full) {
                        SDL_GetWindowSize(window,&windowWidth,&windowHeight);
                        windowKeyboard=visible;
                    }
                    if (SDL_SetWindowFullscreen(window,full ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP))
                        fprintf(stderr,"Fullscreen: %s\n",SDL_GetError());
                    else if (full) {
                        if (visible==windowKeyboard) SDL_SetWindowSize(window,windowWidth,windowHeight);
                        else resize();
                    }
                    paint=true;
                }
            } else if (press) {
                held.insert(k);
                send(k,true,e.key.repeat);
            } else if (held.erase(k) && !down(k)) send(k,false);
        } else if (e.type==SDL_MOUSEMOTION) {
            if (captured) relativeMotion(e.motion.xrel,e.motion.yrel);
            else trackPointer(e.motion.x,e.motion.y);
        } else if (e.type==SDL_MOUSEBUTTONDOWN || e.type==SDL_MOUSEBUTTONUP) {
            uint16_t before=pointer.buttons;
            mouseButton(e.button);
            // Give polling DOS programs a chance to see even a short click.
            if (before!=pointer.buttons) break;
        }
    }
    static bool hidden=false;
    bool hideHost=pointer.visible() || (pointer.inside && pointer.ps2.enabled && !released);
    if (hidden!=hideHost) {
        hidden=hideHost;
        SDL_ShowCursor(hidden ? SDL_DISABLE : SDL_ENABLE);
    }
    if (clicked && clicked!=SDLK_CAPSLOCK && clicked!=SDLK_NUMLOCKCLEAR &&
        clicked!=SDLK_SCROLLLOCK && SDL_TICKS_PASSED(now,repeatAt)) {
        send(clicked,true,true);
        repeatAt=now+50;
    }
    return true;
}

// Drawing the CRT and presenting it run on the CPU emulation thread.
// If a frame overruns, let DOS run before another dirty frame can start.
static constexpr bool canDraw(Uint32 now,Uint32 start,Uint32 presented) {
    return now-start>=16 && now-presented>=4;
}

static_assert(!canDraw(15,0,9) && canDraw(16,0,9), "normal refresh interval");
static_assert(!canDraw(21,0,20) && canDraw(24,0,20), "DOS time after a slow frame");
static_assert(canDraw(2,0xfffffff0u,0xfffffffeu), "SDL tick wraparound");

bool frameDue() { return canDraw(SDL_GetTicks(),lastFrame,lastPresent); }

const uint8_t *rom() { return font; }

void display(VGA &adapter,const uint8_t *video,int rows,int cursor) {
    if (!frameDue() || rows<1 || rows>50) return;
    lastFrame=SDL_GetTicks();
    pointer.mode(adapter.graphics(),adapter.columns(),rows,adapter.scanHeight());
    static bool wasVisible=false;
    bool moved=pointer.dirty && (pointer.visible() || wasVisible);
    pointer.dirty=false;
    wasVisible=pointer.visible();
    static CRT crt(font);
    static Screen screen{};
    static uint8_t pixels[CGA::size];
    static CGA previous;
    static int oldRows,oldCursor;
    const uint32_t *frame=nullptr;
    if (adapter.graphics()) {
        if (moved || adapter.dirty || previous.control!=adapter.control || previous.color!=adapter.color ||
            previous.crtc[12]!=adapter.crtc[12] || previous.crtc[13]!=adapter.crtc[13] ||
            (!adapter.enhanced() && memcmp(pixels,video,sizeof pixels))) {
            if (!adapter.enhanced()) memcpy(pixels,video,sizeof pixels);
            adapter.dirty=false;
            frame=crt.graphics(adapter,pixels);
        }
    } else {
        if (lastFrame%540>=270) cursor=-1;
        size_t bytes=adapter.columns()*rows*sizeof(Cell);
        if (moved || previous.control!=adapter.control || oldRows!=rows || oldCursor!=cursor || memcmp(screen.data(),video,bytes)) {
            memcpy(screen.data(),video,bytes);
            oldRows=rows;
            oldCursor=cursor;
            frame=crt.render(screen,adapter.columns(),rows,cursor);
        }
    }
    previous=adapter;
    if (frame) {
        SDL_UpdateTexture(monitor,nullptr,frame,CRT::width*4);
        paint=true;
    }
    if (visible && dirty) {
        keyboard.draw(board,[](SDL_Keycode k) {
            return down(k) || (k==SDLK_CAPSLOCK && caps) || (k==SDLK_NUMLOCKCLEAR && num) ||
                   (k==SDLK_SCROLLLOCK && scroll);
        });
        dirty=false;
        paint=true;
    }
    if (!paint) return;
    SDL_RenderClear(renderer);
    SDL_Rect top{0,0,CRT::width,CRT::height},bottom{0,CRT::height,CRT::width,Keyboard::height};
    SDL_RenderCopy(renderer,monitor,nullptr,&top);
    if (visible) SDL_RenderCopy(renderer,board,nullptr,&bottom);
    SDL_RenderPresent(renderer);
    lastPresent=SDL_GetTicks();
    paint=false;
}
}
