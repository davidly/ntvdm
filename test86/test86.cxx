#include <stdio.h>
#include <assert.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>
#include <string.h>
#include <vector>

#include <djltrace.hxx>
#include <djl8086d.hxx>
#include <djl_os.hxx>
#include <i8086.hxx>

#ifndef _MSC_VER
#define _strtoui64 strtoull
#endif

CDJLTrace tracer;
bool g_haltExecution = false;
bool g_hardExitHit = false; // set by i8086_hard_exit() so run_test() can stop immediately

uint8_t i8086_invoke_in_byte( uint16_t port ) { return 0xff; }
uint16_t i8086_invoke_in_word( uint16_t port ) { return 0xffff; }
void i8086_invoke_out_byte( uint16_t port, uint8_t val ) {}
void i8086_invoke_out_word( uint16_t port, uint16_t val ) {}
void i8086_invoke_halt() { g_haltExecution = true; }
void i8086_invoke_syscall( uint8_t interrupt_num ) {}

// registers in the order the binary format stores them; see convert_singlesteptests.py

enum { R_AX, R_BX, R_CX, R_DX, R_CS, R_SS, R_DS, R_ES, R_SP, R_BP, R_SI, R_DI, R_IP, R_FLAGS, R_COUNT };
const char * const regnames[ R_COUNT ] = { "ax", "bx", "cx", "dx", "cs", "ss", "ds", "es", "sp", "bp", "si", "di", "ip", "flags" };

struct RamByte
{
    uint32_t address;
    uint8_t value;
};

struct TestCase
{
    uint16_t initial[ R_COUNT ];
    uint16_t final[ R_COUNT ];
    std::vector<uint8_t> code;       // the instruction, including prefixes
    std::vector<RamByte> initialRam;
    std::vector<RamByte> finalRam;
    int steps;                       // how many instructions to run
};

TestCase test;
char acname[ 100 ] = {0}; // these two are empty for binary files, which don't have them
char achash[ 100 ] = {0};
const char * pfilename = 0;
uint64_t tests_run = 0;
uint64_t tests_failed = 0;

uint16_t flagmask[ 256 ] =
{
    0, 0, 0, 0, 0, 0, 0, 0,     0xffef, 0xffef, 0xffef, 0xffef, 0xffef, 0xffef, 0, 0, // 0
    0, 0, 0, 0, 0, 0, 0, 0,     0, 0, 0, 0, 0, 0, 0, 0, // 10
    0xffef, 0xffef, 0xffef, 0xffef, 0xffef, 0xffef, 0, 0xf7ff,     0, 0, 0, 0, 0, 0, 0, 0xf7ff, // 20
    0xffef, 0xffef, 0xffef, 0xffef, 0xffef, 0xffef, 0, 0xf73b,     0, 0, 0, 0, 0, 0, 0, 0xf73b, // 30
    0, 0, 0, 0, 0, 0, 0, 0,     0, 0, 0, 0, 0, 0, 0, 0, // 40
    0, 0, 0, 0, 0, 0, 0, 0,     0, 0, 0, 0, 0, 0, 0, 0, // 50
    0, 0, 0, 0, 0, 0, 0, 0,     0, 0, 0, 0, 0, 0, 0, 0, // 60
    0, 0, 0, 0, 0, 0, 0, 0,     0, 0, 0, 0, 0, 0, 0, 0, // 70
    0, 0, 0, 0, 0xffef, 0xffef, 0, 0,     0, 0, 0, 0, 0, 0, 0, 0, // 80
    0, 0, 0, 0, 0, 0, 0, 0,     0, 0, 0, 0, 0, 0, 0, 0, // 90
    0, 0, 0, 0, 0, 0, 0, 0,     0xffef, 0xffef, 0, 0, 0, 0, 0, 0, // a0
    0, 0, 0, 0, 0, 0, 0, 0,     0, 0, 0, 0, 0, 0, 0, 0, // b0
    0, 0, 0, 0, 0, 0, 0, 0,     0, 0, 0, 0, 0, 0, 0, 0, // c0
    0, 0, 0, 0, 0xf7ee, 0xf7ee, 0, 0,     0, 0, 0, 0, 0, 0, 0, 0, // d0
    0, 0, 0, 0, 0, 0, 0, 0,     0, 0, 0, 0, 0, 0, 0, 0, // e0
    0, 0, 0, 0, 0, 0, 0, 0,     0, 0, 0, 0, 0, 0, 0, 0, // f0
};

