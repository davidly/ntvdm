// The PC uses ntvdm's Kitty keyboard parser on a private pseudoterminal.
static constexpr char title[]="IBM PC", emulator[]="ntvdm";
static constexpr int initialRows=25;
static constexpr bool dos=true;
static void prepare();
#ifdef PC_SMOKE
#include "smoke.hxx"
#endif
#include "sdl_host.hxx"
#include "../cp437.hxx"

static void prepare() { setenv("NTVDM_PC_PTY","1",1); }

static void receive(Terminal& term,const char *data,size_t len) {
    winsize size{};
    if (!ioctl(term.fd,TIOCGWINSZ,&size) && size.ws_row!=term.rows &&
        size.ws_row>=25 && size.ws_row<=50) {
        term.rows=size.ws_row;
        vterm_set_size(term.vt,term.rows,80);
    }
    term.feed(data,len);
}

static Cell decode(const VTermScreenCell& c) {
    static const auto glyph=[] {
        std::array<uint8_t,65536> table{};
        table.fill('?');
        for (int i=0;i<256;++i) table[CP437_to_Unicode[i]]=uint8_t(i);
        table[0]=0;
        return table;
    }();
    // ANSI color indices are BGR, DOS indices are RGB.
    auto color=[](const VTermColor& col,int fallback) {
        if (!VTERM_COLOR_IS_INDEXED(&col)) return fallback;
        int n=col.indexed.idx;
        return (n&10)|((n&1)<<2)|((n&4)>>2);
    };
    int fg=color(c.fg,7), bg=color(c.bg,0);
    if (c.attrs.bold) fg|=8;
    if (c.attrs.reverse) std::swap(fg,bg);
    return {glyph[c.chars[0]<65536 ? c.chars[0] : '?'],uint8_t(fg|bg<<4)};
}

static const uint32_t *draw(CRT& crt,const Screen& cells,int rows,int cursor) {
    return crt.render(cells,rows,cursor);
}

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

static std::string keyboard(const SDL_Event& e) {
    if (e.type==SDL_WINDOWEVENT && e.window.event==SDL_WINDOWEVENT_FOCUS_LOST)
        return "\x1b[O";
    if (e.type!=SDL_KEYDOWN && e.type!=SDL_KEYUP) return {};
    int key=kittyKey(e.key.keysym.sym);
    if (!key) return {};
    int m=e.key.keysym.mod;
    int mods=(m&KMOD_SHIFT ? 1:0)|(m&KMOD_ALT ? 2:0)|(m&KMOD_CTRL ? 4:0)|
             (m&KMOD_CAPS ? 64:0)|(m&KMOD_NUM ? 128:0);
    int action=e.type==SDL_KEYUP ? 3 : e.key.repeat ? 2 : 1;
    return "\x1b["+std::to_string(key)+";"+std::to_string(1+mods)+":"+std::to_string(action)+"u";
}

int main(int argc,char **argv) {
    bool help=argc==1, report=false, mode=false;
    for (int i=1;i<argc && argv[i][0]=='-';++i) {
        switch (argv[i][1]) {
            case '?': case 'v': case 'V': help=true; break;
            case 'p': case 'P': case 'm': case 'M': report=true; break;
            case 'C': case 'c': mode=true; break;
        }
    }
    return launch(argc,argv,help,report,!mode);
}
