#pragma once

#ifdef _WIN32
    #include <fcntl.h> // _O_BINARY for the _setmode() call in ConsoleConfiguration()
#endif

#ifdef __mc68000__
extern "C" int clock_gettime( clockid_t id, struct timespec * res );
#endif

static bool s_convert_redirected_LF_to_CR = false;

// See portable_kbhit()/redirected_getch() below: a non-tty stdin peek has
// to actually consume a byte at the fd level to know if one's really
// there, so it's cached here for redirected_getch() to return next.
static bool s_kbhitPeekAvailable = false;
static char s_kbhitPeekByte = 0;

// That cache isn't locked, so only one thread may read redirected input: if two
// threads each read a byte into it at once, one byte is lost. ntvdm keeps its
// keyboard thread off redirected input for this reason. Debug builds check that
// every call comes from the thread that made the first one. (Targets without
// threads skip the check.)
#if !defined( NDEBUG ) && !defined( WATCOMDOS ) && !defined( WATCOMLINUX ) && !defined( __mc68000__ ) && !defined( sparc )
#include <cassert>
#include <thread>
static void assert_single_redirected_reader()
{
    static const std::thread::id reader = std::this_thread::get_id();
    assert( reader == std::this_thread::get_id() && "redirected input read from more than one thread" );
}
#else
static void assert_single_redirected_reader() {}
#endif

#ifdef WATCOMDOS

#include <conio.h>
#include <graph.h>
#include <dos.h>

class ConsoleConfiguration
{
    private:
        bool outputEstablished;
        void (__interrupt __far * prev_int_23)();
        static void __interrupt __far controlc_routine() {}
        
    public:
        ConsoleConfiguration() : outputEstablished( false ), prev_int_23( 0 ) {}
        ~ConsoleConfiguration() {}

        static void ConvertRedirectedLFToCR( bool c ) { s_convert_redirected_LF_to_CR = c; }

        void EstablishConsoleOutput( int16_t width = 80, int16_t height = 24, bool utf8 = false )
        {
            if ( outputEstablished )
                return;

            outputEstablished = true;
            _setvideomode( 3 ); // 80x25 color text

            // hook the ^C interrupt so the default handler doesn't terminate the app

            prev_int_23 = _dos_getvect( 0x23 );
            _dos_setvect( 0x23, controlc_routine );
        } //EstablishConsoleOutput

        static int portable_kbhit() { return kbhit(); }
        static int throttled_kbhit() { return kbhit(); }
        static int portable_getch() { return getch(); }
        static char * portable_gets_s( char * buf, size_t bufsize ) { return gets( buf ); }

        void MakeKeyboardInputRaw() {};

        void RestoreConsoleInput()
        {
            if ( 0 != prev_int_23 )
            {
                _dos_setvect( 0x23, prev_int_23 );
                prev_int_23 = 0;
            }
        } //RestoreConsoleInput

        void RestoreConsoleOutput( bool clearScreen = true )
        {
            outputEstablished = false;
        } //RestoreConsoleOutput

        void RestoreConsole( bool clearScreen = true )
        {
            RestoreConsoleInput();
            RestoreConsoleOutput( clearScreen );
        } //RestoreConsole

        bool IsOutputEstablished() { return outputEstablished; }
};

#else

#ifdef WATCOMLINUX
    #include <termios.h>
    #include <sys/select.h>
    
    inline void cfmakeraw(struct termios *t) // Open Watcom 2.0 targeting Linux doesn't provide this function
    {
        /* Disable input processing: ignore breaks, parity, cr-to-nl, and flow control */
        t->c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
        
        /* Disable output processing (e.g., nl-to-cr translation) */
        t->c_oflag &= ~OPOST;
        
        /* Disable echoing, canonical mode (line buffering), signals, and extended functions */
        t->c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
        
        /* Set character size to 8 bits and disable parity */
        t->c_cflag &= ~(CSIZE | PARENB);
        t->c_cflag |= CS8;
        
        /* Set non-blocking/character-at-a-time read behavior */
        t->c_cc[VMIN] = 1;  /* Minimum characters to read */
        t->c_cc[VTIME] = 0; /* No timeout */
    } //cfmakeraw
#else
    #include <chrono>
    using namespace std;
    using namespace std::chrono;
#endif

