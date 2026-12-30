// Decoded Kitty key event, also supplied directly by SDL.
#pragma once
struct TerminalKey
{
    unsigned key = 0, shifted = 0, base = 0, mods = 0, event = 1, text = 0;
};
