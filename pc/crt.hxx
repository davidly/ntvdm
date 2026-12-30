// IBM PC display. The output is a top-down 32-bit RGB888 buffer.
#pragma once
#include "vga.hxx"
#include "mouse.hxx"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

struct Cell {
    uint8_t glyph, attr;
};
using Screen = std::array<Cell,80*50>;

class CRT {
public:
    static constexpr int width=1280, height=960;
private:
    struct Light {
        float r,g,b;
        Light operator+(Light p) const { return {r+p.r,g+p.g,b+p.b}; }
        Light operator*(float a) const { return {r*a,g*a,b*a}; }
    };
    // RGBI colors, including the monitor's dark-yellow to brown correction.
    static constexpr Light palette[] = {
        {0,0,0},     {0,0,170},     {0,170,0},     {0,170,170},
        {170,0,0},   {170,0,170},   {170,85,0},    {170,170,170},
        {85,85,85},  {85,85,255},   {85,255,85},   {85,255,255},
        {255,85,85}, {255,85,255},  {255,255,85},  {255,255,255}
    };
    static constexpr int pad=6, stride=640+pad*2;
    const uint8_t *rom;
    int lines=0;
    std::vector<Light> dots, blur, halo;
    struct Sample {
        int offset;
        float dx,dy,beam;
        uint32_t glass;
    };
    std::vector<Sample> map;
    std::vector<uint32_t> frame;

    static uint32_t rgb(float r,float g,float b) {
        auto channel=[](float v){ return uint32_t(std::clamp(v,0.f,255.f)); };
        return (channel(r)<<16)|(channel(g)<<8)|channel(b);
    }

    // Both the CRT sampler and SDL mouse use these inverse optics.
    static float rasterX(float u,float r2) { return 320+u*(353+14*r2); }
    static float rasterY(float v,float r2,int h) { return h*(.5f+v*(.557f+.021f*r2)); }

    Sample optics(int x,int y) const {
        float u=(x+.5f)*2/width-1, v=(y+.5f)*2/height-1;
        float r2=u*u+v*v;
        uint32_t noise=uint32_t(x+y*width)*2654435761u;
        noise^=noise>>15;
        float grain=((noise*2246822519u>>24)-127.f)/128;
        // Recessed charcoal surround and warm plastic rim.
        float a=std::abs(u)*640-545+13*v*v, b=std::abs(v)*480-385+13*u*u;
        float ax=std::max(a,0.f), by=std::max(b,0.f);
        float d=std::sqrt(ax*ax+by*by)+std::min(std::max(a,b),0.f)-60;
        if (d>=0) {
            float normal=(ax*(u>0?.42f:-.42f)+by*(v>0?1.f:-1.f))/60;
            float shade=d<4 ? 8 : d<19 ? 31+13*normal+(d-11)*.72f :
                        d<21 ? 54-12*normal : d<26 ? 36-3*v : 15;
            shade+=grain*2;
            if (d>=28) {
                float c=174-13*v+grain*4+(d<31 ? normal*34 : 0);
                return {-1,0,0,0,rgb(c+8,c+4,c-10)};
            }
            return {-1,0,0,0,rgb(shade,shade+1,shade+2)};
        }
        float sheen=std::exp(-4*(v+.83f)*(v+.83f)-2*(u+.45f)*(u+.45f));
        float light=(1-.32f*r2+sheen)*std::min(1.f,-d/34);
        uint32_t base=rgb(4+light*9+grain,5+light*11+grain,6+light*13+grain);

        // Inverse barrel distortion. Recompute only on text mode changes.
        float sx=pad-.5f+rasterX(u,r2);
        float sy=pad-.5f+rasterY(v,r2,lines);
        if (sx<0 || sy<0 || sx>=stride-1 || sy>=lines+pad*2-1)
            return {-1,0,0,0,base};
        float dx=sx-int(sx), dy=sy-int(sy);
        float scan=lines==200 ? .13f : .045f;
        float beam=(1-scan+scan*std::cos(6.2831853f*sy))*(1-.085f*r2);
        // The vertical spot is narrower than the scanline pitch.
        dy=dy*dy*(3-2*dy);
        return {int(sy)*stride+int(sx),dx,dy,beam,base};
    }

    static Light sample(const Light *p,float dx,float dy) {
        return (p[0]*(1-dx)+p[1]*dx)*(1-dy)+(p[stride]*(1-dx)+p[stride+1]*dx)*dy;
    }