// Describes the current test in failure messages: its name and hash, or the disassembled instruction.

const char * test_description()
{
    static char acdesc[ 300 ];
    if ( acname[ 0 ] )
    {
        snprintf( acdesc, sizeof( acdesc ), "%s hash %s", acname, achash );
        return acdesc;
    }

    size_t len = 0;
    acdesc[ 0 ] = 0;
    static CDisassemble8086 disassembler;
    for ( size_t i = 0; i < test.code.size() && len < sizeof( acdesc ); )
    {
        uint8_t code[ 16 ] = {0};
        for ( size_t c = 0; c < sizeof( code ) && i + c < test.code.size(); c++ )
            code[ c ] = test.code[ i + c ];
        disassembler.ClearLastIP();
        const char * text = disassembler.Disassemble( code );
        len += snprintf( acdesc + len, sizeof( acdesc ) - len, "%s%s", i ? "; " : "", text );
        i += disassembler.BytesConsumed() ? disassembler.BytesConsumed() : 1;
    }
    for ( size_t i = 0; i < test.code.size() && len < sizeof( acdesc ); i++ )
        len += snprintf( acdesc + len, sizeof( acdesc ) - len, "%s%02x", i ? " " : " [", test.code[ i ] );
    if ( len < sizeof( acdesc ) )
        snprintf( acdesc + len, sizeof( acdesc ) - len, "]" );
    return acdesc;
} //test_description

void i8086_hard_exit( const char * pcerror )
{
    printf( "hard exit on test number %llu: %s, file %s\n  ", (unsigned long long) tests_run + 1, test_description(), pfilename );
    cpu.reset_disassembler();
    tracer.Trace( "%s", pcerror );
    printf( "%s", pcerror );
    tracer.Trace( "  %s\n", build_string() );

    // don't process-exit -- there are hundreds of thousands of tests to get through and one hard
    // exit shouldn't stop the rest. Instead, flag it so run_test() stops this test immediately
    // and counts it as a real failure.
    g_hardExitHit = true;
    tests_failed++;
} //i8086_hard_exit

void fail_test( const char * format, ... )
{
    printf( "failed running test # %llu %s in file %s\n  ", (unsigned long long) 1 + tests_run, test_description(), pfilename );
    va_list args;
    va_start( args, format );
    vprintf( format, args );
    va_end( args );

    tracer.Trace( "failed running test # %llu %s in file %s\n  ", (unsigned long long) 1 + tests_run, test_description(), pfilename );
    va_start( args, format );
    tracer.TraceVA( format, args );
    tracer.Trace( "failure state:\n" );
    va_end( args );

    cpu.reset_disassembler();
    cpu.trace_state();

    tests_failed++;
//    exit( 1 );
} //fail_test

void fail( const char * format, ... )
{
    va_list args;
    va_start( args, format );
    vprintf( format, args );

    tracer.Trace( "app failure state:\n" );
    cpu.reset_disassembler();
    cpu.trace_state();
    exit( 1 );
}

uint8_t atou8( const char * p )
{
    return (uint8_t) _strtoui64( p, 0, 10 );
}

uint16_t atou16( const char * p )
{
    return (uint16_t) _strtoui64( p, 0, 10 );
}

uint32_t atou32( const char * p )
{
    return (uint32_t) _strtoui64( p, 0, 10 );
}

// The test JSON isn't parsed with a real JSON parser -- it's scanned with strstr/strchr assuming the
// exact byte layout the SingleStepTests generator always emits (e.g. `"ax": 1234`). That's fine as long
// as every lookup is validated: an unvalidated strstr/strchr silently returns null on a malformed or
// differently-formatted file, and offsetting a null pointer to feed atou16/atou32 is undefined behavior
// that can easily just produce a wrong-but-plausible-looking number instead of a crash. These wrappers
// make every lookup fail loudly instead.

char * find_field( char * scope, const char * name )
{
    char * p = strstr( scope, name );
    if ( !p )
        fail( "malformed test json: can't find field '%s' near test %llu %s in %s\n", name, tests_run + 1, acname, pfilename );
    return p;
} //find_field