class ConsoleConfiguration
{
    private:
        #ifdef _WIN32
            HANDLE consoleOutputHandle;
            HANDLE consoleInputHandle;
            WINDOWPLACEMENT oldWindowPlacement;
            CONSOLE_SCREEN_BUFFER_INFOEX oldScreenInfo;
            DWORD oldOutputConsoleMode, oldInputConsoleMode;
            bool outputModeChanged;
            CONSOLE_CURSOR_INFO oldCursorInfo;
            int16_t setWidth;
            UINT oldOutputCP;
            static const size_t longestEscapeSequence = 10; // probably overkill
            char aReady[ 1 + longestEscapeSequence ];
        #else
            struct termios orig_termios;
        #endif

        bool inputEstablished, outputEstablished;

#ifdef _WIN32
        // Plain text also needs delayed wrapping. A CR/LF after the last
        // column must advance only one row, even before the first ESC.
        void EnableDelayedWrap()
        {
            if ( outputModeChanged || !GetConsoleMode( consoleOutputHandle, &oldOutputConsoleMode ) )
                return;
            DWORD mode = oldOutputConsoleMode | ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN;
            if ( mode != oldOutputConsoleMode )
                outputModeChanged = SetConsoleMode( consoleOutputHandle, mode ) != 0;
        }
        // this function takes Windows keyboard input and produces Linux keyboard input
        bool process_key_event( INPUT_RECORD & rec, char * pout )
        {
            *pout = 0;

            if ( KEY_EVENT != rec.EventType )
                return false;
        
            if ( !rec.Event.KeyEvent.bKeyDown )
                return false;
        
            const uint8_t asc = rec.Event.KeyEvent.uChar.AsciiChar;
            const uint8_t sc = (uint8_t) rec.Event.KeyEvent.wVirtualScanCode;
        
            // don't pass back just an Alt/ctrl/shift/capslock without another character
            if ( ( 0 == asc ) && ( 0x38 == sc || 0x1d == sc || 0x2a == sc || 0x3a == sc || 0x36 == sc ) )
                return false;
        
            bool fshift = ( 0 != ( rec.Event.KeyEvent.dwControlKeyState & SHIFT_PRESSED ) );
            bool fctrl = ( 0 != ( rec.Event.KeyEvent.dwControlKeyState & ( LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED ) ) );
            bool falt = ( 0 != ( rec.Event.KeyEvent.dwControlKeyState & ( LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED ) ) );
        
            tracer.Trace( "    process key event sc/asc %02x%02x, shift %d, ctrl %d, alt %d\n", sc, asc, fshift, fctrl, falt );
        
            // control+ 1, 3-5, and 7-0 should be swallowed. 2 and 6 are allowed.
            if ( fctrl && ( 2 == sc || 4 == sc || 5 == sc || 6 == sc || 8 == sc || 9 == sc || 0xa == sc || 0xb == sc ) )
                return false;
        
            // control+ =, ;, ', `, ,, ., / should be swallowed
            if ( fctrl && ( 0x0d == sc || 0x27 == sc || 0x28 == sc || 0x29 == sc || 0x33 == sc || 0x34 == sc || 0x35 == sc ) )
                return false;
        
            // alt+ these characters has no meaning
            if ( falt && ( '\'' == asc || '`' == asc || ',' == asc || '.' == asc || '/' == asc || 0x4c == sc ) )
                return false;

            pout[ 0 ] = asc;
            pout[ 1 ] = 0;

            if ( falt && asc >= ' ' && asc <= 0x7f )
            {
                sprintf( pout, "\033%c", asc );
            }
            else if ( 0x01 == sc ) // ESC
            {
                // can't test on Windows if ( falt ) ;
            }
            else if ( 0x0e == sc ) // Backspace
            {
                if ( falt )
                {
                    pout[ 0 ] = 0x1b;
                    pout[ 1 ] = 0x7f;
                    pout[ 2 ] = 0;
                }
                else if ( fctrl )
                    pout[ 0 ] = 8;
                else
                    pout[ 0 ] = 0x7f; // shift and no shift
            }
            else if ( 0x0f == sc ) // Tab
            {
                // can't test on Windows if ( falt ) ;
                // can't test on Windows else if ( fctrl ) ;
                if ( fshift ) strcpy( pout, "\033[Z" );
            }
            else if ( 0x35 == sc ) // keypad /
            {
                if ( falt ) strcpy( pout, "\033/" );
                else if ( fctrl ) *pout = 31;
            }
            else if ( 0x37 == sc ) // keypad *
            {
                if ( falt ) strcpy( pout, "\033*" );
                else if ( fctrl ) *pout = 10;
            }
            else if ( sc >= 0x3b && sc <= 0x44 ) // F1 - F10
            {
                if ( falt )
                {
                    if ( sc >= 0x3b && sc <= 0x3e )
                        sprintf( pout, "\033[1;3%c", sc - 0x3b + 80 );
                    else if ( sc == 0x3f )
                        strcpy( pout, "\033[15;3~" );
                    else if ( sc >= 0x40 && sc <= 0x42 )
                        sprintf( pout, "\033[1%c;3~", 55 + sc - 0x40 );
                    else if ( sc >= 0x43 && sc <= 0x44 )
                        sprintf( pout, "\033[2%c;3~", 48 + sc - 0x43 );
                }
                else if ( fctrl )
                {
                    if ( sc >= 0x3b && sc <= 0x3e )
                        sprintf( pout, "\033[1;5%c", sc - 0x3b + 80 );
                    else if ( sc == 0x3f )
                        strcpy( pout, "\033[15;5~" );
                    else if ( sc >= 0x40 && sc <= 0x42 )
                        sprintf( pout, "\033[2%c;5~", 55 + sc - 0x40 );
                    else if ( sc >= 0x43 && sc <= 0x44 )
                        sprintf( pout, "\033[2%c;5~", 48 + sc - 0x43 );
                }
                else if ( fshift )
                {
                    if ( sc >= 0x3b && sc <= 0x3e )
                        sprintf( pout, "\033[1;2%c", sc - 0x3b + 80 );
                    else if ( sc == 0x3f )
                        strcpy( pout, "\033[15;2~" );
                    else if ( sc >= 0x40 && sc <= 0x42 )
                        sprintf( pout, "\033[1%c;2~", 55 + sc - 0x40 );
                    else if ( sc >= 0x43 && sc <= 0x44 )
                        sprintf( pout, "\033[2%c;2~", 48 + sc - 0x43 );
                }
                else
                {
                    if ( sc >= 0x3b && sc <= 0x3e )
                        sprintf( pout, "\033O%c", 80 + sc - 0x3b );
                    else if ( sc == 0x3f )
                        strcpy( pout, "\033[15~" );
                    else if ( sc >= 0x40 && sc <= 0x42 )
                        sprintf( pout, "\033[1%c~", 55 + sc - 0x40 );
                    else
                        sprintf( pout, "\033[2%c~", 48 + sc - 0x43 );
                }
            }
            else if ( 0x47 == sc ) // Home
            {
                if ( falt ) strcpy( pout, "\033[1;3H" );
                else if ( fctrl ) strcpy( pout, "\033[1;5H" );
                else if ( fshift ) strcpy( pout, "\033[1;2H" );
                else strcpy( pout, "\033[H" );
            }
            else if ( 0x48 == sc ) // up arrow
            {
                if ( falt ) strcpy( pout, "\033[1;3A" );
                else if ( fctrl ) strcpy( pout, "\033[1;5A" );
                else if ( fshift ) strcpy( pout, "\033[1;2A" );
                else strcpy( pout, "\033[A" );
            }
            else if ( 0x49 == sc ) // page up
            {
                if ( falt ) strcpy( pout, "\033[5;3~" );
                else if ( fctrl ) strcpy( pout, "\033[5;5~" );
                else if ( fshift ) strcpy( pout, "\033[5;2~" );
                else strcpy( pout, "\033[5~" );
            }
            else if ( 0x4a == sc ) // keypad -
            {
                if ( falt ) strcpy( pout, "\033-" );
                // can't test on Windows else if ( fctrl ) ;
            }
            else if ( 0x4b == sc ) // left arrow
            {
                if ( falt ) strcpy( pout, "\033[1;3D" );
                else if ( fctrl ) strcpy( pout, "\033[1;5D" );
                else if ( fshift ) strcpy( pout, "\033[1;2D" );
                else strcpy( pout, "\033[D" );
            }
            else if ( 0x4c == sc ) // keypad 5
            {
                // no output on Linux if ( fctrl ) ;
                // no output on Linux else if ( fshift ) ;
            }
            else if ( 0x4d == sc ) // right arrow
            {
                if ( falt ) strcpy( pout, "\033[1;3C" );
                else if ( fctrl ) strcpy( pout, "\033[1;5C" );
                else if ( fshift ) strcpy( pout, "\033[1;2C" );
                else strcpy( pout, "\033[C" );
            }
            else if ( 0x4e == sc ) // keypad +
            {
                if ( falt ) strcpy( pout, "\033+" );
                else if ( fshift ) *pout = 43;
                else if ( fctrl ) *pout = 43;
                else *pout = 43;
            }
            else if ( 0x4f == sc ) // End
            {
                if ( falt ) strcpy( pout, "\033[1;3F" );
                else if ( fctrl ) strcpy( pout, "\033[1;5F" );
                else if ( fshift ) strcpy( pout, "\033[1;2F" );
                else strcpy( pout, "\033[F" );
            }
            else if ( 0x50 == sc ) // down arrow
            {
                if ( falt ) strcpy( pout, "\033[1;3B" );
                else if ( fctrl ) strcpy( pout, "\033[1;5B" );
                else if ( fshift ) strcpy( pout, "\033[1;2B" );
                else strcpy( pout, "\033[B" );
            }
            else if ( 0x51 == sc ) // page down
            {
                if ( falt ) strcpy( pout, "\033[6;3~" );
                else if ( fctrl ) strcpy( pout, "\033[6;5~" );
                else if ( fshift ) strcpy( pout, "\033[6;2~" );
                else strcpy( pout, "\033[6~" );
            }
            else if ( 0x52 == sc ) // INS
            {
                if ( falt ) strcpy( pout, "\033[2;3~" );
                else if ( fctrl ) strcpy( pout, "\033[2;5~" );
                else if ( fshift ) ; // can't repro on windows
                else strcpy( pout, "\033[2~" );
            }
            else if ( 0x53 == sc ) // Del
            {
                if ( falt ) strcpy( pout, "\033[3;3~" );
                else if ( fctrl ) strcpy( pout, "\033[3;5~" );
                else if ( fshift ) strcpy( pout, "\033[3;2~" );
                else strcpy( pout, "\033[3~" );
            }
            else if ( 0x57 == sc || 0x58 == sc ) // F11 - F12
            {
                if ( falt ) sprintf( pout, "\033[2%c;3~", sc - 0x57 + 51 );
                else if ( fctrl ) sprintf( pout, "\033[2%c;5~", sc - 0x57 + 51 );
                else if ( fshift ) sprintf( pout, "\033[2%c;2~", sc - 0x57 + 51 );
                else sprintf( pout, "\033[2%c~", 51 + sc - 0x57 );
            }

            return true;
        } //process_key_event
#endif // _WIN32

