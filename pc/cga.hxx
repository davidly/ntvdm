// IBM CGA graphics registers and 16 KiB of guest-owned memory at B800:0000.
#pragma once
#include <stdint.h>
#include <string.h>

struct CGA {
    static constexpr int size=0x4000;
    uint8_t control=0x29, color=0x30;
    uint8_t index=0, crtc[25]={}; // VGA extends the original 18 registers

    bool graphics() const { return (control&2)!=0; }
    bool high() const { return (control&16)!=0; }
    int columns() const { return (graphics()?high():(control&1))?80:40; }
    int mask() const { return high()?1:3; }
    void setMode(int mode) {
        static constexpr uint8_t controls[]={0x2c,0x28,0x2d,0x29,0x0a,0x0e,0x1e};
        control=controls[mode];
        color=mode==6?15:0x30;
        crtc[12]=crtc[13]=0;
    }
    void out(int port,uint8_t value) {
        switch (port) {
            case 0x3d4: index=value&31; break;
            case 0x3d5: if (index<18) crtc[index]=value; break;
            case 0x3d8: control=value; break;
            case 0x3d9: color=value; break;
        }
    }
    // Alternating scanlines live in separate 8 KiB banks. Pixels are
    // packed most significant first, four or eight to each byte.
    static int line(int y) { return (y&1)*0x2000+(y/2)*80; }
    int offset(int x,int y) const { return line(y)+(high()?x/8:x/4); }
    int shift(int x) const { return high()?7-(x&7):6-2*(x&3); }
    bool inside(unsigned x,unsigned y) const { return x<unsigned(columns()*8) && y<200; }
    uint8_t read(const uint8_t *ram,int x,int y) const {
        if (!inside(x,y)) return 0;
        return (ram[offset(x,y)]>>shift(x))&mask();
    }
    void write(uint8_t *ram,int x,int y,uint8_t value) const {
        if (!inside(x,y)) return;
        uint8_t &byte=ram[offset(x,y)];
        int bits=shift(x);
        int pixel=(value&mask())<<bits;
        if (value&128) byte^=pixel;
        else byte=(byte&~(mask()<<bits))|pixel;
    }
    int rgb(int pixel) const {
        if (!(control&8)) return 0; // video disabled
        if (high()) return pixel?color&15:0;
        if (!pixel) return color&15;
        // Mode 5 disables composite color burst. On RGBI the resulting
        // foreground colors are cyan, red and white.
        int blue=(control&4)?(pixel&1):((color>>5)&1);
        return 2*pixel+blue+((color&16)?8:0);
    }
    void scanline(const uint8_t *ram,int y,uint8_t *dots) const {
        int start=((crtc[12]<<8)|crtc[13])*2+(y/2)*80;
        const uint8_t *bank=ram+(y&1)*0x2000;
        for (int i=0;i<80;++i) {
            int byte=bank[(start+i)&0x1fff];
            if (high()) {
                for (int bit=7;bit>=0;--bit) *dots++=rgb((byte>>bit)&1);
            } else {
                for (int bit=6;bit>=0;bit-=2) {
                    int ink=rgb((byte>>bit)&3);
                    *dots++=ink;
                    *dots++=ink;
                }
            }
        }
    }
    void glyph(uint8_t *ram,int col,int row,const uint8_t *bits,uint8_t ink) const {
        for (int y=0;y<8;++y)
            for (int x=0;x<8;++x)
                write(ram,col*8+x,row*8+y,(bits[y]&(128>>x))?ink:ink&128);
    }
    void scroll(uint8_t *ram,int left,int top,int right,int bottom,int rows,bool down,uint8_t fill) const {
        if (right>=columns()) right=columns()-1;
        if (bottom>24) bottom=24;
        if (left>right || top>bottom) return;
        int bytes=high()?1:2;
        int count=(right-left+1)*bytes;
        int height=(bottom-top+1)*8;
        if (!rows) rows=height/8;
        for (int i=0;i<height;++i) {
            int y=top*8+(down?height-1-i:i);
            uint8_t *dst=ram+line(y)+left*bytes;
            if (i+8*rows>=height) memset(dst,fill,count);
            else memcpy(dst,ram+line(y+(down?-8:8)*rows)+left*bytes,count);
        }
    }
};
