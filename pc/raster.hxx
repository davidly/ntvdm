// Status register 1 follows the display clock, independent of SDL refresh.
// Use whole frames plus a fractional second to avoid overflowing a 64-bit
// dot counter on long runs.
#pragma once
#include <stdint.h>

struct Raster {
    unsigned hz, dots, visibleDots, lines, visibleLines, sync, syncWidth;

    uint8_t status(uint64_t ns) const {
        uint64_t ticks=ns/1000000000*hz+ns%1000000000*hz/1000000000;
        unsigned x=ticks%dots, y=ticks/dots%lines;
        bool blank=x>=visibleDots || y>=visibleLines;
        bool retrace=sync<lines && (y+lines-sync)%lines<syncWidth;
        return (blank?1:0)|(retrace?8:0);
    }
    static Raster cga() {
        return {14318180,912,640,262,200,224,16};
    }
    // VGA vertical counters store their two high bits in the overflow
    // register. The low four bits of the sync end wrap independently.
    static Raster vga(const uint8_t *r,uint8_t misc,uint8_t clock) {
        unsigned cell=(clock&1?8:9)*(clock&8?2:1);
        unsigned total=r[6]+((r[7]&1)<<8)+((r[7]&32)<<4)+2;
        unsigned end=r[18]+((r[7]&2)<<7)+((r[7]&64)<<3)+1;
        unsigned start=r[16]+((r[7]&4)<<6)+((r[7]&128)<<2);
        unsigned width=(r[17]-start)&15;
        return {misc&4?28322000u:25175000u,(r[0]+5)*cell,(r[1]+1)*cell,
                total,end,start,width?width:16};
    }
};
