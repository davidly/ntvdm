// POSIX terminals normally report characters, not key transitions. Negotiate
// https://sw.kovidgoyal.net/kitty/keyboard-protocol/ only on an interactive tty.
#pragma once

#include "keyboard_event.hxx"

#ifndef NTVDM_PC
#if defined( __linux__ ) && defined( __has_include )
#if __has_include(<linux/tiocl.h>) && __has_include(<linux/kd.h>) && __has_include(<linux/keyboard.h>)
#define NTVDM_LINUX_VC
#include <sys/ioctl.h>
#include <linux/kd.h>
#include <linux/tiocl.h>
#include <linux/keyboard.h>
#endif
#endif

static bool g_kitty = false;
static bool g_linuxVC = false;
static string g_probeInput;

// Preserve characters typed while waiting for the reply, including legacy
// escape sequences. Only the emulator thread reads this buffer.
static bool terminal_ready()
{
    return !g_probeInput.empty() || g_consoleConfig.portable_kbhit();
}

static int terminal_byte()
{
    if ( g_probeInput.empty() )
        return g_consoleConfig.portable_getch();
    unsigned char c = g_probeInput[ 0 ];
    g_probeInput.erase( 0, 1 );
    return c;
}

static void end_terminal_keyboard()
{
    if ( g_kitty )
    {
        printf( "\x1b[?1004l\x1b[<u" );
        fflush( stdout );
        g_kitty = false;
    }
}

static void start_terminal_keyboard()
{
    // The private SDL terminal always sends Kitty key events. Skip the
    // timed probe because the window may still be starting up.
    if ( getenv( "NTVDM_PC_PTY" ) )
    {
        g_kitty = true;
        return;
    }
    if ( g_InEmulator || !isatty( STDIN_FILENO ) )
        return;
#ifdef NTVDM_LINUX_VC
    unsigned char leds;
    g_linuxVC = ( 0 == ioctl( STDIN_FILENO, KDGKBLED, &leds ) );
    if ( g_linuxVC )
        return;
#endif
    if ( !isatty( STDOUT_FILENO ) || getenv( "NTVDM_LEGACY_KEYS" ) )
        return;

    printf( "\x1b[?u" );
    fflush( stdout );
    auto deadline = steady_clock::now() + milliseconds( 80 );
    while ( g_probeInput.size() < 256 )
    {
        auto left = duration_cast<microseconds>( deadline - steady_clock::now() ).count();
        if ( left <= 0 )
            break;
        timeval timeout = {};
        timeout.tv_usec = (long) left;
        fd_set input;
        FD_ZERO( &input );
        FD_SET( STDIN_FILENO, &input );
        if ( select( 1, &input, 0, 0, &timeout ) <= 0 )
            break;

        char c;
        if ( 1 != read( STDIN_FILENO, &c, 1 ) )
            break;
        g_probeInput += c;
        if ( 'u' != c )
            continue;
        size_t start = g_probeInput.rfind( "\x1b[?" );
        if ( string::npos == start || start + 4 >= g_probeInput.size() ||
             g_probeInput.find_first_not_of( "0123456789", start + 3 ) != g_probeInput.size() - 1 )
            continue;
        g_probeInput.erase( start );
        // Push disambiguation, event types, alternate keys, all keys and text.
        // Focus loss must also clear held keys if their releases go elsewhere.
        printf( "\x1b[>31u\x1b[?1004h" );
        fflush( stdout );
        g_kitty = true;
        atexit( end_terminal_keyboard );
        break;
    }
    if ( !g_probeInput.empty() )
        g_KbdPeekAvailable = true;
}

