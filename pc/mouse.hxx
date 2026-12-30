// Microsoft-compatible INT 33h state. All access is on the emulator thread.
#pragma once
#include <stdint.h>
#include <deque>

namespace pc {
// Only fixed-width DOS data goes into an application's saved-state buffer.
// Host queues, screen geometry and the current physical buttons stay live.
struct MouseState {
    struct Button { uint16_t count=0, x=0, y=0; };
    struct Handler { uint16_t mask=0, segment=0, offset=0, owner=0; };
    struct Event { uint16_t flags, buttons, x, y, dx, dy; };
    struct Range {
        int16_t lo,hi;
        int clip(int value) const { return value<lo ? lo : value>hi ? hi : value; }
        void set(int a,int b) {
            lo=a<b?a:b;
            hi=a<b?b:a;
        }
    };
    Range horizontal{0,639}, vertical{0,199};
    int16_t x=320,y=100;
    uint16_t dx=0,dy=0;
    Button press[3],release[3];
    Handler handler;
    uint16_t hidden=1;
    uint16_t textAnd=0xffff,textXor=0x7700;
    uint16_t hardware=0;
    int16_t hotX=0,hotY=0;
    uint16_t shape[32]={
        0x7fff,0x3fff,0x1fff,0x0fff,0x07ff,0x03ff,0x01ff,0x00ff,
        0x007f,0x003f,0x01ff,0x10ff,0x30ff,0x78ff,0xf87f,0xfcff,
        0,0,0x4000,0x6000,0x7000,0x7800,0x7c00,0x7e00,
        0x7f00,0x7f80,0x7c00,0x4600,0x0600,0x0300,0x0300,0
    };
};

struct Mouse : MouseState {
    struct PointingDevice {
        struct Packet { uint8_t status,x,y; };
        std::deque<Packet> packets;
        Packet current{};
        bool ready=false;
        Handler handler;
        bool enabled=false;
        uint8_t resolution=2,rate=5;
        bool installed() const { return handler.segment || handler.offset; }
        void send(int x,int y,uint16_t buttons) {
            if (!enabled) return;
            do {
                int u=x>127?127:x<-127?-127:x;
                int v=y>127?127:y<-127?-127:y;
                unsigned flags=8|(buttons&7)|(u<0?16:0)|(v<0?32:0);
                if (packets.size()>=128) packets.pop_front();
                packets.push_back({uint8_t(flags),uint8_t(u),uint8_t(v)});
                x-=u;
                y-=v;
            } while (x || y);
        }
    } ps2;
    std::deque<Event> pending;
    bool callbackReady() const { return ps2.enabled?!ps2.packets.empty():!pending.empty(); }
    int stepX=8,stepY=8,height=200;
    int lastX=320,lastY=100;
    uint16_t buttons=0;
    bool inside=false,dirty=true;

    bool visible() const { return inside && !hidden && !ps2.enabled; }
    int column() const { return x-x%stepX; }
    int row() const { return y-y%stepY; }
    void position(int u,int v) {
        x=horizontal.clip(u);
        y=vertical.clip(v);
        dirty=true;
    }
    void mode(bool graphics,int columns,int rows,int scanlines) {
        int h=graphics?scanlines:rows*8;
        int sx=graphics?80/columns:640/columns, sy=graphics?1:8;
        if (height==h && stepX==sx && stepY==sy) return;
        lastY=lastY*h/height;
        height=h;
        stepX=sx;
        stepY=sy;
        horizontal={0,639};
        vertical={0,int16_t(h-1)};
        position(x,y);
    }
    void reset() {
        static_cast<MouseState &>(*this)=MouseState{};
        pending.clear();
        vertical.hi=height-1;
        position(320,height/2);
    }
    void install(Handler value) {
        handler=value;
        pending.clear();
    }
    void notify(uint16_t flags) {
        if (ps2.enabled || !(flags&handler.mask) || !(handler.segment || handler.offset)) return;
        // Preserve button transitions even when SDL delivers a batch of moves.
        if (flags==1 && !pending.empty() && pending.back().flags==1) pending.pop_back();
        if (pending.size()>=128) pending.pop_front();
        pending.push_back({flags,buttons,uint16_t(column()),uint16_t(row()),dx,dy});
    }
    void move(int u,int v) {
        if (lastX==u && lastY==v && x==horizontal.clip(u) && y==vertical.clip(v)) return;
        ps2.send(u-lastX,lastY-v,buttons);
        dx+=u-lastX;
        dy+=v-lastY;
        lastX=u;
        lastY=v;
        position(u,v);
        notify(1);
    }
    void button(int i,bool down) {
        uint16_t bit=1<<i;
        if (bool(buttons&bit)==down) return;
        buttons^=bit;
        ps2.send(0,0,buttons);
        Button &b=down?press[i]:release[i];
        ++b.count;
        b.x=column();
        b.y=row();
        notify((down?2:4)<<(i*2));
    }
    void leave() {
        if (inside) dirty=true;
        inside=false;
    }
};
extern Mouse pointer;
}