    // Separable diffusion through the faceplate. CGA dots are tall, so the
    // same physical distance spans more dots horizontally than vertically.
    void diffuse() {
        int count=int(dots.size());
        for (int i=3;i<count-3;++i)
            blur[i]=(dots[i]*4+(dots[i-1]+dots[i+1])*3+
                     (dots[i-2]+dots[i+2])*2+dots[i-3]+dots[i+3])*(1.f/16);
        for (int i=stride;i<count-stride;++i)
            halo[i]=(blur[i]*2+blur[i-stride]+blur[i+stride])*.25f;
    }

public:
    static bool locate(int x,int y,int h,int &col,int &row) {
        float u=(x+.5f)*2/width-1, v=(y+.5f)*2/height-1;
        float r2=u*u+v*v;
        col=int(std::floor(rasterX(u,r2)));
        row=int(std::floor(rasterY(v,r2,h)));
        return col>=0 && col<640 && row>=0 && row<h;
    }

    explicit CRT(const uint8_t *font) : rom(font),map(width*height),frame(width*height) {}

    void prepare(int heightLines) {
        if (lines!=heightLines) {
            lines=heightLines;
            dots.assign(stride*(lines+2*pad),{});
            blur=halo=dots;
            for (int y=0;y<height;++y)
                for (int x=0;x<width;++x)
                    map[y*width+x]=optics(x,y);
        }
    }

    const uint32_t *graphics(const VGA &adapter,const uint8_t *video) {
        int heightLines=adapter.scanHeight();
        prepare(heightLines);
        Light colors[256];
        if (adapter.enhanced()) {
            for (int i=0;i<256;++i) {
                const uint8_t *rgb=adapter.colorRGB(i);
                colors[i]=Light{float(rgb[0]),float(rgb[1]),float(rgb[2])}*(255.f/63);
            }
        }
        for (int y=0;y<heightLines;++y) {
            uint8_t row[640];
            adapter.scanline(video,y,row);
            const auto &m=pc::pointer;
            int cy=y-m.row()+m.hotY;
            if (m.visible() && cy>=0 && cy<16) {
                int scale=adapter.high()?1:2;
                for (int bit=0;bit<16;++bit) {
                    int x=m.column()+(bit-m.hotX)*scale;
                    if (x<0 || x+scale>640) continue;
                    unsigned mask=0x8000>>bit;
                    for (int j=x;j<x+scale;++j) {
                        if (!(m.shape[cy]&mask)) row[j]=0;
                        if (m.shape[16+cy]&mask) row[j]^=(adapter.enhanced()?adapter.mask():15);
                    }
                }
            }
            Light *p=&dots[(pad+y)*stride+pad];
            for (int x=0;x<640;++x) p[x]=adapter.enhanced()?colors[row[x]]:palette[row[x]];
        }
        return finish();
    }

    const uint32_t *render(const Screen& screen,int columns,int rows,int cursor) {
        prepare(rows*8);
        int scale=80/columns;
        for (int i=0;i<columns*rows;++i) {
            Cell c=screen[i];
            const auto &m=pc::pointer;
            bool pointed=m.visible() && m.column()/(8*scale)==i%columns && m.row()/8==i/columns;
            if (pointed && !m.hardware) {
                unsigned value=((c.glyph|(c.attr<<8))&m.textAnd)^m.textXor;
                c={uint8_t(value),uint8_t(value>>8)};
            }
            Light fg=palette[c.attr&15], bg=palette[c.attr>>4];
            for (int y=0;y<8;++y) {
                unsigned bits=rom[c.glyph*8+y];
                if (i==cursor && y>=6) bits=255;
                if (pointed && m.hardware && y>=m.textAnd && y<=m.textXor) bits=255;
                Light *p=&dots[(pad+i/columns*8+y)*stride+pad+i%columns*8*scale];
                for (int x=0;x<8*scale;++x) p[x]=(bits&(128>>(x/scale)))?fg:bg;
            }
        }
        return finish();
    }

private:
    const uint32_t *finish() {
        diffuse();
        for (size_t i=0;i<map.size();++i) {
            const Sample& p=map[i];
            uint32_t bg=p.glass;
            if (p.offset<0) { frame[i]=bg; continue; }
            Light core=sample(&dots[p.offset],p.dx,p.dy);
            Light glow=sample(&halo[p.offset],p.dx,p.dy);
            Light value=core*(1.01f*p.beam)+glow*.19f;
            frame[i]=rgb((bg>>16)+value.r,((bg>>8)&255)+value.g,(bg&255)+value.b);
        }
        return frame.data();
    }
};