    public:
        #ifdef _WIN32
            ConsoleConfiguration() : oldOutputConsoleMode( 0 ), oldInputConsoleMode( 0 ),
                                     outputModeChanged( false ), setWidth( 0 ), oldOutputCP( 0 ),
                                     inputEstablished( false ), outputEstablished( false )
            {
                _setmode( _fileno( stdin ), _O_BINARY ); // stop the CRT from treating 0x1A as EOF
                                                         // and CRLF as LF on redirected stdin reads

                oldWindowPlacement = {0};
                oldScreenInfo = {0};
                oldCursorInfo = {0};

                consoleOutputHandle = GetStdHandle( STD_OUTPUT_HANDLE );
                consoleInputHandle = GetStdHandle( STD_INPUT_HANDLE );
                EnableDelayedWrap();

                EstablishConsoleInput();

                memset( aReady, 0, sizeof( aReady ) );
            } //ConsoleConfiguration
        #else
            ConsoleConfiguration() : inputEstablished( false ), outputEstablished( false )
            {
                EstablishConsoleInput();
            } //ConsoleConfiguration
        #endif

        ~ConsoleConfiguration()
        {
            RestoreConsole();
        }

        static void ConvertRedirectedLFToCR( bool c ) { s_convert_redirected_LF_to_CR = c; }