char * find_char( char * scope, char c )
{
    char * p = strchr( scope, c );
    if ( !p )
        fail( "malformed test json: can't find character '%c' near test %llu %s in %s\n", c, tests_run + 1, acname, pfilename );
    return p;
} //find_char

uint16_t find_u16( char * scope, const char * name, int skip )
{
    return atou16( find_field( scope, name ) + skip );
} //find_u16

static const char * render_flags( uint16_t flags, char * acflags )
{
    size_t next = 0;
    acflags[ next++ ] = ( flags & ( 1 << 11 ) ) ? 'O' : 'o';
    acflags[ next++ ] = ( flags & ( 1 << 10 ) ) ? 'D' : 'd';
    acflags[ next++ ] = ( flags & ( 1 << 9 ) )  ? 'I' : 'i';
    acflags[ next++ ] = ( flags & ( 1 << 8 ) )  ? 'T' : 't';
    acflags[ next++ ] = ( flags & ( 1 << 7 ) )  ? 'S' : 's';
    acflags[ next++ ] = ( flags & ( 1 << 6 ) )  ? 'Z' : 'z';
    acflags[ next++ ] = ( flags & ( 1 << 4 ) )  ? 'A' : 'a';
    acflags[ next++ ] = ( flags & ( 1 << 2 ) )  ? 'P' : 'p';
    acflags[ next++ ] = ( flags & ( 1 << 0 ) )  ? 'C' : 'c';
    acflags[ next ] = 0;
    return acflags;
} //render_flags

// The corpus records an ip for some IDIV tests that isn't where the instruction left it:
//   - with a REP/REPNE prefix and no divide error, the ip of the IDIV itself rather than the next instruction
//   - for byte IDIV with a divide error and no REP/REPNE prefix, the handler's address plus the IDIV's length
// This holds for every F6.7 and F7.7 test. IDIV can't really finish at either address, so return the real
// one, which lets the caller compare ip exactly. vector_ip and vector_cs are interrupt 0's handler.

uint16_t correct_idiv_ip( uint16_t recorded_ip, uint16_t recorded_cs, uint16_t start_ip, uint16_t length,
                          bool byte_idiv, bool rep, uint16_t vector_ip, uint16_t vector_cs )
{
    uint16_t next_ip = start_ip + length;
    if ( rep && recorded_ip == start_ip )
        return next_ip;

    if ( byte_idiv && !rep && recorded_ip != next_ip && recorded_cs == vector_cs &&
         recorded_ip == (uint16_t) ( vector_ip + length ) )
        return vector_ip;

    return recorded_ip;
} //correct_idiv_ip

void parse_json_ram( char * pram, char * pend, std::vector<RamByte> & ram )
{
    ram.clear();
    pram = find_char( pram, '[' );
    pram = find_char( 1 + pram, '[' );
    while ( pram < pend )
    {
        RamByte b;
        b.address = atou32( pram + 1 );
        b.value = atou8( 1 + find_char( pram, ' ' ) );
        if ( b.address >= 0x100000 )
            fail( "address %u is beyond 1MB near test %llu %s in %s\n", b.address, (unsigned long long) tests_run + 1, acname, pfilename );
        ram.push_back( b );
        pram = find_char( 1 + pram, '[' );
    }
} //parse_json_ram

void parse_json_test( char * p )
{
    char * pinitial = find_field( p, "\"initial\"" );
    char * pfinal = find_field( pinitial, "\"final\"" );
    char * pinitialregs = find_field( pinitial, "regs" );
    char * pfinalregs = find_field( pfinal, "regs" );
    for ( int r = 0; r < R_COUNT; r++ )
    {
        int skip = 3 + (int) strlen( regnames[ r ] );
        test.initial[ r ] = find_u16( pinitialregs, regnames[ r ], skip );
        test.final[ r ] = find_u16( pfinalregs, regnames[ r ], skip );
    }

    char * pram = find_field( pinitial, "ram" );
    parse_json_ram( pram, find_field( pram, "queue" ), test.initialRam );
    pram = find_field( pfinal, "ram" );
    parse_json_ram( pram, find_field( pram, "queue" ), test.finalRam );

    test.code.clear();
    char * pcode = find_char( find_field( p, "\"bytes\"" ), '[' );
    char * pcodeend = find_char( pcode, ']' );
    while ( pcode && pcode < pcodeend )
    {
        test.code.push_back( atou8( pcode + 1 ) );
        pcode = strchr( pcode + 1, ',' );
    }

    // only some tests in edge_cases have "steps"
    test.steps = 1;
    char saved = *pinitial;
    *pinitial = 0; // "steps" comes before "initial"; don't search the rest of the file for it
    char * psteps = strstr( p, "\"steps\": " );
    if ( psteps )
        test.steps = atou16( psteps + 9 );
    *pinitial = saved;
} //parse_json_test