#ifdef NTVDM_LINUX_VC
static void poll_linux_console()
{
    // Linux VTs expose keymap modifiers. Default maps have one shared Shift.
    unsigned char shifts = TIOCL_GETSHIFTSTATE, leds;
    if ( ioctl( STDIN_FILENO, TIOCLINUX, &shifts ) || ioctl( STDIN_FILENO, KDGKBLED, &leds ) )
        return;
    uint8_t flags = ( g_keyboardFlags & 0x80 ) | ( ( leds & 7 ) << 4 );
    if ( shifts & ( 1 << KG_SHIFTR ) ) flags |= 1;
    if ( shifts & ( ( 1 << KG_SHIFT ) | ( 1 << KG_SHIFTL ) ) ) flags |= 2;
    if ( shifts & ( ( 1 << KG_CTRL ) | ( 1 << KG_CTRLL ) | ( 1 << KG_CTRLR ) ) ) flags |= 4;
    if ( shifts & ( ( 1 << KG_ALT ) | ( 1 << KG_ALTGR ) ) ) flags |= 8;
    g_keyboardFlags = flags;
    cpu.setmbyte( 0x40, 0x17, flags );
}
#endif

// CSI key[:shifted[:base]] ; modifiers[:event] ; text[:...] final.
// A sequence can span multiple input reads. Never block waiting for its tail.
static bool decode_terminal_key( unsigned char c, TerminalKey & k )
{
    static string seq;
    if ( 27 == c )
    {
        seq = "\x1b";
        return false;
    }
    if ( seq.empty() )
    {
        k.key = c;
        return true;
    }
    if ( 1 == seq.size() )
    {
        if ( '[' == c || 'O' == c )
            seq += c;
        else
            seq.clear();
        return false;
    }
    if ( c < 0x40 )
    {
        if ( seq.size() < 128 )
            seq += c;
        return false;
    }

    string params = seq.substr( 2 );
    seq.clear();
    if ( 'O' == c && params.empty() ) // focus out
    {
        g_keyboardFlags &= 0xf0;
        return false;
    }
    unsigned fields[ 3 ][ 3 ] = {};
    unsigned field = 0, part = 0;
    for ( char ch : params )
    {
        if ( ';' == ch ) { field++; part = 0; }
        else if ( ':' == ch ) part++;
        else if ( ch < '0' || ch > '9' || field > 2 ) return false;
        else if ( part < 3 )
        {
            unsigned & v = fields[ field ][ part ];
            if ( v > 111411 ) return false;
            v = v * 10 + ch - '0';
        }
    }
    k.key = fields[ 0 ][ 0 ];
    k.shifted = fields[ 0 ][ 1 ];
    k.base = fields[ 0 ][ 2 ];
    if ( fields[ 1 ][ 0 ] ) k.mods = fields[ 1 ][ 0 ] - 1;
    if ( fields[ 1 ][ 1 ] ) k.event = fields[ 1 ][ 1 ];
    k.text = fields[ 2 ][ 0 ];
    if ( k.event > 3 ) return false;
    if ( 'u' == c ) return k.key != 0;

    // Navigation and function keys retain their xterm final bytes.
    if ( '~' == c )
    {
        static const unsigned tilde[] = { 0,57356,57348,57349,57357,57354,57355,57356,57357,0,0,
                                         57364,57365,57366,57367,57368,0,57369,57370,57371,57372,
                                         57373,0,57374,57375 };
        if ( k.key >= _countof( tilde ) ) return false;
        k.key = tilde[ k.key ];
        return k.key != 0;
    }
    if ( 'A' <= c && c <= 'H' )
    {
        static const unsigned nav[] = { 57352,57353,57351,57350,57427,57357,0,57356 };
        k.key = nav[ c - 'A' ];
        return k.key != 0;
    }
    if ( 'P' <= c && c <= 'S' )
    {
        k.key = 57364 + c - 'P';
        return true;
    }
    if ( 'Z' == c ) { k.key = 9; k.mods |= 1; return true; }
    return false;
}
#endif

