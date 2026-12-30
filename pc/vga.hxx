// Standard EGA/VGA BIOS modes. A000 accesses operate on four 64 KiB
// planes, while legacy B800 modes continue to use ordinary guest memory.
#pragma once
#include "cga.hxx"
#include "raster.hxx"

struct VGA : CGA {
    uint8_t planes[4][65536]={}, latch[4]={};
    uint8_t seq[8]={},gc[16]={},attr[32]={},dac[256][3]={};
    uint8_t si=0,gi=0,ai=0,readIndex=0,writeIndex=0,component=0,pelMask=255;
    bool attrData=false,reading=false,dirty=false;
    uint8_t misc=0x67;
    int mode=3;
    VGA() { setMode(3); }

    Raster raster() const { return Raster::vga(crtc,misc,seq[1]); }
    uint8_t status(uint64_t ns,bool cga) {
        attrData=false;
        return (cga?Raster::cga():raster()).status(ns);
    }
    void timing() {
        // Standard VGA horizontal counters, including the 9-dot text clock.
        bool text=!graphics();
        bool narrow=columns()==40 && !packed();
        seq[1]=(text?0:1)|(narrow?8:0);
        misc=text?0x67:0x63;
        memset(crtc,0,sizeof crtc);
        crtc[0]=narrow?45:95;
        crtc[1]=narrow?39:79;
        crtc[2]=crtc[1]+1;
        crtc[3]=0x82;
        crtc[4]=narrow?42:84;
        crtc[5]=0x80;
        crtc[19]=packed()?40:columns()/2;
        crtc[20]=packed()?0x40:0;
        crtc[23]=packed()?0xa3:0xe3;
        crtc[24]=0xff;
        int h=height();
        crtc[9]=0x40|(text?15:h==200?1:0);
        if (h==480) {
            misc=0xe3;
            crtc[6]=0x0b; crtc[7]=0x3e;
            crtc[16]=0xea; crtc[17]=0x8c; crtc[18]=0xdf;
            crtc[21]=0xe7; crtc[22]=4;
        } else if (h==350) {
            misc=0xa3;
            crtc[6]=0xbf; crtc[7]=0x1f;
            crtc[16]=0x83; crtc[17]=0x85; crtc[18]=0x5d;
            crtc[21]=0x63; crtc[22]=0xba;
        } else {
            crtc[6]=0xbf; crtc[7]=0x1f;
            crtc[16]=0x9c; crtc[17]=0x8e; crtc[18]=0x8f;
            crtc[21]=0x96; crtc[22]=0xb9;
        }
    }
    bool enhanced() const { return mode>=0x0d; }
    bool packed() const { return mode==0x13; }
    bool graphics() const { return enhanced() || CGA::graphics(); }
    bool high() const { return enhanced()?mode!=0x0d && !packed():CGA::high(); }
    int columns() const { return enhanced()?(high()?80:40):CGA::columns(); }
    int height() const { return mode==0x0f || mode==0x10 ? 350 : mode==0x11 || mode==0x12 ? 480 : 200; }
    // BIOS geometry stays fixed when a program unchains mode 13h. Only
    // scanout and pointer coordinates follow the new vertical resolution.
    int scanHeight() const {
        if (!packed() || (seq[4]&8)) return height();
        unsigned h=raster().visibleLines/((crtc[9]&31)+1);
        if (crtc[9]&128) h/=2;
        return h>=1 && h<=480?int(h):height();
    }
    int charHeight() const { return height()==350?14:height()==480?16:8; }
    int rows() const { return height()/charHeight(); }
    int pageSize() const {
        if (!enhanced()) return size;
        static constexpr int sizes[]={0x2000,0x4000,0x8000,0x8000,0xa000,0xa000,0xfa00};
        return sizes[mode-0x0d];
    }
    int pages() const { return enhanced()?65536/pageSize():1; }
    int mask() const { return !enhanced()?CGA::mask():packed()?255:mode==0x11?1:mode==0x0f?3:15; }