// Reads the binary format that convert_singlesteptests.py writes and documents. It's read a byte at a
// time, so it doesn't depend on the host's byte order or alignment.

class BinaryReader
{
    private:
        const uint8_t * p;
        const uint8_t * pend;

    public:
        BinaryReader( const uint8_t * start, size_t len ) : p( start ), pend( start + len ) {}

        bool at_end() { return p == pend; }

        uint8_t u8()
        {
            if ( p == pend )
                fail( "test file %s ends in the middle of test %llu\n", pfilename, (unsigned long long) tests_run + 1 );
            return *p++;
        }

        uint16_t u16()
        {
            uint16_t lo = u8();
            return (uint16_t) ( lo | ( u8() << 8 ) );
        }

        uint32_t u24()
        {
            uint32_t lo = u16();
            return lo | ( (uint32_t) u8() << 16 );
        }

        void runs( std::vector<RamByte> & ram ) // appends
        {
            uint16_t count = u16();
            for ( uint16_t r = 0; r < count; r++ )
            {
                uint32_t address = u24();
                uint8_t len = u8();
                if ( address + len > 0x100000 )
                    fail( "address %u is beyond 1MB in test %llu in %s\n", address, (unsigned long long) tests_run + 1, pfilename );
                for ( uint8_t i = 0; i < len; i++ )
                {
                    RamByte b;
                    b.address = address + i;
                    b.value = u8();
                    ram.push_back( b );
                }
            }
        }
};

void parse_binary_test( BinaryReader & reader )
{
    for ( int r = 0; r < R_COUNT; r++ )
        test.initial[ r ] = reader.u16();

    uint8_t lengths = reader.u8();
    int codelen = lengths & 0x1f;
    int noplen = lengths >> 5;
    test.code.clear();
    test.initialRam.clear();
    for ( int i = 0; i < codelen + noplen; i++ )
    {
        RamByte b;
        b.address = ( ( (uint32_t) test.initial[ R_CS ] << 4 ) + (uint16_t) ( test.initial[ R_IP ] + i ) ) & 0xfffff;
        b.value = 0x90;
        if ( i < codelen )
        {
            b.value = reader.u8();
            test.code.push_back( b.value );
        }
        test.initialRam.push_back( b );
    }
    reader.runs( test.initialRam );

    uint16_t changed = reader.u16();
    for ( int r = 0; r < R_COUNT; r++ )
        test.final[ r ] = ( changed & ( 1 << r ) ) ? reader.u16() : test.initial[ r ];

    // the final ram is every initial address, with its new value if that changed, and then the changes
    // themselves because tests can write to addresses that aren't in the initial ram
    static std::vector<RamByte> changes;
    static std::vector<uint8_t> value( 0x100000 );
    changes.clear();
    reader.runs( changes );
    for ( size_t i = 0; i < test.initialRam.size(); i++ )
        value[ test.initialRam[ i ].address ] = test.initialRam[ i ].value;
    for ( size_t i = 0; i < changes.size(); i++ )
        value[ changes[ i ].address ] = changes[ i ].value;
    test.finalRam = test.initialRam;
    for ( size_t i = 0; i < test.finalRam.size(); i++ )
        test.finalRam[ i ].value = value[ test.finalRam[ i ].address ];
    test.finalRam.insert( test.finalRam.end(), changes.begin(), changes.end() );

    test.steps = 1;
} //parse_binary_test

