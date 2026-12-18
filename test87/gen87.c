// gen87: runs x87 instructions on the host's x87 to produce expected results for test87.
//
// Build for x86-64 (on Apple Silicon this runs under Rosetta 2):
//   clang -O1 -arch x86_64 gen87.c -o gen87        (macOS)
//   gcc -O1 gen87.c -o gen87                       (x86-64 Linux)
//
// stdin, one test per line:   <host instruction hex> <fsave image hex (108 bytes)> <memory hex (16 bytes)>
// stdout, one line per test:  <fsave image hex (108 bytes)> <memory hex (16 bytes)>   or   fault
//
// The fsave image is the 32-bit protected-mode FNSAVE layout. Memory operands use [rbx], which
// points at the 16 memory bytes. All exceptions must be masked in the control word.
// generate.py drives this; it isn't meant to be run by hand.

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <setjmp.h>
#include <sys/mman.h>

static sigjmp_buf env;
static void on_fault( int sig ) { siglongjmp( env, sig ); }

static int unhex( const char * p, uint8_t * out, size_t n )
{
    for ( size_t i = 0; i < n; i++ )
    {
        unsigned v;
        if ( 1 != sscanf( p + 2 * i, "%2x", &v ) )
            return 0;
        out[ i ] = (uint8_t) v;
    }
    return 1;
}

static void hex( const uint8_t * p, size_t n )
{
    for ( size_t i = 0; i < n; i++ )
        printf( "%02x", p[ i ] );
}

int main()
{
    uint8_t * code = mmap( 0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON
#ifdef MAP_JIT
                           | MAP_JIT
#endif
                           , -1, 0 );
    if ( MAP_FAILED == code )
    {
        perror( "mmap" );
        return 1;
    }

    signal( SIGFPE, on_fault );
    signal( SIGILL, on_fault );
    signal( SIGSEGV, on_fault );
    signal( SIGBUS, on_fault );

    static char line[ 4096 ];
    static char ins[ 64 ], img[ 512 ], memhex[ 64 ];
    uint8_t in[ 108 ], out[ 108 ], mem[ 16 ];

    while ( fgets( line, sizeof line, stdin ) )
    {
        if ( 3 != sscanf( line, "%63s %511s %63s", ins, img, memhex ) )
            continue;

        size_t ilen = strlen( ins ) / 2;
        uint8_t ib[ 16 ];
        if ( ilen > sizeof ib || !unhex( ins, ib, ilen ) || !unhex( img, in, 108 ) || !unhex( memhex, mem, 16 ) )
        {
            printf( "bad\n" );
            continue;
        }

        // push rbx; mov rbx, rsi; frstor [rdi]; <instruction>; fnsave [rdx]; fwait; pop rbx; ret
        size_t n = 0;
        static const uint8_t prolog[] = { 0x53, 0x48, 0x89, 0xf3, 0xdd, 0x27 };
        static const uint8_t epilog[] = { 0xdd, 0x32, 0x9b, 0x5b, 0xc3 };
        memcpy( code + n, prolog, sizeof prolog ); n += sizeof prolog;
        memcpy( code + n, ib, ilen ); n += ilen;
        memcpy( code + n, epilog, sizeof epilog ); n += sizeof epilog;

        memset( out, 0, sizeof out );
        if ( 0 == sigsetjmp( env, 1 ) )
        {
            ( (void (*)( void *, void *, void * )) code )( in, mem, out );
            hex( out, 108 );
            printf( " " );
            hex( mem, 16 );
            printf( "\n" );
        }
        else
        {
            __asm__ volatile( "fninit" );
            printf( "fault\n" );
        }
    }
    return 0;
}