        bool IsOutputEstablished() { return outputEstablished; }

        #ifdef _WIN32
            HANDLE GetOutputHandle() { return consoleOutputHandle; };
            HANDLE GetInputHandle() { return consoleInputHandle; };
        #endif

        void SetCursorInfo( uint32_t size ) // 0 to 100
        {
            #ifdef _WIN32
                if ( 0 != consoleOutputHandle )
                {
                    CONSOLE_CURSOR_INFO info = {0};
                    if ( 0 == size )
                    {
                        info.dwSize = 1;
                        info.bVisible = FALSE;
                    }
                    else
                    {
                        info.dwSize = size;
                        info.bVisible = TRUE;
                    }
        
                    SetConsoleCursorInfo( consoleOutputHandle, &info );
                }
             #else
                if ( outputEstablished )
                {
                    if ( 0 == size )
                        printf( "\x1b[?25l" );
                    else
                        printf( "\x1b[?25h" );
                    fflush( stdout );
                }
             #endif
        } //SetCursorInfo

        void EstablishConsoleInput( void * pCtrlCRoutine = 0 )
        {
            if ( !isatty( fileno( stdin ) ) )
                return;

            if ( inputEstablished )
                RestoreConsoleInput();

            #ifdef _WIN32
                if ( !GetConsoleMode( consoleInputHandle, &oldInputConsoleMode ) )
                    return;

                if ( 0 == pCtrlCRoutine )
                {
                    DWORD dwMode = oldInputConsoleMode;
                    dwMode &= ~( ENABLE_LINE_INPUT | ENABLE_PROCESSED_INPUT );
                    SetConsoleMode( consoleInputHandle, dwMode );
                    tracer.Trace( "old and new console input mode: %#x, %#x\n", oldInputConsoleMode, dwMode );
                }
                else
                {
                    // don't automatically have ^c terminate the app. ^break will still terminate the app
                 
                    PHANDLER_ROUTINE handler = (PHANDLER_ROUTINE) pCtrlCRoutine;
                    SetConsoleCtrlHandler( handler, TRUE );
                }
            #else
                tcgetattr( 0, &orig_termios ); // save this in case it changes so it can be restored at shutdown
            #endif

            inputEstablished = true;
        } //EstablishConsoleInput

