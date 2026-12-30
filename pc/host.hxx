#pragma once
#include <stdint.h>
#include "../keyboard_event.hxx"

namespace pc {
    bool open();
    void close();
    bool poll();
    bool ready();
    bool next(TerminalKey &event);
    bool frameDue();
    void display(const uint8_t *video, int rows, int cursor);
}
