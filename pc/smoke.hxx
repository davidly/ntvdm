// Inject logical SDL events only in the temporary test build.
#pragma once
#include <cstdio>

// Verify the actual 640-dot RGBI scanlines before the CRT optics.
static bool smokeCGA() {
    CGA cga;
    uint8_t video[CGA::size]={}, row[640];
    video[0]=0x1b; // 00 01 10 11
    video[0x2000]=0x81;
    cga.setMode(4);
    cga.scanline(video,0,row);
    const uint8_t bright[]={0,0,11,11,13,13,15,15};
    if (memcmp(row,bright,8)) return false;
    cga.out(0x3d9,1);
    cga.scanline(video,0,row);
    const uint8_t dim[]={1,1,2,2,4,4,6,6};
    if (memcmp(row,dim,8)) return false;
    cga.setMode(5);
    cga.scanline(video,0,row);
    if (row[2]!=11 || row[4]!=12 || row[6]!=15) return false;
    cga.setMode(6);
    cga.out(0x3d9,14);
    cga.scanline(video,1,row);
    if (row[0]!=14 || row[1]!=0 || row[7]!=14) return false;
    cga.out(0x3d4,13);
    cga.out(0x3d5,1);
    video[2]=0x80;
    cga.scanline(video,0,row);
    if (row[0]!=14 || row[7]!=0) return false;
    cga.out(0x3d8,0x16); // disable video
    cga.scanline(video,0,row);
    return row[0]==0;
}

// Verify the pixels and palette entering the CRT, independent of BIOS reads.
static bool smokeVGA() {
    uint8_t row[640];
    vga.setMode(0x10);
    vga.write(nullptr,639,349,6,1);
    vga.crtc[12]=0x80;
    vga.scanline(nullptr,349,row);
    const uint8_t brown[]={42,21,0};
    if (row[638] || row[639]!=6 || memcmp(vga.colorRGB(6),brown,3)) return false;
    vga.setMode(0x12);
    vga.write(nullptr,639,479,15);
    vga.scanline(nullptr,479,row);
    if (row[639]!=15 || row[638]) return false;
    vga.setMode(0x13);
    vga.store(63999,203);
    vga.scanline(nullptr,199,row);
    if (row[637] || row[638]!=203 || row[639]!=203) return false;
    vga.out(0x3c8,203);
    const uint8_t custom[]={60,20,40};
    for (auto component:custom) vga.out(0x3c9,component);
    bool ok=!memcmp(vga.colorRGB(row[639]),custom,3);
    vga.setMode(3);
    return ok;
}

// Sample just before and after blanking and vertical sync. These tests use
// exact emulated dot positions, independent of host scheduling.
static bool smokeRaster() {
    auto sample=[](Raster r,unsigned x,unsigned y) {
        uint64_t ticks=y*r.dots+x;
        return r.status((ticks*1000000000+r.hz-1)/r.hz);
    };
    for (int mode:{3,6,0x10,0x12,0x13}) {
        vga.setMode(mode);
        Raster r=mode==6?Raster::cga():vga.raster();
        if (r.lines!=unsigned(mode==6?262:mode==0x12?525:449)) return false;
        if (sample(r,r.visibleDots-1,0)!=0 || sample(r,r.visibleDots,0)!=1 ||
            sample(r,0,r.visibleLines)!=1 || sample(r,0,r.sync-1)!=1 ||
            sample(r,0,r.sync)!=9 || sample(r,0,r.sync+r.syncWidth)!=1 ||
            sample(r,0,r.lines)!=0) return false;
    }
    // Switch from mode 13h to byte-addressed 320x240 and flip to page 1.
    auto crtc=[](uint8_t index,uint8_t data) {
        vga.out(0x3d4,index);
        vga.out(0x3d5,data);
    };
    vga.out(0x3c4,4); vga.out(0x3c5,6);
    crtc(6,0x0d);
    if (vga.in(0x3d5)!=0xbf) return false; // protected
    crtc(0x11,0x2c);
    crtc(6,0x0d); crtc(7,0x3e); crtc(0x10,0xea); crtc(0x12,0xdf);
    crtc(0x14,0); crtc(0x17,0xe3);
    if (vga.scanHeight()!=240 || vga.raster().lines!=527) return false;
    vga.out(0x3c4,2); vga.out(0x3c5,8);
    vga.busWrite(2*19200-1,123);
    uint8_t row[640];
    vga.scanline(nullptr,239,row);
    if (row[639]) return false;
    crtc(12,0x4b);
    vga.scanline(nullptr,239,row);
    if (row[637] || row[638]!=123 || row[639]!=123) return false;
    crtc(19,42); // wider virtual screen
    vga.busWrite(19200+84,91);
    vga.scanline(nullptr,1,row);
    if (row[6]!=91) return false;
    vga.out(0x3c0,0x33); vga.out(0x3c0,2); // pan left one pixel
    vga.scanline(nullptr,1,row);
    if (row[4]!=91 || row[6]) return false;
    vga.busWrite(0,67);
    crtc(7,0x2e); crtc(9,1); crtc(24,3); // split after two double-scanned rows
    vga.scanline(nullptr,2,row);
    if (row[4]!=67) return false;
    vga.setMode(3);
    return true;
}

