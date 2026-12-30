// IBM PC/XT 83-key Model F. Positions in quarter-key units.
#pragma once
#include <cstring>

class Keyboard {
    struct Key {
        SDL_Rect rect;
        SDL_Keycode code;
        const char *top, *bottom;
        bool grey;
    };
    std::vector<Key> keys;
    std::vector<uint32_t> pixels;
    static constexpr int width=CRT::width, pitch=56;
    void box(int x,int y,int w,int h,uint32_t color,int corner=0) {
        for (int i=0;i<h;++i) {
            int inset=std::max(0,corner-std::min(i,h-1-i));
            std::fill_n(pixels.data()+(y+i)*width+x+inset,w-2*inset,color);
        }
    }
    void label(int x,int y,const char *s,int scale=2) {
        int step=std::min(8*scale,42/int(std::max<size_t>(1,strlen(s))));
        x-=int(strlen(s))*step/2;
        for (;*s;++s,x+=step)
            for (int row=0;row<8;++row)
                for (int bit=0;bit<8;++bit)
                    if (font[8*uint8_t(*s)+row] & (128>>bit))
                        box(x+bit*step/8,y+row*scale,(step+7)/8,scale,0x292823);
    }
public:
    static constexpr int height=360;
    Keyboard(): pixels(width*height) {
        int x=0, y=0;
        auto add=[&](SDL_Keycode code,const char *top,const char *bottom="",int w=4,bool grey=false,int h=1) {
            keys.push_back({{x,y,w*pitch/4,h*pitch},code,top,bottom,grey});
            x+=w*pitch/4;
        };
        static const char *fn[]={"F1","F2","F3","F4","F5","F6","F7","F8","F9","F10"};
        for (int i=0;i<10;i++) {
            x=42+(i%2)*pitch; y=54+i/2*pitch;
            add(SDLK_F1+i,fn[i],"",4,true);
        }
        auto row=[&](int n) { x=174; y=54+n*pitch; };
        auto letters=[&](const char *s) {
            static const char *abc[]={"A","B","C","D","E","F","G","H","I","J","K","L","M",
                                      "N","O","P","Q","R","S","T","U","V","W","X","Y","Z"};
            for (;*s;s++) add(*s,abc[*s-'a']);
        };
        row(0);
        add(SDLK_ESCAPE,"Esc","",4,true);
        add('1',"!","1"); add('2',"@","2"); add('3',"#","3"); add('4',"$","4");
        add('5',"%","5"); add('6',"^","6"); add('7',"&","7"); add('8',"*","8");
        add('9',"(","9"); add('0',")","0"); add('-',"_","-"); add('=',"+","=");
        add(SDLK_BACKSPACE,"\x1b","",8,true);
        add(SDLK_NUMLOCKCLEAR,"Num","Lock",8,true);
        add(SDLK_SCROLLLOCK,"Scroll","Lock",8,true);
        row(1);
        add(SDLK_TAB,"\x1b","\x1a",6,true); letters("qwertyuiop");
        add('[',"{","["); add(']',"}","]");
        x+=pitch/4;
        add(SDLK_RETURN,"Enter","",5,true,2);
        add(SDLK_KP_7,"7","Home"); add(SDLK_KP_8,"8","\x18"); add(SDLK_KP_9,"9","PgUp");
        add(SDLK_KP_MINUS,"-","",4,true);
        row(2);
        add(SDLK_LCTRL,"Ctrl","",7,true); letters("asdfghjkl");
        add(';',":",";"); add('\'',"\"","'"); add('`',"~","`");
        x=174+15*pitch;
        add(SDLK_KP_4,"4","\x1b"); add(SDLK_KP_5,"5"); add(SDLK_KP_6,"6","\x1a");
        add(SDLK_KP_PLUS,"+","",4,true,3);
        row(3);
        add(SDLK_LSHIFT,"\x18","",5,true); add('\\',"|","\\"); letters("zxcvbnm");
        add(',',"<",","); add('.',">","."); add('/',"?","/");
        add(SDLK_RSHIFT,"\x18","",7,true); add(SDLK_KP_MULTIPLY,"PrtSc","*",4,true);
        add(SDLK_KP_1,"1","End"); add(SDLK_KP_2,"2","\x19"); add(SDLK_KP_3,"3","PgDn");
        row(4);
        add(SDLK_LALT,"Alt","",8,true); add(' ',"","",40);
        add(SDLK_CAPSLOCK,"Caps","Lock",8,true);
        add(SDLK_KP_0,"0","Ins",8); add(SDLK_KP_PERIOD,".","Del",8);
    }
    SDL_Keycode hit(int x,int y) const {
        SDL_Point p{x,y-CRT::height};
        for (auto &k:keys) if (SDL_PointInRect(&p,&k.rect)) return k.code;
        return SDLK_UNKNOWN;
    }
    template<typename Active>
    void draw(SDL_Texture *texture,Active active) {
        box(0,0,width,height,0x292823);
        box(10,6,width-20,height-10,0x938c80,10);
        box(10,4,width-20,height-17,0xd2ccbc,10);
        box(17,7,width-34,6,0xe8e4d7,3);
        box(40,17,80,29,0xa6a6a2,2);
        label(80,24,"IBM");
        box(36,48,124,292,0x423f38,6);
        box(168,48,1076,292,0x423f38,6);
        for (auto &k:keys) {
            auto [x,y,w,h]=k.rect;
            bool on=active(k.code);
            box(x+1,y+2,w-2,h-2,0x26241e,5);
            box(x+1,y+1,w-3,h-4,on?0x985322:k.grey?0x888377:0xb3ab99,4);
            box(x+2,y+1,w-5,h-10,on?0xffd592:k.grey?0xd1cbbc:0xfbf9eb,4);
            box(x+5,y+3,w-11,h-14,on?0xf5b964:k.grey?0xb5afa1:0xe8e4d8,3);
            int mid=y+h/2-4+(on?3:0);
            label(x+w/2,mid-(*k.bottom?18:8),k.top);
            if (*k.bottom) label(x+w/2,mid+3,k.bottom);
        }
        SDL_UpdateTexture(texture,nullptr,pixels.data(),width*4);
    }
};
