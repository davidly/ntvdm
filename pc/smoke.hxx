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

static bool smokePoll(SDL_Window *window,SDL_Event *out) {
    if (SDL_PollEvent(out)) return true;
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