void run_test()
{
    cpu.reset();
    g_hardExitHit = false;

    // find the basename: last of '\', '/', or ':' (Windows path, Unix path, or drive letter)
    const char * popc = strrchr( pfilename, '\\' );
    const char * pslash = strrchr( pfilename, '/' );
    if ( pslash && ( !popc || pslash > popc ) )
        popc = pslash;
    if ( 0 == popc )
        popc = strrchr( pfilename, ':' );
    if ( 0 == popc )
        popc = pfilename;
    else
        popc++;

    if ( !isxdigit( (unsigned char) *popc ) )
        fail( "test filename '%s' doesn't start with a hex opcode byte after stripping any path\n", pfilename );

    uint8_t opc = (uint8_t) _strtoui64( popc, 0, 16 );
    uint8_t _reg = 0;

    cpu.set_ax( test.initial[ R_AX ] );
    cpu.set_bx( test.initial[ R_BX ] );
    cpu.set_cx( test.initial[ R_CX ] );
    cpu.set_dx( test.initial[ R_DX ] );
    cpu.set_cs( test.initial[ R_CS ] );
    cpu.set_ss( test.initial[ R_SS ] );
    cpu.set_ds( test.initial[ R_DS ] );
    cpu.set_es( test.initial[ R_ES ] );
    cpu.set_sp( test.initial[ R_SP ] );
    cpu.set_bp( test.initial[ R_BP ] );
    cpu.set_si( test.initial[ R_SI ] );
    cpu.set_di( test.initial[ R_DI ] );
    cpu.set_ip( test.initial[ R_IP ] );
    cpu.set_flags( test.initial[ R_FLAGS ] );

    for ( size_t i = 0; i < test.initialRam.size(); i++ )
        memory[ test.initialRam[ i ].address ] = test.initialRam[ i ].value;

    // real 8086 instructions are at most a handful of bytes (prefixes + opcode + modrm + displacement +
    // immediate); 32 is a generous upper bound. bail loudly rather than scanning off into the weeds forever
    // if the target opcode byte is never found (a malformed/mismatched test file, or a prefix/immediate
    // byte earlier in the stream coincidentally matching the target opcode value).
    const int max_opcode_scan = 32;
    int offset = 0;
    bool found_opc = false;
    bool rep = false;
    for ( ; offset < max_opcode_scan; offset++ )
    {
        uint8_t first_opc = cpu.mbyte( cpu.get_cs(), cpu.get_ip() + offset );
        if ( first_opc == opc )
        {
            uint8_t _b1 = cpu.mbyte( cpu.get_cs(), cpu.get_ip() + offset + 1 );
            _reg = ( ( _b1 >> 3 ) & 7 );
            found_opc = true;
            break;
        }
        if ( 0xf2 == first_opc || 0xf3 == first_opc )
            rep = true;
    }
    if ( !found_opc )
        fail( "couldn't find opcode %02x within %d bytes of cs:ip in test %s\n", opc, max_opcode_scan, test_description() );

    uint16_t finalIP = test.final[ R_IP ];
    if ( ( 0xf6 == opc || 0xf7 == opc ) && 7 == _reg )
        finalIP = correct_idiv_ip( finalIP, test.final[ R_CS ], test.initial[ R_IP ], (uint16_t) test.code.size(),
                                   0xf6 == opc, rep, cpu.mword( 0, 0 ), cpu.mword( 0, 2 ) );

    // Run exactly one instruction (including any prefixes and repeats), so that stopping in the wrong place
    // is a failure. A few tests in edge_cases ask for more.

    for ( int i = 0; i < test.steps && !g_hardExitHit; i++ ) // a hard exit was already counted as a failure
        cpu.emulate( 1 );

    uint16_t expected;
    expected = test.final[ R_AX ];
    if ( cpu.get_ax() != expected )
        fail_test( "ax doesn't match, %u = %04x found, %u = %04x expected\n", cpu.get_ax(), cpu.get_ax(), expected, expected );
    expected = test.final[ R_BX ];
    if ( cpu.get_bx() != expected )
        fail_test( "bx doesn't match, %u = %04x found, %u = %04x expected\n", cpu.get_bx(), cpu.get_bx(), expected, expected );
    expected = test.final[ R_CX ];
    if ( cpu.get_cx() != expected )
        fail_test( "cx doesn't match, %u = %04x found, %u = %04x expected\n", cpu.get_cx(), cpu.get_cx(), expected, expected );
    expected = test.final[ R_DX ];
    if ( cpu.get_dx() != expected )
        fail_test( "dx doesn't match, %u = %04x found, %u = %04x expected\n", cpu.get_dx(), cpu.get_dx(), expected, expected );
    expected = test.final[ R_CS ];
    if ( cpu.get_cs() != expected )
        fail_test( "cs doesn't match, %u = %04x found, %u = %04x expected\n", cpu.get_cs(), cpu.get_cs(), expected, expected );
    expected = test.final[ R_SS ];
    if ( cpu.get_ss() != expected )
        fail_test( "ss doesn't match, %u = %04x found, %u = %04x expected\n", cpu.get_ss(), cpu.get_ss(), expected, expected );
    expected = test.final[ R_DS ];
    if ( cpu.get_ds() != expected )
        fail_test( "ds doesn't match, %u = %04x found, %u = %04x expected\n", cpu.get_ds(), cpu.get_ds(), expected, expected );
    expected = test.final[ R_ES ];
    if ( cpu.get_es() != expected )
        fail_test( "es doesn't match, %u = %04x found, %u = %04x expected\n", cpu.get_es(), cpu.get_es(), expected, expected );
    expected = test.final[ R_SP ];
    if ( cpu.get_sp() != expected )
        fail_test( "sp doesn't match, %u = %04x found, %u = %04x expected\n", cpu.get_sp(), cpu.get_sp(), expected, expected );
    expected = test.final[ R_BP ];
    if ( cpu.get_bp() != expected )
        fail_test( "bp doesn't match, %u = %04x found, %u = %04x expected\n", cpu.get_bp(), cpu.get_bp(), expected, expected );
    expected = test.final[ R_SI ];
    if ( cpu.get_si() != expected )
        fail_test( "si doesn't match, %u = %04x found, %u = %04x expected\n", cpu.get_si(), cpu.get_si(), expected, expected );
    expected = test.final[ R_DI ];
    if ( cpu.get_di() != expected )
        fail_test( "di doesn't match, %u = %04x found, %u = %04x expected\n", cpu.get_di(), cpu.get_di(), expected, expected );
    if ( cpu.get_ip() != finalIP )
        fail_test( "ip doesn't match, %u = %04x found, %u = %04x expected\n", cpu.get_ip(), cpu.get_ip(), finalIP, finalIP );

    uint16_t flags_found = cpu.get_flags();
    uint16_t flags_expected = test.final[ R_FLAGS ];
    uint16_t originalFlags = test.initial[ R_FLAGS ];
    bool flags_match = ( flags_found == flags_expected );

    uint16_t fmask = flagmask[ opc ];

    if ( 0xd0 == opc || 0xd1 == opc )
    {
        if ( _reg >= 4 && _reg <= 7 )
            fmask = 0xffef;
    }
    else if ( opc >= 0x80 && opc <= 0x83 )
    {
        if ( 1 == _reg || 4 == _reg || 6 == _reg ) // or, and, xor leave the auxiliary carry flag undefined
            fmask = 0xffef;
    }
    else if ( 0xd2 == opc || 0xd3 == opc )
    {
        if ( _reg >= 0 && _reg <= 3 )
            fmask = 0xf7ff;
        else if ( _reg >= 4 && _reg <= 7 )
            fmask = 0xf7ee;
    }
    else if ( 0xf6 == opc || 0xf7 == opc )
    {
        if ( 0 == _reg || 1 == _reg )
            fmask = 0xffef;
        else if ( 4 == _reg || 5 == _reg )
            fmask = 0xff2b;
        else if ( 6 == _reg || 7 == _reg )
            fmask = 0xf72a;
    }

    if ( 0 != fmask )
        flags_match = ( ( flags_found & fmask ) == ( flags_expected & fmask ) );

    // MUL/IMUL/DIV/IDIV's officially-undefined flags are already excluded above via fmask (opcodes
    // f6/f7, reg 4-7); that per-flag masking is the correct, precise way to skip only what's actually
    // undefined, so unlike before, nothing here blanket-skips the whole flags comparison by name.
    char foundFlags[ 13 ], expectedFlags[ 13 ], acOriginalFlags[ 13 ];
    if ( !flags_match )
        fail_test( "flags doesn't match for opc %02x, %u = %04x = %s found, %u = %04x = %s expected, %u = %04x = %s original\n",
                   opc,
                   cpu.get_flags(), cpu.get_flags(), render_flags( cpu.get_flags(), foundFlags ),
                   flags_expected, flags_expected, render_flags( flags_expected, expectedFlags ),
                   originalFlags, originalFlags, render_flags( originalFlags, acOriginalFlags ) );

    for ( size_t i = 0; i < test.finalRam.size(); i++ )
    {
        uint32_t address = test.finalRam[ i ].address;
        uint32_t val = test.finalRam[ i ].value;
        uint32_t stack = ( cpu.get_ss() << 4 ) + cpu.get_sp();
        if ( stack > ( 1024 * 1024 ) )
            stack -= ( 1024 * 1024 );

        // did we take an interrupt and are now looking at the flags on the stack? ignore.

        bool isFlagsOnStack = ( ( 0 == cpu.get_cs() ) && ( ( stack == ( address - 4 ) ) || ( stack == ( address - 5 ) ) ) );
        if ( !isFlagsOnStack )
        {
            uint32_t diff = stack - address;
            isFlagsOnStack = ( diff == 65531 || diff == 65532 );
        }

        if ( !isFlagsOnStack && memory[ address ] != val )
            fail_test( "stack %u, memory at address %u (%u = %02x) doesn't match expected val %u = %02x\n", stack, address, memory[ address ], memory[ address ], val, val );
    }
} //run_test