static void terminal_key( TerminalKey k, CKbdBuffer & buffer )
{
    bool release = ( 3 == k.event ), shift = ( k.mods & 1 ), alt = ( k.mods & 2 ), ctrl = ( k.mods & 4 );
    uint8_t shifts = g_keyboardFlags & 3;
    uint8_t scan = 0, ascii = 0;
    bool modifier = true;
    switch ( k.key )
    {
        case 57441: scan = 0x2a; shifts = release ? shifts & ~2 : shifts | 2; break;
        case 57447: scan = 0x36; shifts = release ? shifts & ~1 : shifts | 1; break;
        case 57442: case 57448: scan = 0x1d; ctrl = !release || ctrl; break;
        case 57443: case 57449: scan = 0x38; alt = !release || alt; break;
        case 57358: scan = 0x3a; break;
        case 57359: scan = 0x46; if ( 1 == k.event ) g_keyboardFlags ^= 0x10; break;
        case 57360: scan = 0x45; break;
        default: modifier = false;
    }
    // The modifier field is a snapshot, including Caps Lock and Num Lock.
    // A chord may arrive without an earlier standalone Shift event.
    if ( 57441 != k.key && 57447 != k.key )
        shifts = !shift ? 0 : shifts ? shifts : 2;
    g_keyboardFlags = ( g_keyboardFlags & 0x90 ) | shifts | ( ctrl ? 4 : 0 ) | ( alt ? 8 : 0 ) |
                      ( ( k.mods & 64 ) ? 0x40 : 0 ) | ( ( k.mods & 128 ) ? 0x20 : 0 );

    if ( !modifier )
    {
        static const uint8_t nav[] = { 82,83,75,77,72,80,73,81,71,79 };
        if ( 57348 <= k.key && k.key <= 57357 ) scan = nav[ k.key - 57348 ];
        else if ( 57364 <= k.key && k.key <= 57375 )
            scan = ( k.key <= 57373 ) ? 59 + k.key - 57364 : 87 + k.key - 57374;
        else if ( 57399 <= k.key && k.key <= 57414 )
        {
            static const uint8_t keypad[] = { 82,79,80,81,75,76,77,71,72,73,83,53,55,74,78,28 };
            scan = keypad[ k.key - 57399 ];
            ascii = "0123456789./*-+\r"[ k.key - 57399 ];
        }
        else if ( 57417 <= k.key && k.key <= 57427 )
        {
            static const uint8_t keypadNav[] = { 75,77,72,80,73,81,71,79,82,83,76 };
            scan = keypadNav[ k.key - 57417 ];
        }
        else if ( k.key < 128 )
        {
            unsigned key = k.key;
            scan = ascii_to_scancode[ ( k.base && k.base < 128 ) ? k.base : key ];
            ascii = key;
            if ( 127 == key ) ascii = ctrl ? 127 : 8;
            else if ( 13 == key && ctrl ) ascii = 10;
            else if ( ctrl && 'a' <= key && key <= 'z' ) ascii = key - 'a' + 1;
            else if ( ctrl && ( '2' == key || '6' == key || ' ' == key ) ) ascii = 0;
            else if ( !ctrl && !alt )
            {
                if ( k.text && k.text < 128 ) ascii = k.text;
                else if ( 'a' <= key && key <= 'z' )
                    ascii = ( shift != !!( k.mods & 64 ) ) ? key - 32 : key;
                else if ( shift )
                {
                    if ( k.shifted && k.shifted < 128 ) ascii = k.shifted;
                    else
                    {
                        const char * plain = "1234567890-=[]\\;',./\x60";
                        const char * found = strchr( plain, key );
                        if ( found ) ascii = "!@#$%^&*()_+{}|:\"<>?~"[ found - plain ];
                    }
                }
            }
        }
        else
            return;
        if ( 82 == scan && !ascii && 1 == k.event )
            g_keyboardFlags ^= 0x80;
    }

    if ( scan )
        g_rawScancodes.Push( release ? scan | 0x80 : scan );
    if ( modifier || release )
        return;

    // Shift reverses Num Lock on the PC keypad. Keep the real Shift
    // state in the BIOS flags when translating a navigation key.
    if ( 57417 <= k.key && k.key <= 57427 && ( k.mods & 128 ) )
        shift = false;
    if ( translate_key( ascii, scan, shift, ctrl, alt ) )
    {
        if ( 3 == ascii && 0x2e == scan )
            g_SendControlCInt = true;
        buffer.Add( ascii, scan );
    }
}