        void MakeKeyboardInputRaw()
        {
            #ifndef WIN32
                // make input raw so it's possible to peek to see if a keystroke is available
        
                struct termios new_termios;
                memcpy( &new_termios, &orig_termios, sizeof( new_termios ) );
        
                cfmakeraw( &new_termios );
                new_termios.c_oflag = orig_termios.c_oflag;
                tcsetattr( 0, TCSANOW, &new_termios );
            #endif
        } //MakeKeyboardInputRaw

        void EstablishConsoleOutput( int16_t width = 80, int16_t height = 24, bool utf8 = false )
        {
            tracer.Trace( "  EstablishConsoleOutput width %u height %u, outputEstablished %d\n", width, height, outputEstablished );
            if ( outputEstablished )
                return;

            #ifdef _WIN32
                GetConsoleCursorInfo( consoleOutputHandle, &oldCursorInfo );
                // UTF-8 guests also need the correct code page without a window resize.
                oldOutputCP = GetConsoleOutputCP();
                if ( oldOutputCP && ( utf8 || width ) && isatty( fileno( stdout ) ) )
                    SetConsoleOutputCP( utf8 ? CP_UTF8 : 437 );
        
                if ( 0 != width )
                {
                    oldWindowPlacement.length = sizeof oldWindowPlacement;
                    GetWindowPlacement( GetConsoleWindow(), &oldWindowPlacement );

                    oldScreenInfo.cbSize = sizeof oldScreenInfo;
                    GetConsoleScreenBufferInfoEx( consoleOutputHandle, &oldScreenInfo );
                
                    CONSOLE_SCREEN_BUFFER_INFOEX newInfo;
                    memcpy( &newInfo, &oldScreenInfo, sizeof newInfo );

                    setWidth = width;
                    newInfo.dwSize.X = width;
                    newInfo.dwSize.Y = height;
                    newInfo.dwMaximumWindowSize.X = width;
                    newInfo.dwMaximumWindowSize.Y = height;
                    // SetConsoleScreenBufferInfoEx treats the right and bottom
                    // edges as exclusive. Reusing the queried rectangle loses
                    // a row and moves the VT cursor origin after scrolling.
                    newInfo.srWindow.Left = newInfo.srWindow.Top = 0;
                    newInfo.srWindow.Right = width;
                    newInfo.srWindow.Bottom = height;

                    newInfo.wAttributes = FOREGROUND_RED | FOREGROUND_BLUE | FOREGROUND_GREEN;

                    // legacy DOS RGB values
                    newInfo.ColorTable[ 0 ] = 0;
                    newInfo.ColorTable[ 1 ] = 0x800000;
                    newInfo.ColorTable[ 2 ] = 0x008000;
                    newInfo.ColorTable[ 3 ] = 0x808000;
                    newInfo.ColorTable[ 4 ] = 0x000080;
                    newInfo.ColorTable[ 5 ] = 0x800080;
                    newInfo.ColorTable[ 6 ] = 0x008080;
                    newInfo.ColorTable[ 7 ] = 0xc0c0c0;
                    newInfo.ColorTable[ 8 ] = 0x808080;
                    newInfo.ColorTable[ 9 ] = 0xff0000;
                    newInfo.ColorTable[ 10 ] = 0x00ff00;
                    newInfo.ColorTable[ 11 ] = 0xffff00;
                    newInfo.ColorTable[ 12 ] = 0x0000ff;
                    newInfo.ColorTable[ 13 ] = 0xff00ff;
                    newInfo.ColorTable[ 14 ] = 0x00ffff;
                    newInfo.ColorTable[ 15 ] = 0xffffff;
                    SetConsoleScreenBufferInfoEx( consoleOutputHandle, &newInfo );

                    COORD newSize = { width, height };
                    SetConsoleScreenBufferSize( consoleOutputHandle, newSize );
                }
            
                EnableDelayedWrap();
            #else
                if ( isatty( fileno( stdout ) ) )
                {
                    printf( "%c[1 q", 27 ); // 1 == cursor blinking block. 
                    fflush( stdout );
                }
            #endif

                outputEstablished = true;

            if ( 0 != width )
                SendClsSequence();
        } //EstablishConsoleOutput

