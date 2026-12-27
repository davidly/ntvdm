// Compiled only into the temporary smoke-test frontend.
#pragma once
#include <SDL.h>
#include <cstdio>

static bool smokePoll(SDL_Window *window, SDL_Event *out) {
    if (SDL_PollEvent(out)) return true;
    enum Stage { initial, fullscreen, restored, guest };
    static Stage stage=initial;
    static Uint32 start=SDL_GetTicks();
    static int width, height;
    Uint32 elapsed=SDL_GetTicks()-start;
    if (elapsed>8000) {
        const char *steps[]={"initial window","fullscreen","window restoration","guest exit"};
        fprintf(stderr,"Timed out waiting for %s\n",steps[stage]);
        out->type=SDL_QUIT;
        return true;
    }
    if (stage==guest || elapsed<400) return false;

    int w,h;
    SDL_GetWindowSize(window,&w,&h);
    bool full=SDL_GetWindowFlags(window)&SDL_WINDOW_FULLSCREEN;
    if (stage==initial) {
        if (full || w<=0 || h<=0) return false;
        width=w;
        height=h;
    } else if (stage==fullscreen) {
        if (!full || (w==width && h==height)) return false;
    } else if (full || w!=width || h!=height) return false;

    SDL_Event event{};
    event.type=SDL_KEYDOWN;
    event.key.windowID=SDL_GetWindowID(window);
    event.key.state=SDL_PRESSED;
    event.key.keysym.sym=stage==restored ? SDLK_k : SDLK_F11;
    if (stage==initial) stage=fullscreen;
    else if (stage==fullscreen) stage=restored;
    else stage=guest;
    *out=event;
    start=SDL_GetTicks();
    return true;
}