// Exercise the same pointer path as the release build, with logical
// coordinates supplied after SDL's usual window scaling.
static bool mousePoll(SDL_Event *out) {
    static unsigned step=0;
    static Uint32 start=SDL_GetTicks();
    if ((!pc::pointer.handler.mask && !pc::pointer.ps2.enabled) || step>=10 || SDL_GetTicks()-start<80) return false;
    *out={};
    static bool released=false;
    if (step==8 && pc::pointer.ps2.enabled && !released) {
        // Leave captured mode before clicking the on-screen keyboard.
        released=true;
        out->type=SDL_KEYDOWN;
        out->key.keysym.sym=SDLK_F12;
        out->key.keysym.mod=KMOD_CTRL;
        return true;
    }
    if (step==0 || step==7) {
        out->type=SDL_MOUSEMOTION;
        out->motion.x=936;
        out->motion.y=366;
        if (step==7 && pc::pointer.ps2.enabled) {
            // Absolute coordinates stay at the center during capture.
            out->motion.x=640;
            out->motion.y=480;
            out->motion.xrel=330;
            out->motion.yrel=-130;
        }
    } else {
        static const Uint8 buttons[]={SDL_BUTTON_LEFT,SDL_BUTTON_RIGHT,SDL_BUTTON_MIDDLE,SDL_BUTTON_LEFT};
        unsigned transition=step<7 ? step-1 : step-2;
        out->type=transition%2 ? SDL_MOUSEBUTTONUP : SDL_MOUSEBUTTONDOWN;
        out->button.button=buttons[transition/2];
        out->button.x=step<7 ? 640 : 692;
        out->button.y=step<7 ? 480 : CRT::height+194; // click K on the keyboard
    }
    ++step;
    start=SDL_GetTicks();
    return true;
}

static bool smokePoll(SDL_Window *window,SDL_Event *out) {
    if (SDL_PollEvent(out)) return true;
    if (SDL_getenv("NTVDM_MOUSE_TEST")) return mousePoll(out);
    enum Stage { initial, repeat, fullscreen, restored, hidden, shown, f10up,
                 shift, shiftUp, letter, letterUp, guest };
    static int stage=initial;
    static Uint32 start=SDL_GetTicks();
    static int width,height;
    Uint32 elapsed=SDL_GetTicks()-start;
    if (elapsed>6000) {
        fprintf(stderr,"PC smoke timeout at stage %d (expected %dx%d)\n",stage,width,height);
        out->type=SDL_QUIT;
        return true;
    }
    if (stage==guest || elapsed<150) return false;
    int w,h,lw,lh;
    SDL_GetWindowSize(window,&w,&h);
    SDL_RenderGetLogicalSize(SDL_GetRenderer(window),&lw,&lh);
    bool full=SDL_GetWindowFlags(window)&SDL_WINDOW_FULLSCREEN;
    if (stage==initial) {
        if (full || w<=0 || h<=0) return false;
        width=w;
        height=h;
    } else if (stage==repeat || stage==fullscreen) {
        if (!full) return false;
    } else if (full || (stage==restored && (w!=width || h!=height))) return false;
    if (lw!=CRT::width || lh!=CRT::height+(stage==hidden ? 0 : Keyboard::height)) return false;

    SDL_Event e{};
    if (stage<shift) {
        e.type=stage==f10up ? SDL_KEYUP : SDL_KEYDOWN;
        e.key.repeat=stage==repeat;
        e.key.keysym.sym=stage<=fullscreen ? SDLK_F11 : stage<=hidden ? SDLK_F12 : SDLK_F10;
    } else {
        e.type=stage==shift || stage==letter ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
        e.button.button=SDL_BUTTON_LEFT;
        e.button.x=stage<=shiftUp ? 200 : 692;
        e.button.y=CRT::height+(stage<=shiftUp ? 250 : 194);
    }
    ++stage;
    *out=e;
    start=SDL_GetTicks();
    return true;
}