    // Map the default 16 RGBI colors into the EGA 6-bit palette.
    static int attrColor(int i) { return i==6?20:i<8?i:i+48; }
    void palette() {
        for (int i=0;i<16;++i)
            attr[i]=packed()?i:attrColor(i);
        attr[18]=15;
        if (mode==0x11) attr[1]=63;
        if (mode==0x0f) { attr[1]=7; attr[2]=56; attr[3]=63; }
        for (int i=0;i<64;++i) {
            int code=packed()?attrColor(i&15):i;
            for (int j=0;j<3;++j)
                dac[i][j]=((code>>(2-j))&1)*42+((code>>(5-j))&1)*21;
        }
        if (!packed()) return;
        static constexpr uint8_t gray[]={0,5,8,11,14,17,20,24,28,32,36,40,45,50,56,63};
        for (int i=0;i<16;++i) memset(dac[16+i],gray[i],3);
        // Nine rings around the RGB cube, four intermediate steps per edge.
        static constexpr uint8_t levels[][5]={
            {0,16,31,47,63},{31,39,47,55,63},{45,49,54,58,63},
            {0,7,14,21,28},{14,17,21,24,28},{20,22,24,26,28},
            {0,4,8,12,16},{8,10,12,14,16},{11,12,13,15,16}};
        for (int i=0;i<216;++i) {
            int t=i%24;
            for (int j=0;j<3;++j) {
                int phase=(t+24-8*j)%24;
                int k=phase<4?phase:phase<12?4:phase<16?16-phase:0;
                dac[32+i][j]=levels[i/24][k];
            }
        }
        memset(dac[248],0,24);
    }
    void setMode(int value,bool preserve=false) {
        mode=value;
        dirty=true;
        if (!enhanced()) {
            CGA::setMode(value);
            timing();
            gc[6]=graphics()?15:14;
            seq[2]=3;
            seq[4]=2;
            attrData=false;
            return;
        }
        if (!preserve) memset(planes,0,sizeof planes);
        memset(latch,0,sizeof latch);
        memset(seq,0,sizeof seq);
        memset(gc,0,sizeof gc);
        memset(attr,0,sizeof attr);
        seq[2]=15;
        seq[4]=packed()?14:6;
        gc[5]=packed()?64:0;
        gc[6]=5;
        gc[7]=15;
        gc[8]=pelMask=255;
        attrData=reading=false;
        si=gi=ai=component=readIndex=writeIndex=0;
        crtc[12]=crtc[13]=0;
        control=0x0a;
        timing();
        palette();
    }
    uint8_t in(int port) {
        switch (port) {
            case 0x3c0: return ai;
            case 0x3c1: return attr[ai];
            case 0x3c4: return si;
            case 0x3c5: return seq[si];
            case 0x3c6: return pelMask;
            case 0x3c7: return reading?3:0;
            case 0x3c8: return writeIndex;
            case 0x3c9: {
                uint8_t v=dac[readIndex][component];
                if (++component==3) { component=0; ++readIndex; }
                return v;
            }
            case 0x3cc: return misc;
            case 0x3d4: return index;
            case 0x3d5: return index<sizeof crtc?crtc[index]:0;
            case 0x3ce: return gi;
            case 0x3cf: return gc[gi];
        }
        return 0;
    }
    void out(int port,uint8_t value) {
        switch (port) {
            case 0x3c0:
                if (!attrData) ai=value&31;
                else { attr[ai]=value; dirty=true; }
                attrData=!attrData;
                break;
            case 0x3c2: misc=value; break;
            case 0x3d5:
                if (index>=sizeof crtc) break;
                // Protection locks registers 0-7 except line compare bit 8.
                if (index<8 && (crtc[17]&128)) {
                    if (index!=7) break;
                    value=(crtc[7]&~16)|(value&16);
                }
                crtc[index]=value;
                dirty=true;
                break;
            case 0x3c4: si=value&7; break;
            case 0x3c5:
                if ((si==1 || si==4) && seq[si]!=value) dirty=true;
                seq[si]=value;
                break;
            case 0x3c6: pelMask=value; dirty=true; break;
            case 0x3c7: readIndex=value; reading=true; component=0; break;
            case 0x3c8: writeIndex=value; reading=false; component=0; break;
            case 0x3c9:
                dac[writeIndex][component]=value&63;
                if (++component==3) { component=0; ++writeIndex; }
                dirty=true;
                break;
            case 0x3ce: gi=value&15; break;
            case 0x3cf: gc[gi]=value; break;
            default: CGA::out(port,value);
        }
    }
    // Graphics controller register 6 selects a window within A0000-BFFFF.
    // Unselected addresses read as an open bus and discard writes.
    bool decode(unsigned &addr) const {
        static constexpr unsigned base[]={0,0,0x10000,0x18000};
        static constexpr unsigned length[]={0x20000,0x10000,0x8000,0x8000};
        unsigned map=(gc[6]>>2)&3;
        addr-=base[map];
        return (misc&2) && addr<length[map];
    }
    uint8_t busRead(unsigned addr) {
        return decode(addr)?load(addr):0xff;
    }
    void busWrite(unsigned addr,uint8_t value) {
        if (decode(addr)) store(addr,value);
    }
    // A read always loads all four latches, even in color compare mode.
    uint8_t load(unsigned addr) {
        unsigned p=gc[4]&3;
        if (seq[4]&8) { p=addr&3; addr>>=2; }
        addr&=65535;
        uint8_t match=255;
        for (int i=0;i<4;++i) {
            latch[i]=planes[i][addr];
            if (gc[7]&(1<<i)) match&=(gc[2]&(1<<i))?latch[i]:~latch[i];
        }
        return gc[5]&8?match:latch[p];
    }
    void store(unsigned addr,uint8_t data) {
        // Mode 1 copies all latches. The other modes use rotated CPU
        // data (0), expanded color bits (2), or a rotated bit mask (3).
        int enable=seq[2], op=gc[5]&3, rot=gc[3]&7;
        if (seq[4]&8) { enable&=1<<(addr&3); addr>>=2; }
        addr&=65535;
        uint8_t rotated=(data>>rot)|(data<<(8-rot));
        uint8_t bits=gc[8];
        if (op==3) bits&=rotated;
        for (int i=0;i<4;++i) {
            int bit=1<<i;
            if (!(enable&bit)) continue;
            uint8_t src=rotated,old=latch[i];
            if (op==1) { planes[i][addr]=old; continue; }
            if (op==2) src=data&bit?255:0;
            else if (op==3 || (gc[1]&bit)) src=gc[0]&bit?255:0;
            switch ((gc[3]>>3)&3) {
                case 1: src&=old; break;
                case 2: src|=old; break;
                case 3: src^=old; break;
            }
            planes[i][addr]=(src&bits)|(old&~bits);
        }
        dirty=true;
    }
    // BIOS pixel operations and scanout bypass CPU latches.
    uint8_t pixel(int x,int y,int base) const {
        if (packed()) return planes[x&3][(base+y*80+x/4)&65535];
        int addr=(base+y*columns()+x/8)&65535, bit=128>>(x&7), ink=0;
        for (int i=0;i<4;++i) if (planes[i][addr]&bit) ink|=1<<i;
        return ink&mask();
    }
    uint8_t read(const uint8_t *ram,int x,int y,int page=0) const {
        if (!enhanced()) return CGA::read(ram,x,y);
        if (unsigned(x)>=unsigned(columns()*8) || unsigned(y)>=unsigned(height())) return 0;
        return pixel(x,y,page*pageSize());
    }
    void write(uint8_t *ram,int x,int y,uint8_t ink,int page=0) {
        if (!enhanced()) return CGA::write(ram,x,y,ink);
        if (unsigned(x)>=unsigned(columns()*8) || unsigned(y)>=unsigned(height())) return;
        dirty=true;
        if (packed()) { planes[x&3][y*80+x/4]=ink; return; }
        int addr=(page*pageSize()+y*columns()+x/8)&65535,bit=128>>(x&7);
        for (int i=0;i<4;++i) {
            uint8_t &dst=planes[i][addr];
            if (ink&(1<<i)) { if (ink&128) dst^=bit; else dst|=bit; }
            else if (!(ink&128)) dst&=~bit;
        }
    }
    void scanline(const uint8_t *ram,int y,uint8_t *dots) const {
        if (!enhanced()) return CGA::scanline(ram,y,dots);
        if (seq[1]&32) { memset(dots,0,640); return; }
        int base=(crtc[12]<<8)|crtc[13];
        int pan=attr[0x13]&7;
        int repeat=((crtc[9]&31)+1)*((crtc[9]&128)?2:1);
        int split=crtc[24]|((crtc[7]&16)<<4)|((crtc[9]&64)<<3);
        int line=y*repeat;
        if (line>split) {
            line-=split+1;
            base=0;
            if (attr[16]&32) pan=0;
        } else line+=crtc[8]&31;
        // Offset counts pairs of bytes per plane. In 256-color modes
        // consecutive pixels come from successive planes at one address.
        base+=(line/repeat)*crtc[19]*2;
        if (packed()) pan/=2;
        for (int x=0;x<columns()*8;++x) {
            uint8_t v=pixel(x+pan,0,base);
            *dots++=v;
            if (!high()) *dots++=v;
        }
    }
    const uint8_t *colorRGB(uint8_t ink) const {
        int index=packed()?ink:attr[ink&attr[18]&15]&63;
        return dac[index&pelMask];
    }
    void glyph(uint8_t *ram,int col,int row,const uint8_t *bits,uint8_t ink,int page=0) {
        if (!enhanced()) return CGA::glyph(ram,col,row,bits,ink);
        int h=charHeight();
        for (int y=0;y<h;++y)
            for (int x=0;x<8;++x)
                write(ram,col*8+x,row*h+y,(bits[y*8/h]&(128>>x))?ink:packed()?0:ink&128,page);
    }
    void scroll(uint8_t *ram,int left,int top,int right,int bottom,int count,bool down,uint8_t fill,int page=0) {
        if (!enhanced()) return CGA::scroll(ram,left,top,right,bottom,count,down,fill);
        if (right>=columns()) right=columns()-1;
        if (bottom>=rows()) bottom=rows()-1;
        if (left>right || top>bottom) return;
        int h=(bottom-top+1)*charHeight(),delta=count?count*charHeight():h;
        for (int i=0;i<h;++i) {
            int y=top*charHeight()+(down?h-1-i:i);
            for (int x=left*8;x<(right+1)*8;++x)
                write(ram,x,y,i+delta<h?read(ram,x,y+(down?-delta:delta),page):fill&mask(),page);
        }
    }
};
inline VGA vga;
