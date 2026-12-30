// Inject logical SDL events only in the temporary test build.
#pragma once
#include <cstdio>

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