        void RestoreConsoleInput()
        {
            if ( inputEstablished )
            {
                #ifdef _WIN32
                    SetConsoleMode( consoleInputHandle, oldInputConsoleMode );
                #else
                    tcsetattr( 0, TCSANOW, &orig_termios );
                #endif

                inputEstablished = false;
            }
        } //RestoreConsoleInput
        
        void RestoreConsoleOutput( bool clearScreen = true )
        {
            if ( outputEstablished )
            {
                #if !defined( _WIN32 )
                    if ( isatty( fileno( stdout ) ) )
                    {
                        printf( "%c[0m", 27 ); // turn off display attributes
                        fflush( stdout );
                    }
                #endif

                if ( clearScreen )
                    SendClsSequence();

                #ifdef _WIN32
                    if ( oldOutputCP )
                        SetConsoleOutputCP( oldOutputCP );
                    SetConsoleCursorInfo( consoleOutputHandle, & oldCursorInfo );
    
                    if ( 0 != setWidth )
                    {
                        SetConsoleScreenBufferInfoEx( consoleOutputHandle, & oldScreenInfo );
                        SetWindowPlacement( GetConsoleWindow(), & oldWindowPlacement );
                    }
                #endif

                outputEstablished = false;
            }
            #ifdef _WIN32
                if ( outputModeChanged )
                {
                    SetConsoleMode( consoleOutputHandle, oldOutputConsoleMode );
                    outputModeChanged = false;
                }
            #endif
        } //RestoreConsoleOutput

        void RestoreConsole( bool clearScreen = true )
        {
            RestoreConsoleInput();
            RestoreConsoleOutput( clearScreen );
        } //RestoreConsole

        void SendClsSequence()
        {
            if ( isatty( fileno( stdout ) ) )
            {
                printf( "\x1b[2J" ); // clear the screen
                printf( "\x1b[1G" ); // cursor to top line
                printf( "\x1b[1d" ); // cursor to left side
                fflush( stdout );
            }
        } //SendClsSequence