void run_tests( const char * path )
{
    pfilename = path;
    CFile file( fopen( path, "rb" ) );
    if ( 0 == file.get() )
        fail( "can't open input file %s\n", path );

    long len = portable_filelen( file.get() );
    vector<char> data( len + 1 );
    if ( 0 != len && 1 != fread( data.data(), len, 1, file.get() ) )
        fail( "can't read input file %s\n", path );

    if ( len >= 8 && !memcmp( data.data(), "T86\x01", 4 ) )
    {
        BinaryReader reader( (const uint8_t *) data.data() + 4, len - 4 );
        uint32_t count = reader.u16();
        count |= (uint32_t) reader.u16() << 16;
        for ( uint32_t i = 0; i < count; i++ )
        {
            parse_binary_test( reader );
            run_test();
            tests_run++;
        }
        if ( !reader.at_end() )
            fail( "test file %s has extra data after its %u tests\n", path, count );
        return;
    }

    char * p = data.data();

    do
    {
        p = strstr( p, "name" );
        if ( !p ) // not an error -- this is how the loop finds the end of the file
            break;

        p += 8;
        char * pnameend = find_char( p, '"' );
        size_t namelen = pnameend - p;
        if ( namelen >= _countof( acname ) )
            fail( "test name near test %llu is %zu bytes, longer than the %zu-byte acname buffer\n", tests_run + 1, namelen, _countof( acname ) );
        memcpy( acname, p, namelen );
        acname[ namelen ] = 0;

        char * phash = find_field( p, "test_hash" );
        phash += 13;
        memcpy( achash, phash, 64 );

        //printf( "running test %llu %s hash %s\n", tests_run + 1, acname, achash );

        parse_json_test( p );
        run_test();

        p = phash;
        tests_run++;
    } while( true );
} //run_tests

