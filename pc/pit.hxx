// The GUI models the 8253 channels used by DOS sound routines. Channel 0
// drives IRQ0, while channel 2 drives the speaker through port 61h.
#pragma once
#include <stdint.h>

struct PIT {
    static constexpr unsigned hz=1193182;
    struct Channel {
        unsigned access=3, mode=3;
        unsigned low=0, divisor=65536;
        bool second=false, loaded=false;

        void configure(unsigned value) {
            if (!(value&0x30)) return; // latch command, no programming change
            access=(value>>4)&3;
            mode=(value>>1)&7;
            if (mode>=6) mode-=4;
            second=loaded=false;
        }

        bool load(uint8_t value) {
            if (access==3 && !second) {
                low=value;
                second=true;
                return false;
            }
            divisor=access==1 ? value : (unsigned(value)<<8) | (access==3 ? low : 0);
            if (!divisor) divisor=65536;
            second=false;
            loaded=true;
            return true;
        }
    };
    Channel timer,speaker;
    uint8_t port61=0;
    uint64_t nextTick=0;

    unsigned tone() const {
        return (port61&3)==3 && speaker.loaded && speaker.mode==3 ? speaker.divisor : 0;
    }

    void out(unsigned port,uint8_t value,uint64_t now) {
        switch (port) {
            case 0x43:
                if ((value>>6)==0) timer.configure(value);
                if ((value>>6)==2) speaker.configure(value);
                break;
            case 0x40:
                if (timer.load(value)) nextTick=now+period();
                break;
            case 0x42: speaker.load(value); break;
            case 0x61: port61=value; break;
        }
    }

    uint64_t period() const { return (timer.divisor*1000000000ULL+hz/2)/hz; }
    bool customRate() const {
        return timer.loaded && timer.divisor!=65536 && (timer.mode==2 || timer.mode==3);
    }
    bool due(uint64_t now) {
        if (now<nextTick) return false;
        // Catch up after a frame render, but don't replay a long host pause.
        if (now-nextTick>100000000ULL) nextTick=now;
        nextTick+=period();
        return true;
    }
};