        void ClearScreen()
        {
            #ifdef _WIN32
                if ( 0 != consoleOutputHandle )
                    SendClsSequence();
                else
                {
                    HANDLE hcon = GetStdHandle( STD_OUTPUT_HANDLE );
                    DWORD dwMode = 0;
                    GetConsoleMode( hcon, &dwMode );
                    DWORD oldMode = dwMode;
                    dwMode |= ( ENABLE_VIRTUAL_TERMINAL_PROCESSING | ENABLE_WINDOW_INPUT );
                    SetConsoleMode( hcon, dwMode );
                    SendClsSequence();
                    SetConsoleMode( hcon, oldMode );
                }
            #else
                SendClsSequence();
            #endif
        } //ClearScreen

        int portable_kbhit()
        {
            if ( !isatty( fileno( stdin ) ) )
            {
                // feof(stdin) is a poor proxy for "is a character ready":
                // it's a sticky flag only set AFTER a read attempt
                // discovers end-of-stream, so it wrongly reports "ready"
                // for a non-tty stdin nothing has read from yet (e.g.
                // redirected from /dev/null or a closed pipe at process
                // start). Seen in practice as a CP/M app's BDOS 11
                // (buffered console status) correctly saying "not ready"
                // while a subsequent BDOS 6 (direct console I/O) poll of
                // that same never-yet-read stdin said "ready". Do a real
                // read attempt instead, and cache any byte it finds -
                // read() at the fd level is inherently destructive - so
                // redirected_getch() returns exactly that byte next
                // rather than a different (or no) one.
                assert_single_redirected_reader();
                if ( s_kbhitPeekAvailable )
                    return true;

                char data;
                if ( 1 == read( 0, &data, 1 ) )
                {
                    s_kbhitPeekByte = data;
                    s_kbhitPeekAvailable = true;
                    return true;
                }
                return false;
            }

            #ifdef _WIN32
                if ( 0 != aReady[ 0 ] )
                    return true;
                return _kbhit();
            #else
                fd_set set;
                FD_ZERO( &set );
                FD_SET( STDIN_FILENO, &set );
                struct timeval timeout = {0};
                return ( select( 1, &set, NULL, NULL, &timeout ) > 0 );
            #endif
        } //portable_kbhit

#ifdef _WIN32
        // For a thread other than the one reading input (ntvdm's keyboard thread): is console
        // input waiting? Unlike portable_kbhit() it doesn't look at aReady, the keys already read
        // and decoded, which linux_getch() changes without a lock. Keys left in aReady are seen by
        // the reading thread's own portable_kbhit() calls.
        bool console_input_pending() { return 0 != _kbhit(); }
#endif

        static int redirected_getch()
        {
            assert( !isatty( fileno( stdin ) ) );
            assert_single_redirected_reader();
            static bool look_ahead_available = false;
            static char look_ahead = 0;

            if ( look_ahead_available )
            {
                look_ahead_available = false;
                return look_ahead;
            }

            char data;
            int got_byte;
            if ( s_kbhitPeekAvailable )
            {
                // portable_kbhit() already consumed this byte from the fd
                // to answer a readiness check; return that exact byte
                // instead of doing a second, separate read() here.
                s_kbhitPeekAvailable = false;
                data = s_kbhitPeekByte;
                got_byte = 1;
            }
            else
                got_byte = ( 1 == read( 0, &data, 1 ) );

            if ( got_byte )
            {
                // for files with CR/LF, skip the CR and turn the LF into a CR
                // for files with LF, turn the LF into a CR

                if ( ( 13 == data ) && ( !feof( stdin ) ) )
                {
                    if ( 0 == read( 0, &look_ahead, 1 ) ) // make gcc not complain by checking return code
                        look_ahead = 13;

                    if ( 10 == look_ahead )
                        data = 10;
                    else
                        look_ahead_available = true;
                }

                if ( s_convert_redirected_LF_to_CR && ( 10 == data ) )
                    data = 13;

                return data;
            }
            return EOF;
        } //redirected_getch()

#ifdef _WIN32
        // behave like getch() on linux -- extended characters have escape sequences