int main( int argc, char * argv[] )
{
    // Tracing is off by default: every parallel worker in runall.sh would otherwise
    // enable it and race to write the same hardcoded "test86.log", which is both wasted
    // I/O (nobody's reading it during a bulk run) and produces a corrupted/interleaved
    // log anyway. Pass -t for one-off single-file debugging.

    bool trace = false;
    const char * path = 0;
    for ( int i = 1; i < argc; i++ )
    {
        if ( !strcmp( argv[ i ], "-t" ) )
            trace = true;
        else if ( 0 == path )
            path = argv[ i ];
        else
            path = 0; // too many non-flag arguments; fall through to the usage error below
    }

    if ( 0 == path )
        fail( "usage: %s [-t] filename\n  filename is a .json or .t86 test file\n  -t   enable instruction tracing to test86.log (single-file runs only --\n       don't use this under runall.sh, every parallel worker would race to\n       write the same log)\n", argv[ 0 ] );

    if ( trace )
    {
        tracer.Enable( true, "test86.log", true );
        tracer.SetQuiet( true );
        cpu.trace_instructions( true );
    }

    run_tests( path );

    if ( 0 == tests_failed )
        printf( "test86 completed %llu tests in %s with great success\n", tests_run, path );
    else
        printf( "test86 completed %llu tests with %llu failures in %s\n", tests_run, tests_failed, path );

    return ( 0 == tests_failed ) ? 0 : 1; // so callers can trust the exit code instead of having to parse stdout
} //main
