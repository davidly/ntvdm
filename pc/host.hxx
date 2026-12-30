#pragma once
#include "cga.hxx"
#include "../keyboard_event.hxx"

namespace pc {
    bool open();
    void close();
    bool poll();
    bool ready();
    bool next(TerminalKey &event);
    bool frameDue();
    const uint8_t *rom();
    void display(const CGA &cga, const uint8_t *video, int rows, int cursor);
}