        int linux_getch()
        {
            if ( !isatty( fileno( stdin ) ) )
                return redirected_getch();

            size_t cReady = strlen( aReady );
            if ( 0 != cReady )
            {
                int result = aReady[ 0 ];
                memmove( & aReady[ 0 ], & aReady[ 1 ], cReady ); // may just be the null termination
                return result;
            }

            HANDLE hConsoleInput = GetStdHandle( STD_INPUT_HANDLE );

            do
            {
                DWORD available = 0;
                BOOL ok = GetNumberOfConsoleInputEvents( hConsoleInput, &available );
                if ( ok && ( 0 != available ) )
                {
                    INPUT_RECORD records[ 1 ];
                    DWORD numRead = 0;
                    ok = ReadConsoleInput( hConsoleInput, records, 1, &numRead );
                    if ( ok )
                    {
                        for ( DWORD x = 0; x < numRead; x++ )
                        {
                            char acSequence[ longestEscapeSequence ] = {0};
                            bool used = process_key_event( records[ x ], acSequence );
                            if ( !used )
                                continue;
                    
                            strcat( aReady, acSequence );
                            tracer.Trace( "    consumed sequence of length %zd, total cached len %zd\n", strlen( acSequence ), strlen( aReady ) );
                        }
                    }
                }

                if ( 0 != aReady[ 0 ] )
                    return linux_getch();
            } while( true );

            tracer.Trace( "  bug in linux_getch; returning nothing\n" );
            assert( false );
            return 0;
        } //linux_getch
#endif // _WIN32

        static int portable_getch()
        {
            if ( !isatty( fileno( stdin ) ) )
                return redirected_getch();

            #ifdef _WIN32
                return _getch();
            #else
                int r;
                unsigned char c;

                do
                {
                    if ( ( r = read( 0, &c, sizeof( c ) ) ) < 0 )
                        return r;
                    if ( 0 != r )  // Linux platforms I tested wait for a char to be available. MacOS returns 0 immediately.
                        break;
                    //tracer.Trace( "  sleeping in portable_getch()\n" );
                    sleep_ms( 1 );
                } while( true );

                return c;
            #endif
        } //portable_getch

        static uint64_t ns_to_ms( uint64_t ns )
        {
            const uint64_t ms_per_ns = 1000000;
            return ( ns + ( ms_per_ns / 2 ) ) / ms_per_ns;
        } //ns_to_ms
    
        bool throttled_kbhit()
        {
            // _kbhit() does device I/O in Windows, which sleeps for a tiny amount waiting for a reply, so 
            // compute-bound mbasic.com apps run 10x slower than they should because mbasic polls for keyboard input.
            // Workaround: only call _kbhit() if 50 milliseconds has gone by since the last call.

// newlib for embedded only has second-level granularity for high_resolution_clock, so use a different codepath for that
// also, Open Watcom i386 doesn't support high_resolution_clock
#if defined( __mc68000__ ) || defined( WATCOMLINUX )
            static struct timespec last_call;
            static int static_result = clock_gettime( CLOCK_REALTIME, &last_call );
            struct timespec tNow;
            int result = clock_gettime( CLOCK_REALTIME, &tNow );
            uint64_t before = (uint64_t) last_call.tv_sec * 1000ull + ns_to_ms( last_call.tv_nsec );
            uint64_t after = (uint64_t) tNow.tv_sec * 1000ull + ns_to_ms( tNow.tv_nsec );
            uint32_t difference = after - before;
#else
            static high_resolution_clock::time_point last_call = high_resolution_clock::now();
            high_resolution_clock::time_point tNow = high_resolution_clock::now();
            long long difference = duration_cast<std::chrono::milliseconds>( tNow - last_call ).count();
#endif

            if ( difference > 50 )
            {
                last_call = tNow;
                return portable_kbhit();
            }

            return false;
        } //throttled_kbhit

        static char * portable_gets_s( char * buf, size_t bufsize )
        {
            size_t len = 0;
            do
            {
                char ch = (char) portable_getch();
                if ( '\n' == ch || '\r' == ch )
                {
                    printf( "\n" );
                    fflush( stdout ); // fflush is required on linux or it'll be buffered not seen until the app ends.
                    break;
                }
    
                if ( len >= ( bufsize - 1 ) )                
                    break;
    
                if ( 0x7f == ch || 8 == ch ) // backspace (it's not 8 for some reason)
                {
                    if ( len > 0 )
                    {
                        printf( "\x8 \x8" );
                        fflush( stdout );
                        len--;
                    }
                }
                else
                {
                    printf( "%c", ch );
                    fflush( stdout );
                    buf[ len++ ] = ch;
                }
            } while( true );
    
            buf[ len ] = 0;
            return buf;
        } //portable_gets_s
}; //ConsoleConfiguration

#endif // WATCOMDOS
