// POSIX SDL2 host shared by ntvdm/pc and ntvcm/kaypro.
// Each repository builds independently. The app supplies the display and keys.
#pragma once
#include <SDL.h>
#include <vterm.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "crt.hxx"
#include "font.inc"

struct Terminal {
    int fd, rows;
    bool visible=true, dirty=true;
    VTerm *vt;
    VTermScreen *screen;
    VTermScreenCallbacks callbacks{};
    std::string pending;

    Terminal(int master,int height) : fd(master), rows(height), vt(vterm_new(rows,80)) {
        vterm_set_utf8(vt,1);
        screen=vterm_obtain_screen(vt);
        callbacks.settermprop=[](VTermProp prop,VTermValue *value,void *ctx) {
            if (prop==VTERM_PROP_CURSORVISIBLE)
                static_cast<Terminal*>(ctx)->visible=value->boolean;
            return 1;
        };
        vterm_screen_set_callbacks(screen,&callbacks,this);
        vterm_screen_enable_altscreen(screen,1);
        vterm_screen_reset(screen,1);
    }

    ~Terminal() { vterm_free(vt); }

    void flushKeys() {
        while (!pending.empty()) {
            ssize_t n=write(fd,pending.data(),pending.size());
            if (n<=0) break;
            pending.erase(0,n);
        }
    }

    void feed(const char *data,size_t len) {
        vterm_input_write(vt,data,len);
        vterm_screen_flush_damage(screen);
        dirty=true;
    }

    int cursor() const {
        if (!visible || SDL_GetTicks()%540>=270) return -1;
        VTermPos pos{};
        vterm_state_get_cursorpos(vterm_obtain_state(vt),&pos);
        return pos.row*80+pos.col;
    }

    void report() const {
        std::string text(80*rows*6,' ');
        text.resize(vterm_screen_get_text(screen,text.data(),text.size(),{0,rows,0,80}));
        auto last=text.find_last_not_of(" \r\n");
        if (last!=std::string::npos) {
            text.resize(last+1);
            puts(text.c_str());
        }
    }
};

static std::string keyboard(const SDL_Event&);
static void receive(Terminal&,const char*,size_t);
static Cell decode(const VTermScreenCell&);
static const uint32_t *draw(CRT&,const Screen&,int,int);

static int showWindow(Terminal& term,pid_t& child,bool report) {
    SDL_Rect area{0,0,1024,768};
    SDL_GetDisplayUsableBounds(0,&area);
    int unit=std::min({320,area.w*9/40,area.h*9/30});
    SDL_Window *window=SDL_CreateWindow(title,SDL_WINDOWPOS_CENTERED,SDL_WINDOWPOS_CENTERED,
        unit*4,unit*3,SDL_WINDOW_RESIZABLE|SDL_WINDOW_ALLOW_HIGHDPI);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY,"linear");
    SDL_Renderer *renderer=window ? SDL_CreateRenderer(window,-1,0) : nullptr;
    SDL_Texture *texture=renderer ? SDL_CreateTexture(renderer,SDL_PIXELFORMAT_RGB888,
        SDL_TEXTUREACCESS_STREAMING,CRT::width,CRT::height) : nullptr;
    if (!texture) {
        fprintf(stderr,"%s: %s\n",title,SDL_GetError());
        return 1;
    }
    SDL_RenderSetLogicalSize(renderer,CRT::width,CRT::height);
    if (dos) SDL_StopTextInput();
    else SDL_StartTextInput();
    CRT crt(font);
    Screen cells{};
    int lastCursor=-2, status=0;
    bool exited=false, paint=true;
    while (true) {
        SDL_Event e;
#ifdef PC_SMOKE
        while (smokePoll(window,&e)) {
#else
        while (SDL_PollEvent(&e)) {
#endif
            if (e.type==SDL_QUIT) return 1;
            if (e.type==SDL_WINDOWEVENT) paint=true;
            if ((e.type==SDL_KEYDOWN || e.type==SDL_KEYUP) && e.key.keysym.sym==SDLK_F11) {
                if (e.type==SDL_KEYDOWN && !e.key.repeat) {
                    bool full=SDL_GetWindowFlags(window)&SDL_WINDOW_FULLSCREEN;
                    if (SDL_SetWindowFullscreen(window,full ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP))
                        fprintf(stderr,"Fullscreen: %s\n",SDL_GetError());
                    paint=true;
                }
            } else term.pending+=keyboard(e);
        }
        term.flushKeys();
        // Limit bursts so a guest with continuous output can't starve SDL.
        exited=waitpid(child,&status,WNOHANG)==child;
        for (int i=0;i<64;++i) {
            char buf[8192];
            ssize_t n=read(term.fd,buf,sizeof buf);
            if (n<=0) break;
            receive(term,buf,size_t(n));
        }
        if (exited) {
            child=-1;
            int result=WIFEXITED(status) ? WEXITSTATUS(status) : 128+WTERMSIG(status);
            if (report || result || SDL_GetTicks()<500) term.report();
            return result;
        }
        int cursor=term.cursor();
        if (term.dirty || cursor!=lastCursor) {
            if (term.dirty) {
                for (int i=0;i<term.rows*80;++i) {
                    VTermScreenCell cell{};
                    vterm_screen_get_cell(term.screen,{i/80,i%80},&cell);
                    cells[i]=decode(cell);
                }
                term.dirty=false;
            }
            SDL_UpdateTexture(texture,nullptr,draw(crt,cells,term.rows,cursor),CRT::width*4);
            lastCursor=cursor;
            paint=true;
        }
        if (paint) {
            SDL_RenderClear(renderer);
            SDL_RenderCopy(renderer,texture,nullptr,nullptr);
            SDL_RenderPresent(renderer);
            paint=false;
        }
        SDL_Delay(8);
    }
}

static int launch(int argc,char **argv,bool help,bool report,bool video) {
    char *base=SDL_GetBasePath();
    if (!base) { fprintf(stderr,"%s\n",SDL_GetError()); return 1; }
    std::string path=std::string(base)+emulator;
    if (access(path.c_str(),X_OK)) path=std::string(base)+"../"+emulator;
    SDL_free(base);
    std::vector<char*> args{path.data()};
    char mode[]="-C", keep[]="-d";
    if (dos && !help) {
        if (video) args.push_back(mode);
        args.push_back(keep);
    }
    args.insert(args.end(),argv+1,argv+argc+1);
    int master=-1;
    winsize size{};
    size.ws_row=initialRows;
    size.ws_col=80;
    pid_t child=help ? 0 : forkpty(&master,nullptr,nullptr,&size);
    if (child<0) { perror("forkpty"); return 1; }
    if (!child) {
        if (!help) {
            setenv("TERM","xterm-256color",1);
            prepare();
        }
        execv(path.c_str(),args.data());
        perror(path.c_str());
        _exit(127);
    }
    int result=1;
    if (fcntl(master,F_SETFL,O_NONBLOCK)<0) perror("fcntl");
    else if (SDL_Init(SDL_INIT_VIDEO|SDL_INIT_TIMER)) fprintf(stderr,"%s\n",SDL_GetError());
    else {
        Terminal term(master,initialRows);
        result=showWindow(term,child,report);
    }
    if (child>0) {
        kill(child,SIGKILL);
        while (waitpid(child,nullptr,0)<0 && errno==EINTR) {}
    }
    close(master);
    SDL_Quit();
    return result;
}
