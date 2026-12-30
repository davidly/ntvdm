// 8086 emulator
// Written by David Lee in late 2022.
// Useful: http://bitsavers.org/components/intel/8086/9800722-03_The_8086_Family_Users_Manual_Oct79.pdf
//         https://www.eeeguide.com/8086-instruction-format/
//         https://www.felixcloutier.com/x86
//         https://onlinedisassembler.com/odaweb/
//         https://www2.math.uni-wuppertal.de/~fpf/Uebungen/GdR-SS02/opcode_i.html
//         https://www.pcjs.org/documents/manuals/intel/8086/
//         https://www.righto.com/2023/02/8086-modrm-addressing.html
//         https://www.righto.com/2023/07/undocumented-8086-instructions.html
// Cycle counts are approximate -- within 25% of actual values. It doesn't account for misalignment,
// ignores some immediate vs. reg cases where the difference is 1 cycle, gets div/mult approximately,
// and doesn't handle many other cases. Also, various 8086 tech documents don't have consistent counts.
// I tested cycle counts against physical 80186 and 8088 machines. This is somewhere in between.
// Not implemented: "For the 8086, add four clocks for each 16-bit word transfer with an odd address. For the 8088, add four clocks for each 16-bit word transfer."
// String operations don't allow for interrupts until completion, unlike real hardware.

#include <djl_os.hxx>

#include <atomic>
#include <stdio.h>
#include <memory.h>
#include <assert.h>
#include <djltrace.hxx>
#include <djl8086d.hxx>

using namespace std;

#include "i8086.hxx"
#include "i8087.hxx"

uint8_t memory[ 0x10fff0 ];  // though only 0..fffff is addressable on the 8086

i8086 cpu;
static i8087 fpu;

void i8086::enable_8087() { fpu_ready = 0; fpu.init(); fpu.enabled = true; }
bool i8086::has_8087() const { return fpu.enabled; }
static CDisassemble8086 g_Disassembler;

#if defined( __mc68000__ ) || defined( sparc )
    // the 68000 compiler doesn't support atomic<uint32_t> so we use a relaxed implementation instead
    class RelaxedUint32
    {
        uint32_t v;
      public:
        RelaxedUint32( uint32_t initial ) : v( initial ) {}
        uint32_t fetch_or( uint32_t x, memory_order = memory_order_relaxed ) { uint32_t old = v; v |= x; return old; }
        uint32_t fetch_and( uint32_t x, memory_order = memory_order_relaxed ) { uint32_t old = v; v &= x; return old; }
        uint32_t load( memory_order = memory_order_relaxed ) const { return v; }
    };
    static RelaxedUint32 g_State( 0 );
#else
    static atomic<uint32_t> g_State( 0 );
#endif

const uint32_t stateTraceInstructions = 1;
const uint32_t stateEndEmulation = 2;
const uint32_t stateExitEmulateEarly = 4;
const uint32_t stateTrapSet = 8;
const uint32_t stateFpuInterrupt = 16;
const uint32_t state80186 = 32;

void i8086::enable_80186() { g_State.fetch_or( state80186, memory_order_relaxed ); }

void i8086::trace_instructions( bool t ) { if ( t ) g_State.fetch_or( stateTraceInstructions, memory_order_relaxed ); else g_State.fetch_and( ~stateTraceInstructions, memory_order_relaxed ); }
void i8086::end_emulation() { g_State.fetch_or( stateEndEmulation, memory_order_relaxed ); }
void i8086::exit_emulate_early() { g_State.fetch_or( stateExitEmulateEarly, memory_order_relaxed ); }
static void trap_set() { g_State.fetch_or( stateTrapSet, memory_order_relaxed ); }

bool i8086::external_interrupt( uint8_t interrupt_num )
{
    if ( fInterrupt && !fTrap )
    {
        op_interrupt( interrupt_num, 0 ); // 0 since it's not in the instruction stream
        return true;
    }

    return false;
} //external_interrupt

void i8086::unhandled_instruction()
{
    reset_disassembler();
    trace_state();
    char ac[ 100 ];
    snprintf( ac, sizeof( ac ), "unhandled 8086 instruction %02x %02x %02x, _mod %02x, _reg %02x, _rm %02x, isword %d, toreg %d, seg %02x\n",
              _b0, _b1, _pcode[ 2 ], get_mod(), get_reg(), get_rm(), isword(), toreg(), prefix_segment_override );
    i8086_hard_exit( ac );
} //unhandled_instruction

void i8086::reset_disassembler()
{
    g_Disassembler.ClearLastIP();
} //reset_disassembler.ClearLasetIP();

void i8086::trace_state()
{
    const uint8_t * pcode = flat_address8( cs, ip );
    const char * pdisassemble = g_Disassembler.Disassemble( pcode, 0 != ( g_State.load( memory_order_relaxed ) & state80186 ) );
    tracer.TraceQuiet( "ip %4x, opc %02x %02x %02x %02x %02x, ax %04x, bx %04x, cx %04x, dx %04x, di %04x, "
                       "si %04x, ds %04x, es %04x, cs %04x, ss %04x, bp %04x, sp %04x, %s, %s ; %u\n",
                       ip, pcode[0], pcode[1], pcode[2], pcode[3], pcode[4],
                       ax, bx, cx, dx, di, si, ds, es, cs, ss, bp, sp,
                       render_flags(), pdisassemble, g_Disassembler.BytesConsumed() );
} //trace_state

// Base 8086 cycle count per opcode from Intel's table 2-21 (iAPX 86,88 User's Manual, 1981), for even-addressed
// word operands. The code adds the rest: memory forms, effective address calculation (table 2-20), jumps and
// loops taken, shift counts, and repeated string operations. An 8088 would add 4 clocks per word transfer.
static const uint8_t i8086_cycles[ 256 ] =
{
    /*00*/     3,  3,  3,  3,  4,  4, 10,  8,    3,  3,  3,  3,  4,  4, 10,  8,
    /*10*/     3,  3,  3,  3,  4,  4, 10,  8,    3,  3,  3,  3,  4,  4, 10,  8,
    /*20*/     3,  3,  3,  3,  4,  4,  2,  4,    3,  3,  3,  3,  4,  4,  2,  4,
    /*30*/     3,  3,  3,  3,  4,  4,  2,  4,    3,  3,  3,  3,  4,  4,  2,  4,
    /*40*/     2,  2,  2,  2,  2,  2,  2,  2,    2,  2,  2,  2,  2,  2,  2,  2,
    /*50*/    11, 11, 11, 11, 11, 11, 11, 11,    8,  8,  8,  8,  8,  8,  8,  8,
    /*60*/     4,  4,  4,  4,  4,  4,  4,  4,    4,  4,  4,  4,  4,  4,  4,  4,
    /*70*/     4,  4,  4,  4,  4,  4,  4,  4,    4,  4,  4,  4,  4,  4,  4,  4,
    /*80*/     4,  4,  4,  4,  3,  3,  4,  4,    2,  2,  2,  2,  2,  2,  2,  8,
    /*90*/     3,  3,  3,  3,  3,  3,  3,  3,    2,  5, 28,  3, 10,  8,  4,  4,
    /*a0*/    10, 10, 10, 10, 18, 18, 22, 22,    4,  4, 11, 11, 12, 12, 15, 15,
    /*b0*/     4,  4,  4,  4,  4,  4,  4,  4,    4,  4,  4,  4,  4,  4,  4,  4,
    /*c0*/    12,  8, 12,  8, 16, 16, 10, 10,   17, 18, 17, 18, 52, 51,  4, 24,
    /*d0*/     2,  2,  8,  8, 83, 60,  2, 11,    2,  2,  2,  2,  2,  2,  2,  2,
    /*e0*/     5,  6,  5,  6, 10, 10, 10, 10,   19, 15, 15, 15,  8,  8,  8,  8,
    /*f0*/     2,  0,  9,  9,  2,  2,  0,  0,    2,  2,  2,  2,  2,  2,  3,  2,
};

#ifdef I8086_TRACK_CYCLES
void i8086::RemoveOpcodeCycles() { cycles -= i8086_cycles[ _b0 ]; }
#else
void i8086::RemoveOpcodeCycles() {}
#endif

void i8086::update_index8( uint16_t & index_register ) // si or di
{
    if ( fDirection )
        index_register--;
    else
        index_register++;
} //update_index8

void i8086::update_index16( uint16_t & index_register ) // si or di
{
    if ( fDirection )
        index_register -= 2;
    else
        index_register += 2;
} //update_index16

void i8086::update_rep_sidi8()
{
    update_index8( si );
    update_index8( di );
} //update_rep_sidi8

void i8086::update_rep_sidi16()
{
    update_index16( si );
    update_index16( di );
} //update_rep_sidi16

force_inlined uint8_t i8086::op_sub8( uint8_t lhs, uint8_t rhs, bool borrow )
{
    uint8_t com_rhs = ~rhs; // com == ones-compliment
    uint8_t borrow_int = borrow ? 0 : 1;
    uint16_t res16 = (uint16_t) lhs + (uint16_t) com_rhs + (uint16_t) borrow_int;
    uint8_t res8 = res16 & 0xff;
    fCarry = ( 0 == ( res16 & 0x100 ) );
    set_PSZ8( res8 );
    fOverflow = ( ! ( ( lhs ^ com_rhs ) & 0x80 ) ) && ( ( lhs ^ res8 ) & 0x80 );
    fAuxCarry = ( 0 != ( ( ( lhs & 0xf ) - ( rhs & 0xf ) - ( borrow ? 1 : 0 ) ) & ~0xf ) );
    return res8;
} //op_sub8

force_inlined uint16_t i8086::op_sub16( uint16_t lhs, uint16_t rhs, bool borrow )
{
    uint16_t com_rhs = ~rhs; // com == ones-compliment
    uint32_t res32 = (uint32_t) lhs + (uint32_t) com_rhs + (uint32_t) ( borrow ? 0 : 1 );
    uint16_t res16 = res32 & 0xffff;
    fCarry = ( 0 == ( res32 & 0x10000 ) );
    set_PSZ16( res16 );
    fOverflow = ( ! ( ( lhs ^ com_rhs ) & 0x8000 ) ) && ( ( lhs ^ res16 ) & 0x8000 );
    fAuxCarry = ( 0 != ( ( ( lhs & 0xf ) - ( rhs & 0xf ) - ( borrow ? 1 : 0 ) ) & ~0xf ) );
    return res16;
} //op_sub16

force_inlined uint8_t i8086::op_add8( uint8_t lhs, uint8_t rhs, bool carry )
{
    uint16_t carry_int = carry ? 1 : 0;
    uint16_t res16 = (uint16_t) lhs + (uint16_t) rhs + carry_int;
    uint8_t res8 = res16 & 0xff;
    fCarry = ( 0 != ( res16 & 0x100 ) );
    set_PSZ8( res8 );
    fOverflow = ( ! ( ( lhs ^ rhs ) & 0x80 ) ) && ( ( lhs ^ res8 ) & 0x80 );
    fAuxCarry = ( 0 != ( ( ( 0xf & lhs ) + ( 0xf & rhs ) + carry_int ) & 0x10 ) );
    return res8;
} //op_add8

force_inlined uint16_t i8086::op_add16( uint16_t lhs, uint16_t rhs, bool carry )
{
    uint32_t carry_int = carry ? 1 : 0;
    uint32_t res32 = (uint32_t) lhs + (uint32_t) rhs + carry_int;
    uint16_t res16 = res32 & 0xffff;
    fCarry = ( 0 != ( res32 & 0x10000 ) );
    set_PSZ16( res16 );
    fOverflow = ( ! ( ( lhs ^ rhs ) & 0x8000 ) ) && ( ( lhs ^ res16 ) & 0x8000 );
    fAuxCarry = ( 0 != ( ( ( 0xf & lhs ) + ( 0xf & rhs ) + carry_int ) & 0x10 ) );
    return res16;
} //op_add16

uint8_t i8086::op_and8( uint8_t lhs, uint8_t rhs )
{
    lhs &= rhs;
    set_PSZ8( lhs );
    reset_carry_overflow();
    return lhs;
} //op_and8

uint16_t i8086::op_and16( uint16_t lhs, uint16_t rhs )
{
    lhs &= rhs;
    set_PSZ16( lhs );
    reset_carry_overflow();
    return lhs;
} //op_and16

uint8_t i8086::op_or8( uint8_t lhs, uint8_t rhs )
{
    lhs |= rhs;
    set_PSZ8( lhs );
    reset_carry_overflow();
    return lhs;
} //op_or8

uint16_t i8086::op_or16( uint16_t lhs, uint16_t rhs )
{
    lhs |= rhs;
    set_PSZ16( lhs );
    reset_carry_overflow();
    return lhs;
} //op_or16

uint8_t i8086::op_xor8( uint8_t lhs, uint8_t rhs )
{
    lhs ^= rhs;
    set_PSZ8( lhs );
    reset_carry_overflow();
    return lhs;
} //op_xor8

uint16_t i8086::op_xor16( uint16_t lhs, uint16_t rhs )
{
    lhs ^= rhs;
    set_PSZ16( lhs );
    reset_carry_overflow();
    return lhs;
} //op_xor16

force_inlined void i8086::do_math8( uint8_t math, uint8_t * psrc, uint8_t rhs )
{
    assert( math <= 7 );
    switch ( math )
    {
        case 0: write_byte( psrc, op_add8( read_byte( psrc ), rhs ) ); break;
        case 1: write_byte( psrc, op_or8( read_byte( psrc ), rhs ) ); break;
        case 2: write_byte( psrc, op_add8( read_byte( psrc ), rhs, fCarry ) ); break;
        case 3: write_byte( psrc, op_sub8( read_byte( psrc ), rhs, fCarry ) ); break;
        case 4: write_byte( psrc, op_and8( read_byte( psrc ), rhs ) ); break;
        case 5: write_byte( psrc, op_sub8( read_byte( psrc ), rhs ) ); break;
        case 6: write_byte( psrc, op_xor8( read_byte( psrc ), rhs ) ); break;
        default: op_sub8( read_byte( psrc ), rhs ); break; // 7 is cmp
    }
} //do_math8

force_inlined void i8086::do_math16( uint8_t math, uint16_t * psrc, uint16_t rhs )
{
    assert( math <= 7 );
    uint16_t val = read_word( psrc );
    uint16_t result;
    switch( math )
    {
        case 0: result = op_add16( val, rhs ); break;
        case 1: result = op_or16( val, rhs ); break;
        case 2: result = op_add16( val, rhs, fCarry ); break;
        case 3: result = op_sub16( val, rhs, fCarry ); break;
        case 4: result = op_and16( val, rhs ); break;
        case 5: result = op_sub16( val, rhs ); break;
        case 6: result = op_xor16( val, rhs ); break;
        default: op_sub16( val, rhs ); return; // 7 is cmp
    }

    write_word( psrc, result );
} //do_math16

uint8_t i8086::op_inc8( uint8_t val )
{
   fOverflow = ( 0x7f == val );
   val++;
   fAuxCarry = ( 0 == ( val & 0xf ) );
   set_PSZ8( val );
   return val;
} //op_inc8

uint16_t i8086::op_inc16( uint16_t val )
{
   fOverflow = ( 0x7fff == val );
   val++;
   fAuxCarry = ( 0 == ( val & 0xf ) );
   set_PSZ16( val );
   return val;
} //op_inc16

uint8_t i8086::op_dec8( uint8_t val )
{
   fOverflow = ( 0x80 == val );
   val--;
   fAuxCarry = ( 0xf == ( val & 0xf ) );
   set_PSZ8( val );
   return val;
} //op_dec8

uint16_t i8086::op_dec16( uint16_t val )
{
   fOverflow = ( 0x8000 == val );
   val--;
   fAuxCarry = ( 0xf == ( val & 0xf ) );
   set_PSZ16( val );
   return val;
} //op_dec16

void i8086::op_rol8( uint8_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    uint8_t original = *pval;
    uint8_t val = original;
    for ( uint8_t sh = 0; sh < shift; sh++ )
    {
        bool highBit = ( 0 != ( 0x80 & val ) );
        val <<= 1;
        if ( highBit )
            val |= 1;
        fCarry = highBit;
    }

    fOverflow = ( ( val & 0x80 ) != ( original & 0x80 ) ); // only defined when shift is 1
    *pval = val;
} //op_rol8

void i8086::op_rol16( uint16_t * pval, uint8_t shift )
{
    if ( 0 == shift )
    {
        fOverflow = false;
        return;
    }

    uint16_t original = read_word( pval );
    uint16_t val = original;
    for ( uint8_t sh = 0; sh < shift; sh++ )
    {
        bool highBit = ( 0 != ( 0x8000 & val ) );
        val <<= 1;
        if ( highBit )
            val |= 1;
        fCarry = highBit;
    }

    fOverflow = ( ( val & 0x8000 ) != ( original & 0x8000 ) ); // only defined when shift is 1
    write_word( pval, val );
} //op_rol16

void i8086::op_ror8( uint8_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    uint8_t val = *pval;
    for ( uint8_t sh = 0; sh < shift; sh++ )
    {
        bool lowBit = ( 0 != ( 1 & val ) );
        val >>= 1;
        if ( lowBit )
            val |= 0x80;
        fCarry = lowBit;
    }

    fOverflow = ( ( 0 != ( val & 0x80 ) ) ^ ( 0 != ( val & 0x40 ) ) ); // only defined when shift is 1
    *pval = val;
} //op_ror8

void i8086::op_ror16( uint16_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    uint16_t val = read_word( pval );
    for ( uint8_t sh = 0; sh < shift; sh++ )
    {
        bool lowBit = ( 0 != ( 1 & val ) );
        val >>= 1;
        if ( lowBit )
            val |= 0x8000;
        fCarry = lowBit;
    }

    fOverflow = ( ( 0 != ( val & 0x8000 ) ) ^ ( 0 != ( val & 0x4000 ) ) );  // only defined when shift is 1
    write_word( pval, val );
} //op_ror16

not_inlined void i8086::op_rcl8( uint8_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    uint8_t val = *pval;
    for ( uint8_t sh = 0; sh < shift; sh++ )
    {
        bool newCarry = ( 0 != ( 0x80 & val ) );
        val <<= 1;
        if ( fCarry )
            val |= 1;
        fCarry = newCarry;
    }

    fOverflow = ( ( 0 != ( val & 0x80 ) ) ^ fCarry ); // only defined when shift is 1
    *pval = val;
} //op_rcl8

not_inlined void i8086::op_rcl16( uint16_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    uint16_t val = read_word( pval );
    for ( uint8_t sh = 0; sh < shift; sh++ )
    {
        bool newCarry = ( 0 != ( 0x8000 & val ) );
        val <<= 1;
        if ( fCarry )
            val |= 1;
        fCarry = newCarry;
    }

    fOverflow = ( ( 0 != ( val & 0x8000 ) ) ^ fCarry ); // only defined when shift is 1
    write_word( pval, val );
} //op_rcl16

not_inlined void i8086::op_rcr8( uint8_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    uint8_t val = *pval;
    for ( uint8_t sh = 0; sh < shift; sh++ )
    {
        bool newCarry = ( 0 != ( 1 & val ) );
        val >>= 1;
        if ( fCarry )
            val |= 0x80;
        fCarry = newCarry;
    }

    fOverflow = ( ( 0 != ( val & 0x80 ) ) ^ ( 0 != ( val & 0x40 ) ) ); // only defined when shift is 1
    *pval = val;
} //op_rcr8

not_inlined void i8086::op_rcr16( uint16_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    uint16_t val = read_word( pval );
    for ( uint8_t sh = 0; sh < shift; sh++ )
    {
        bool newCarry = ( 0 != ( 1 & val ) );
        val >>= 1;
        if ( fCarry )
            val |= 0x8000;
        fCarry = newCarry;
    }

    fOverflow = ( ( 0 != ( val & 0x8000 ) ) ^ ( 0 != ( val & 0x4000 ) ) ); // only defined when shift is 1
    write_word( pval, val );
} //op_rcr16

void i8086::op_sal8( uint8_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    if ( shift > 8 )
    {
        *pval = 0;
        fCarry = false;
    }
    else
    {
        uint8_t orig = *pval;
        *pval <<= ( shift - 1 );
        fCarry = ( 0 != ( *pval & 0x80 ) );
        *pval <<= 1;
        fOverflow = ! ( ( orig & 0x80 ) == ( *pval & 0x80 ) ); // only defined when shift is 1
    }

    set_PSZ8( *pval );
} //op_sal8

void i8086::op_sal16( uint16_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    uint16_t val;
    if ( shift > 16 )
        val = 0;
    else
    {
        uint16_t orig = read_word( pval );
        val = orig << ( shift - 1 );
        fCarry = ( 0 != ( val & 0x8000 ) );
        val <<= 1;
        fOverflow = ! ( ( orig & 0x8000 ) == ( val & 0x8000 ) ); // only defined when shift is 1
    }

    set_PSZ16( val );
    write_word( pval, val );
} //op_sal16

void i8086::op_shr8( uint8_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    if ( shift > 8 )
        *pval = 0;
    else
    {
        fOverflow = ( 0 != ( *pval & 0x80 ) ); // only defined when shift is 1
        *pval >>= ( shift - 1 );
        fCarry = ( 0 != ( *pval & 1 ) );
        *pval >>= 1;
    }

    set_PSZ8( *pval );
} //op_shr8

void i8086::op_shr16( uint16_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    uint16_t val;
    if ( shift > 16 )
        val = 0;
    else
    {
        val = read_word( pval );
        fOverflow = ( 0 != ( val & 0x8000 ) ); // only defined when shift is 1
        val >>= ( shift - 1 );
        fCarry = ( 0 != ( val & 1 ) );
        val >>= 1;
    }

    set_PSZ16( val );
    write_word( pval, val );
} //op_shr16

not_inlined void i8086::op_sar8( uint8_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    uint8_t val = *pval;
    bool highBit = ( 0 != ( val & 0x80 ) );
    for ( uint8_t sh = 0; sh < shift; sh++ )
    {
        fCarry = ( 0 != ( 1 & val ) );
        val >>= 1;
        if ( highBit )
            val |= 0x80;
    }

    fOverflow = false; // only defined when shift is 1
    set_PSZ8( val );
    *pval = val;
} //op_sar8

void i8086::op_sar16( uint16_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    uint16_t val = read_word( pval );
    bool highBit = ( 0 != ( val & 0x8000 ) );
    for ( uint8_t sh = 0; sh < shift; sh++ )
    {
        fCarry = ( 0 != ( 1 & val ) );
        val >>= 1;
        if ( highBit )
            val |= 0x8000;
    }

    fOverflow = false; // only defined when shift is 1
    set_PSZ16( val );
    write_word( pval, val );
} //op_sar16

void i8086::op_cmps8()
{
    op_sub8( mbyte( get_seg_value(), si ), mbyte( es, di ) ); // es cannot be overridden
    update_rep_sidi8();
} //op_cmps8

void i8086::op_cmps16() // read just one byte at a time for segment wrapping
{
    uint16_t seg = get_seg_value();
    op_sub16( ( (uint16_t) mbyte( seg, si + 1 ) << 8 ) | (uint16_t) mbyte( seg, si ), ( (uint16_t) mbyte( es, di + 1 ) << 8 ) | (uint16_t) mbyte( es, di ) );
    update_rep_sidi16();
} //op_cmps16

void i8086::op_movs8()
{
    setmbyte( es, di, mbyte( get_seg_value(), si ) );
    update_rep_sidi8();
} //op_movs8

void i8086::op_movs16()
{
    // one byte at a time for segment wrapping. in this order in case addresses are near; turbo c v2.0 does this
    uint16_t seg = get_seg_value();
    uint8_t l = mbyte( seg, si );
    uint8_t h = mbyte( seg, si + 1 );
    setmbyte( es, di, l );
    setmbyte( es, di + 1, h );
    update_rep_sidi16();
} //op_movs16

void i8086::op_sto8()
{
    setmbyte( es, di, al() );
    update_index8( di );
} //op_sto8

void i8086::op_sto16()
{
    // one byte at a time for segment wrapping. in this order in case addresses are near
    setmbyte( es, di + 1, ah() );
    setmbyte( es, di, al() );
    update_index16( di );
} //op_sto16

void i8086::op_lods8()
{
    set_al( mbyte( get_seg_value(), si ) );
    update_index8( si );
} //op_lods8

void i8086::op_lods16()
{
    uint16_t seg = get_seg_value();
    ax = ( (uint16_t) mbyte( seg, si + 1 ) << 8 ) | (uint16_t) mbyte( seg, si ); // one byte at a time for segment wrapping
    update_index16( si );
} //op_lods16

void i8086::op_scas8()
{
    op_sub8( al(), mbyte( es, di ) ); // es cannot be overridden
    update_index8( di );
} //op_scas8

void i8086::op_scas16()
{
    op_sub16( ax, ( (uint16_t) mbyte( es, di + 1 ) << 8 ) | (uint16_t) mbyte( es, di ) ); // es cannot be overridden. one byte at a time for segment wrapping
    update_index16( di );
} //op_scas16

#if I8086_UNDOCUMENTED
void i8086::op_setmo8( uint8_t * pval, uint8_t shift )
{
    if ( 0 == shift )
        return;

    *pval = 0xff;
    fCarry = false;
    fOverflow = false;
    set_PSZ8( *pval );
} //op_setmo8

void i8086::op_setmo16( uint16_t * pval, uint8_t shift )
{
    if ( 0 == shift )
    {
        fOverflow = false;
        return;
    }

    write_word( pval, 0xffff );
    fCarry = false;
    fOverflow = false;
    set_PSZ16( 0xffff );
} //op_setmo16
#endif

void i8086::op_rotate8( uint8_t * pval, uint8_t operation, uint8_t amount )
{
    if ( !amount ) return;
    uint8_t * dst = pval;
    uint8_t value = read_byte( dst );
    pval = &value;
    switch( operation )
    {
        case 0: op_rol8( pval, amount ); break;
        case 1: op_ror8( pval, amount ); break;
        case 2: op_rcl8( pval, amount ); break;
        case 3: op_rcr8( pval, amount ); break;
        case 4: op_sal8( pval, amount ); break;    // aka shl
        case 5: op_shr8( pval, amount ); break;
#if I8086_UNDOCUMENTED
        case 6: op_setmo8( pval, amount ); break;
#endif
        case 7: op_sar8( pval, amount ); break;
    }
    write_byte( dst, value );
} //op_rotate8

void i8086::op_rotate16( uint16_t * pval, uint8_t operation, uint8_t amount )
{
    switch( operation )
    {
        case 0: op_rol16( pval, amount ); break;
        case 1: op_ror16( pval, amount ); break;
        case 2: op_rcl16( pval, amount ); break;
        case 3: op_rcr16( pval, amount ); break;
        case 4: op_sal16( pval, amount ); break;   // aka shl
        case 5: op_shr16( pval, amount ); break;
#if I8086_UNDOCUMENTED
        case 6: op_setmo16( pval, amount ); break;
#endif
        case 7: op_sar16( pval, amount ); break;
    }
} //op_rotate16

not_inlined void i8086::op_interrupt( uint8_t interrupt_num, uint8_t instruction_length )
{
    if ( g_State.load( memory_order_relaxed ) & stateTraceInstructions )
        tracer.Trace( "op_interrupt num %#x, length %d\n", interrupt_num, instruction_length );

    materializeFlags();
    push( flags );
    fInterrupt = false; // will be set again if/when flags are popped on iret
    fTrap = false;
    //fAuxCarry = false; // some doc says this but not the October '79 Intel doc.
    push( cs );
    push( ip + instruction_length );

    uint16_t vectorOffset = 4 * interrupt_num;
    ip = mword( 0, vectorOffset );
    cs = mword( 0, vectorOffset + 2 );

    if ( ( 0 == ip ) && ( 0 == cs ) )
    {
        tracer.Trace( "probable app bug: invoking interrupt %02x, which has a vector of 0:0\n", interrupt_num );
        i8086_hard_exit( "fatal error: interrupt vector points to 0:0\n" );
    }
} //op_interrupt

not_inlined void i8086::op_daa()
{
    // Simplified code from https://www.righto.com/2023/01/understanding-x86s-decimal-adjust-after.html
    uint8_t old_al = al();

    // This funny check is not actually documented anywhere but checked against real hardware.
    // What's "documented" is that the check is done against 0x9f or 0x99 depending on the documentation you check :)
    uint8_t al_check = fAuxCarry ? 0x9F : 0x99;

    if ( ( ( al() & 0xf ) > 9 ) || fAuxCarry )
    {
        set_al( al() + 6 );
        fAuxCarry = true;
    }

    if ( ( old_al > al_check ) || fCarry )
    {
        set_al( al() + 0x60 );
        fCarry = true;
    }

    set_PSZ8( al() );
} //op_daa

not_inlined void i8086::op_das()
{
    uint8_t old_al = al();
    uint8_t al_check = fAuxCarry ? 0x9F : 0x99;

    if ( ( ( al() & 0xf ) > 9 ) || ( fAuxCarry ) )
    {
        set_al( al() - 6 );
        fAuxCarry = true;
    }
    else
        fAuxCarry = false;

    if ( ( old_al > al_check ) || ( fCarry ) )
    {
        set_al( al() - 0x60 );
        fCarry = true;
    }
    else
        fCarry = false;

    set_PSZ8( al() );
} //op_das

not_inlined void i8086::op_aas()
{
    if ( ( ( al() & 0x0f ) > 9 ) || fAuxCarry )
    {
        // Intel's documentation shows `ax` being affected here, but actual HW behavior seems to use `al` instead
        uint8_t new_al = al() - 6;
        set_ah( ah() - 1 );
        fAuxCarry = 1;
        fCarry = 1;
        set_al( new_al & 0x0f );
    }
    else
    {
        fAuxCarry = false;
        fCarry = false;
        set_al( al() & 0x0f );
    }
} //op_aas

not_inlined void i8086::op_aaa()
{
    if ( ( ( al() & 0xf ) > 9 ) || fAuxCarry )
    {
        // Intel's documentation does `ax = ax + 0x106`, but this leads to incorrect behavior when `al` carries into `ah`
        set_al( al() + 6 );
        set_ah( ah() + 1 );
        fAuxCarry = true;
        fCarry = true;
    }
    else
    {
        fAuxCarry = false;
        fCarry = false;
    }

    set_al( al() & 0x0f );
} //op_aaa

not_inlined void i8086::op_sahf()
{
    uint8_t fl = ah();
    fSign = ( 0 != ( fl & 0x80 ) );
    fZero = ( 0 != ( fl & 0x40 ) );
    fAuxCarry = ( 0 != ( fl & 0x10 ) );
    fParityEven = ( 0 != ( fl & 0x04 ) );
    fCarry = ( 0 != ( fl & 1 ) );
} //op_sahf

not_inlined void i8086::op_lahf()
{
    uint8_t fl = 0x02;
    if ( fSign ) fl |= 0x80;
    if ( fZero ) fl |= 0x40;
    if ( fAuxCarry ) fl |= 0x10;
    if ( fParityEven ) fl |= 0x04;
    if ( fCarry ) fl |= 1;
    set_ah( fl );
} //op_lahf

not_inlined bool i8086::op_f6() // return true if divide by 0
{
    _bc++;

    if ( ( 0 == get_reg() ) || ( I8086_UNDOCUMENTED && ( 1 == get_reg() ) ) ) // test reg8/mem8, immed8
    {
        AddCycles( 5 );
        AddMemCycles( 6 );
        uint8_t lhs = read_byte( get_rm_ptr8() );
        uint8_t rhs = _pcode[ _bc++ ];
        op_and8( lhs, rhs );
    }
    else if ( 2 == get_reg() ) // not reg8/mem8 -- no flags updated
    {
        AddCycles( 3 );
        AddMemCycles( 13 );
        uint8_t * pval = get_rm_ptr8();
        write_byte( pval, ~ ( read_byte( pval ) ) );
    }
    else if ( 3 == get_reg() ) // neg reg8/mem8 (subtract from 0)
    {
        AddCycles( 3 );
        AddMemCycles( 13 );
        uint8_t * pval = get_rm_ptr8();
        write_byte( pval, op_sub8( 0, read_byte( pval ) ) );
    }
    else if ( 4 == get_reg() ) // mul. ax = al * r/m8
    {
        AddCycles( 77 ); // assume worst-case
        AddMemCycles( 6 );
        uint8_t rhs = read_byte( get_rm_ptr8() );
        ax = (uint16_t) al() * (uint16_t) rhs;
        fCarry = fOverflow = ( 0 != ah() );
        set_PSZ16( ax ); // documentation says these bits are undefined, but real hardware does this
        fSign = ( 0 != ( 0x80 & al() ) ); // documentation says these bits are undefined, but real hardware does this
    }
    else if ( 5 == get_reg() ) // imul. ax = al * r/m8
    {
        AddCycles( 98 ); // assume worst-case
        AddMemCycles( 6 );
        uint8_t rhs = read_byte( get_rm_ptr8() );
        uint32_t result = (int16_t) (int8_t) al() * (int16_t) (int8_t) rhs;
        ax = result & 0xffff;
        result &= 0xffffff80;
        fCarry = fOverflow = ( ( 0 != result ) && ( 0xffffff80 != result ) );
        set_PSZ16( ax ); // documentation says these bits are undefined, but real hardware does this
    }
    else if ( 6 == get_reg() ) // div m, r8 / src. al = result, ah = remainder
    {
        AddCycles( 90 ); // assume worst-case
        AddMemCycles( 6 );
        uint8_t rhs = read_byte( get_rm_ptr8() );
        if ( 0 != rhs )
        {
            uint16_t lhs = ax;
            uint16_t result = lhs / (uint16_t) rhs;
            if ( result <= 0xff )
            {
                set_al( (uint8_t) result );
                set_ah( lhs % rhs );
                // Intel documentation says "The content of AF, CF, OF, PF, SF and ZF is undefined following DIV."
            }
            else
                return true;
        }
        else
            return true;
    }
    else if ( 7 == get_reg() ) // idiv r/m8
    {
        AddCycles( 112 ); // assume worst-case
        AddMemCycles( 6 );
        uint8_t rhs = read_byte( get_rm_ptr8() );
        if ( 0 != rhs )
        {
            int16_t lhs = ax;
            int16_t result = lhs / (int16_t) (int8_t) rhs;
            if ( result <= 127 && result >= -127 ) // odd that -128 is invalid, but that's how it works
            {
                if ( 0xff != prefix_repeat_opcode ) // https://github.com/TomHarte/ProcessorTests/tree/main/8088
                    result = -result;

                set_al( result & 0xff );
                set_ah( lhs % (int16_t) (int8_t) rhs );
                assert( ( 0 == ah() ) || ( ( 0 == ( ah() & 0x80 ) ) == ( 0 == ( lhs & 0x8000 ) ) ) ); // remainder is 0 or has same sign as dividend

                // Intel documentation says "The content of AF, CF, OF, PF, SF and ZF is undefined following IDIV."
                // Some other emulators set O, S, and C flags.
            }
            else
                return true;
        }
        else
            return true;
    }
    else
        unhandled_instruction();

    return false;
} //op_f6

not_inlined bool i8086::op_f7() // return true if divide by 0
{
    _bc++;

    if ( ( 0 == get_reg() ) || ( I8086_UNDOCUMENTED && ( 1 == get_reg() ) ) ) // test reg16/mem16, immed16
    {
        AddCycles( 5 );
        AddMemCycles( 6 );
        uint16_t lhs = read_word( get_rm_ptr16() );
        uint16_t rhs = read_iword( _pcode + _bc );
        _bc += 2;
        op_and16( lhs, rhs );
    }
    else if ( 2 == get_reg() ) // not reg16/mem16 -- no flags updated
    {
        AddCycles( 3 );
        AddMemCycles( 13 );
        uint16_t * pval = get_rm_ptr16();
        write_word( pval, ~ read_word( pval ) );
    }
    else if ( 3 == get_reg() ) // neg reg16/mem16 (subtract from 0)
    {
        AddCycles( 3 );
        AddMemCycles( 13 );
        uint16_t * pval = get_rm_ptr16();
        write_word( pval, op_sub16( 0, read_word( pval ) ) );
    }
    else if ( 4 == get_reg() ) // mul. dx:ax = ax * src
    {
        AddCycles( 133 ); // assume worst-case
        AddMemCycles( 6 );
        uint16_t rhs = read_word( get_rm_ptr16() );
        uint32_t result = (uint32_t) ax * (uint32_t) rhs;
        dx = result >> 16;
        ax = result & 0xffff;
        fCarry = fOverflow = ( result > 0xffff );
        set_PSZ16( ax ); // documentation says these bits are undefined, but real hardware does this
    }
    else if ( 5 == get_reg() ) // imul. dx:ax = ax * src
    {
        AddCycles( 154 ); // assume worst-case
        AddMemCycles( 6 );
        uint16_t rhs = read_word( get_rm_ptr16() );
        uint32_t result = (int32_t) (int16_t) ax * (int32_t) (int16_t) rhs;
        dx = result >> 16;
        ax = result & 0xffff;
        result &= 0xffff8000;
        fCarry = fOverflow = ( ( 0 != result ) && ( 0xffff8000 != result ) );
        set_PSZ16( ax ); // documentation says these bits are undefined, but real hardware does this
    }
    else if ( 6 == get_reg() ) // div dx:ax / src. ax = result, dx = remainder
    {
        AddCycles( 162 ); // assume worst-case
        AddMemCycles( 6 );
        uint16_t rhs = read_word( get_rm_ptr16() );
        if ( 0 != rhs )
        {
            uint32_t lhs = ( (uint32_t) dx << 16 ) + (uint32_t) ax;
            uint32_t result = lhs / (uint32_t) rhs;
            if ( result <= 0xffff )
            {
                ax = (uint16_t) result;
                dx = lhs % rhs;
            }
            else
                return true;

            // Intel documentation says "The content of AF, CF, OF, PF, SF and ZF is undefined following DIV."
        }
        else
            return true;
    }
    else if ( 7 == get_reg() ) // idiv dx:ax / src. signed division. ax = result, dx = remainder (same sign as result)
    {
        AddCycles( 184 ); // assume worst-case
        AddMemCycles( 6 );
        uint16_t rhs = read_word( get_rm_ptr16() );
        if ( 0 != rhs )
        {
            uint32_t lhs = ( (uint32_t) dx << 16 ) + (uint32_t) ax;
            int32_t l = (int32_t) lhs;
            int32_t r = (int32_t) (int16_t) rhs;
            int32_t result = l / r;

            if ( result <= 32767 && result >= -32767 ) // odd that -32768 is invalid, but that's how it works
            {
                if ( 0xff != prefix_repeat_opcode ) // https://github.com/TomHarte/ProcessorTests/tree/main/8088
                    result = -result;

                ax = (uint16_t) result;
                dx = (uint16_t) ( l % r );
                assert( ( 0 == dx ) || ( ( 0 == ( l & 0x80000000 ) ) ) == ( 0 == ( dx & 0x8000 ) ) ); // remainder is 0 or has same sign as dividend

                // Intel documentation says "The content of AF, CF, OF, PF, SF and ZF is undefined following IDIV."
                // Some other emulators set O, S, and C flags.
            }
            else
                return true;
        }
        else
            return true;
    }
    else
        unhandled_instruction();

    return false;
} //op_f7

not_inlined bool i8086::op_ff()
{
    if ( 0 == get_reg() ) // inc mem16
    {
        AddCycles( 1 );
        AddMemCycles( 12 );
        uint16_t * pval = get_rm_ptr16();
        write_word( pval, op_inc16( read_word( pval ) ) );
        _bc++;
    }
    else if ( 1 == get_reg() ) // dec mem16
    {
        AddCycles( 1 );
        AddMemCycles( 12 );
        uint16_t * pval = get_rm_ptr16();
        write_word( pval, op_dec16( read_word( pval ) ) );
        _bc++;
    }
    else if ( 2 == get_reg() ) // call reg16/mem16 (intra segment)
    {
        AddCycles( 14 );
        AddMemCycles( 5 );
        uint16_t func = read_word( get_rm_ptr16() );
        uint16_t return_address = ip + _bc + 1;
        push( return_address );
        ip = func;
        return true;
    }
    else if ( 3 == get_reg() ) // call mem16:16 (inter segment)
    {
        AddCycles( 35 );
        uint16_t * pdata = get_rm_ptr16();

        uint16_t save_cs = cs; // temporary variables required because push() may overwrite data in pdata[]
        uint16_t save_ip = ip + _bc + 1;
        ip = read_word( pdata );
        cs = read_word( add_two_wrap( pdata ) );
        push( save_cs );
        push( save_ip );
        return true;
    }
    else if ( 4 == get_reg() ) // jmp reg16/mem16 (intra segment)
    {
        AddCycles( 9 );
        AddMemCycles( 7 );
        ip = read_word( get_rm_ptr16() );
        return true;
    }
    else if ( 5 == get_reg() ) // jmp mem16 (inter segment)
    {
        AddCycles( 22 );
        uint16_t * pdata = get_rm_ptr16();
        ip = read_word( pdata );
        cs = read_word( add_two_wrap( pdata ) );
        return true;
    }
    else if ( 6 == get_reg() || ( I8086_UNDOCUMENTED && ( 7 == get_reg() ) ) ) // push mem16
    {
        AddCycles( 9 );
        AddMemCycles( 5 );
        uint16_t * pval = get_rm_ptr16();
        uint16_t val = read_word( pval );

        if ( 3 == get_mod() && 4 == get_rm() ) // SP special case (for `push <reg>` behavior, might be undocumented)
            val -= 2;

        push( val );
        _bc++;
    }
    else
        unhandled_instruction();
    return false;
} //op_ff

not_inlined bool i8086::handle_state()
{
    if ( g_State.load( memory_order_relaxed ) & stateEndEmulation )
    {
        g_State.fetch_and( ~stateEndEmulation, memory_order_relaxed );
        return true;
    }

    if ( ( g_State.load( memory_order_relaxed ) & stateExitEmulateEarly ) &&
         ( 0xff == prefix_segment_override ) &&    // wait until there is no prefix to exit
         ( 0xff == prefix_repeat_opcode ) )
    {
        g_State.fetch_and( ~stateExitEmulateEarly, memory_order_relaxed );
        return true;
    }

    if ( g_State.load( memory_order_relaxed ) & stateTraceInstructions )
        trace_state();

    if ( g_State.load( memory_order_relaxed ) & stateTrapSet )
    {
        assert( fTrap );
        if ( fIgnoreTrap )  // set just after the iret that enables fTrap or an int3; actually trap after the following instruction
            fIgnoreTrap = false;
        else
        {
            g_State.fetch_and( ~stateTrapSet, memory_order_relaxed );
            AddCycles( 50 );
            op_interrupt( 1, 0 );
        }
    }

    // The 8087 INT output is wired to NMI on the PC. An AT's BIOS also passes it to int 2.
    // Take it at an instruction boundary once the 8087 has detected the exception.
    if ( ( g_State.load( memory_order_relaxed ) & stateFpuInterrupt ) &&
         ( 0xff == prefix_segment_override ) && ( 0xff == prefix_repeat_opcode ) && ( cycles >= fpu_interrupt_due ) )
    {
        g_State.fetch_and( ~stateFpuInterrupt, memory_order_relaxed );
        AddCycles( 50 );
        op_interrupt( 2, 0 );
    }
    return false;
} //handle_state

#ifndef NDEBUG
static uint64_t opcode_usage[ 256 ] = {0};

uint8_t i8086::trace_opcode_usage()
{
    uint8_t used = 0;
    for ( size_t i = 0; i < 256; i++ )
        if ( opcode_usage[ i ] )
        {
            tracer.Trace( "%02zx: %llu\n", i, opcode_usage[ i ] );
            used++;
        }
    tracer.Trace( "number of unique first opcodes: %zd\n", used );
    return used;
} //trace_opcode_usage
#endif //DEBUG

void i8086::request_fpu_interrupt( uint64_t due )
{
    fpu_interrupt_due = due;
    g_State.fetch_or( stateFpuInterrupt, memory_order_relaxed );
}

void i8086::execute_8087()
{
#ifdef I8086_TRACK_CYCLES
    RemoveOpcodeCycles();
    // FNSTSW memory can poll BUSY. FNSTCW also runs independently.
    // Serialize other operations, including the later AX form.
    bool poll = get_mod() != 3 && get_reg() == 7 && ( _b0 == 0xdd || _b0 == 0xd9 );
    if ( !poll && cycles < fpu_ready ) cycles = fpu_ready;
#endif
    uint16_t seg = 0, offset = 0;
    if ( get_mod() != 3 )
    {
        offset = get_rm_ea();
        bool direct = ( 0 == get_mod() && 6 == get_rm() );
        seg = direct ? get_seg_value() : get_displacement_seg();
        // get_rm_ea already charges for the base/index registers.
        AddDisplacementCycles();
    }
    bool busy = false;
#ifdef I8086_TRACK_CYCLES
    unsigned clocks = fpu.clocks( *this, _b0, _b1, seg, offset );
    if ( poll )
    {
        busy = cycles < fpu_ready;
        cycles += clocks;
    }
    else
    {
        // Both processors start ESC together. Only the CPU's share is paid
        // now: 2, or 8 plus a second bus cycle for an odd-addressed dummy read.
        // Other CPU work can overlap the rest.
        fpu_ready = cycles + clocks;
        cycles += get_mod() == 3 ? 2 : ( offset & 1 ) ? 12 : 8;
    }
#endif
    if ( !fpu.execute( *this, _b0, _b1, seg, offset, busy ) )
        unhandled_instruction();
    if ( fpu.update_interrupt( false ) )
    {
        // Invalid, zerodivide and denormal are detected before the operation
        // runs; overflow, underflow and precision when it completes.
#ifdef I8086_TRACK_CYCLES
        request_fpu_interrupt( fpu.exception_after ? fpu_ready : cycles );
#else
        request_fpu_interrupt( 0 );
#endif
    }
}

// These encodings alias conditional jumps and returns on the 8086.
// Keep their 80186 meanings separate from the default instruction decoder.
void i8086::op_186( uint16_t start )
{
    switch ( _b0 )
    {
        case 0x60: // PUSHA saves SP as it was before pushing AX
        {
            uint16_t original = sp;
            push( ax ); push( cx ); push( dx ); push( bx );
            push( original ); push( bp ); push( si ); push( di );
            AddCycles( 32 );
            break;
        }
        case 0x61: // POPA skips the saved SP
            di = pop(); si = pop(); bp = pop(); sp += 2;
            bx = pop(); dx = pop(); cx = pop(); ax = pop();
            AddCycles( 47 );
            break;
        case 0x62: // BOUND, signed inclusive limits
        {
            if ( 3 == get_mod() )
            {
                ip = start;
                op_interrupt( 6, 0 );
                return;
            }
            _bc++;
            int16_t index = (int16_t) *get_preg16( get_reg() );
            uint16_t * limits = (uint16_t *) get_rm_ptr_common();
            int16_t low = (int16_t) read_word( limits );
            int16_t high = (int16_t) read_word( add_two_wrap( limits ) );
            AddCycles( 29 );
            if ( index < low || index > high )
            {
                ip = start;
                op_interrupt( 5, 0 );
                return;
            }
            break;
        }
        case 0x68: push( b12() ); _bc += 2; AddCycles( 6 ); break;
        case 0x6a: push( (int8_t) _b1 ); _bc++; AddCycles( 6 ); break;
        case 0x69: case 0x6b: // IMUL reg16, r/m16, imm16 or sign-extended imm8
        {
            _bc++;
            int16_t lhs = (int16_t) read_word( get_rm_ptr16() );
            int16_t rhs = ( 0x69 == _b0 ) ? (int16_t) read_iword( _pcode + _bc ) : (int8_t) _pcode[ _bc ];
            _bc += ( 0x69 == _b0 ) ? 2 : 1;
            int32_t product = (int32_t) lhs * rhs;
            *get_preg16( get_reg() ) = (uint16_t) product;
            fCarry = fOverflow = ( product < -32768 || product > 32767 );
            AddCycles( 0x69 == _b0 ? 30 : 22 );
            break;
        }
        case 0x6c: case 0x6d: case 0x6e: case 0x6f: // INS and OUTS
        {
            bool repeat = 0xff != prefix_repeat_opcode;
            uint16_t count = repeat ? cx : 1;
            uint16_t source = get_seg_value();
            while ( count )
            {
                switch ( _b0 )
                {
                    case 0x6c: setmbyte( es, di, i8086_invoke_in_byte( dx ) ); update_index8( di ); break;
                    case 0x6d: setmword( es, di, i8086_invoke_in_word( dx ) ); update_index16( di ); break;
                    case 0x6e: i8086_invoke_out_byte( dx, mbyte( source, si ) ); update_index8( si ); break;
                    case 0x6f: i8086_invoke_out_word( dx, mword( source, si ) ); update_index16( si ); break;
                }
                AddCycles( 8 );
                --count;
            }
            if ( repeat ) cx = 0;
            break;
        }
        case 0xc0: case 0xc1: // shift or rotate by an immediate count
        {
            _bc++;
            void * dst = isword() ? (void *) get_rm_ptr16() : (void *) get_rm_ptr8();
            uint8_t count = _pcode[ _bc++ ] & 31;
            if ( count )
            {
                if ( isword() ) op_rotate16( (uint16_t *) dst, get_reg(), count );
                else op_rotate8( (uint8_t *) dst, get_reg(), count );
            }
            RemoveOpcodeCycles();
            AddCycles( 5 + count );
            AddMemCycles( 12 );
            break;
        }
        case 0xc8: // ENTER copies enclosing frame pointers before reserving locals
        {
            unsigned level = _pcode[ 3 ] & 31;
            push( bp );
            uint16_t frame = sp;
            for ( unsigned i = 1; i < level; ++i )
                push( mword( ss, bp - 2 * i ) );
            if ( level ) push( frame );
            bp = frame;
            sp -= b12();
            _bc = 4;
            AddCycles( level * 4 );
            break;
        }
        case 0xc9: // LEAVE
            sp = bp;
            bp = pop();
            break;
        default:
            ip = start;
            op_interrupt( 6, 0 );
            return;
    }
    ip += _bc;
}

uint64_t i8086::emulate( uint64_t maxcycles )
{
    // CPU mode is fixed during a slice. Specialize the loop so the 8086 pays no per-opcode mode check.
    if ( g_State.load( memory_order_relaxed ) & state80186 )
        return emulate_mode<true>( maxcycles );
    return emulate_mode<false>( maxcycles );
}

template<bool mode186>
uint64_t i8086::emulate_mode( uint64_t maxcycles )
{
    const uint32_t eventMask = mode186 ? ~state80186 : ~0u;
    cycles = 0;

    // Carry the next fetch address in a register across iterations. Prefixes and
    // interrupts can change ip before the loop increment runs. Common fixed-length
    // instructions advance directly to avoid reloading _bc after a register write.
    for ( uint16_t fetch_ip = ip; cycles < maxcycles; fetch_ip = ip )
    {
        uint16_t start = fetch_ip; // include prefixes when restarting a faulting instruction
        prefix_segment_override = 0xff;                    // .69% of runtime though both are updated at once
        prefix_repeat_opcode = 0xff;

_prefix_set:
        if ( g_State.load( memory_order_relaxed ) & eventMask )
        {
            if ( handle_state() )
                break;
            fetch_ip = ip;
        }

        decode_instruction( fetch_ip );

        #ifndef NDEBUG
            opcode_usage[ _b0 ]++;
            #ifndef I8086_TEST_HARNESS // test86 legitimately starts single-step vectors at cs:ip 0:0
                assert( 0 != cs || 0 != ip );               // almost certainly an app bug.
            #endif
        #endif

        #ifdef I8086_TRACK_CYCLES
            cycles += i8086_cycles[ _b0 ];                 // 2% of runtime
        #else
            cycles += 18; // average for the mips.com benchmark
        #endif

        // 30% of runtime setting up for use of the jumptables because they are in TEXT and
        // the LEA instruction has a terrible interaction with L1/L2 instruction cache misses
        // for each of the lookups (the 1-byte element table with ~251 entries and the 4-byte
        // element table with ~115 entries).
        // Update: newer versions of the compiler no longer use lea, but the tables are still
        // in TEXT even with the /jumptablerdata flag set. It's a frustration, Microsoft.

        if ( mode186 && ( ( _b0 & 0xf0 ) == 0x60 || _b0 == 0xc0 || _b0 == 0xc1 || _b0 == 0xc8 || _b0 == 0xc9 ) )
        {
            op_186( start );
            continue;
        }

        switch( _b0 )
        {
            case 0x00: case 0x01: case 0x02: case 0x03: case 0x08: case 0x09: case 0x0a: case 0x0b:  // add, or, adc, sbb, and, sub, xor, cmp
            case 0x10: case 0x11: case 0x12: case 0x13: case 0x18: case 0x19: case 0x1a: case 0x1b:
            case 0x20: case 0x21: case 0x22: case 0x23: case 0x28: case 0x29: case 0x2a: case 0x2b:
            case 0x30: case 0x31: case 0x32: case 0x33: case 0x38: case 0x39: case 0x3a: case 0x3b:
            {
                _bc = 2;
                uint8_t math = ( _b0 >> 3 ) & 7;
                // register 3; reg, mem 9+EA; mem, reg 16+EA, except cmp 9+EA
                AddMemCycles( ( toreg() || 7 == math ) ? 6 : 13 );
                if ( isword() )
                {
                    uint16_t src;
                    uint16_t * pdst = get_op_args16( src );
                    do_math16( math, pdst, src );
                }
                else
                {
                    uint8_t src;
                    uint8_t * pdst = get_op_args8( src );
                    do_math8( math, pdst, src );
                }
                break;
            }
            case 0x04: case 0x05: case 0x0c: case 0x0d: case 0x14: case 0x15: case 0x1c: case 0x1d: // add al, immed8. add ax, immed16. etc.
            case 0x24: case 0x25: case 0x2c: case 0x2d: case 0x34: case 0x35: case 0x3c: case 0x3d:
            {
                uint8_t math = ( _b0 >> 3 ) & 7;
                if ( isword() )
                {
                    do_math16( math, &ax, b12() );
                    _bc += 2;
                }
                else
                {
                    do_math8( math, get_preg8( 0 ), _b1 );
                    _bc++;
                }
                break;
            }
            case 0x06: { push( es ); break; } // push es
            case 0x07: { es = pop(); break; } // pop es
            case 0x0e: { push( cs ); break; } // push cs
#if I8086_UNDOCUMENTED
            case 0x0f: { cs = pop(); break; } // pop cs
#endif
            case 0x16: { push( ss ); break; } // push ss
            case 0x17: { ss = pop(); break; } // pop ss
            case 0x1e: { push( ds ); break; } // push ds
            case 0x1f: { ds = pop(); break; } // pop ds
            case 0x26: { prefix_segment_override = 0; fetch_ip = ++ip; goto _prefix_set; } // es segment override
            case 0x27: { op_daa(); break; } // daa
            case 0x2e: { prefix_segment_override = 1; fetch_ip = ++ip; goto _prefix_set; } // cs segment override
            case 0x2f: { op_das(); break; } // das
            case 0x36: { prefix_segment_override = 2; fetch_ip = ++ip; goto _prefix_set; } // ss segment override
            case 0x37: { op_aaa(); break; } // aaa. ascii adjust after addition
            case 0x3e: { prefix_segment_override = 3; fetch_ip = ++ip; goto _prefix_set; } // ds segment override
            case 0x3f: { op_aas(); break; } // aas. ascii adjust al after subtraction
            case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47: // inc ax..di
            {
                uint16_t *pval = get_preg16( _b0 & 7 );
                *pval = op_inc16( *pval );
                ip = fetch_ip + 1;
                continue;
            }
            case 0x48: case 0x49: case 0x4a: case 0x4b: case 0x4c: case 0x4d: case 0x4e: case 0x4f: // dec ax..di
            {
                uint16_t *pval = get_preg16( _b0 & 7 );
                *pval = op_dec16( *pval );
                ip = fetch_ip + 1;
                continue;
            }
            case 0x50: case 0x51: case 0x52: case 0x53: case 0x55: case 0x56: case 0x57: // push
            case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f: // pop
            {
                uint16_t * preg = get_preg16( _b0 & 7 );
                if ( _b0 <= 0x57 )
                    push( *preg );
                else
                    *preg = pop();
                ip = fetch_ip + 1;
                continue;
            }
            case 0x54: // push sp
            {
                push( sp - 2 );
                ip = fetch_ip + 1;
                continue;
            }
#if I8086_UNDOCUMENTED
            #define JCC_CASE( n ) case 0x60 + n: case 0x70 + n
#else
            #define JCC_CASE( n ) case 0x70 + n
#endif
            // a case per condition, so each jump is predicted separately
            #define JCC( condition ) \
            { \
                if ( condition ) { ip += ( 2 + (int16_t) (int8_t) _b1 ); AddCycles( 12 ); } \
                else ip = fetch_ip + 2; \
                continue; \
            }
            JCC_CASE( 0x0 ): JCC( fOverflow )                               // jo                o = overflow
            JCC_CASE( 0x1 ): JCC( !fOverflow )                              // jno               n = not
            JCC_CASE( 0x2 ): JCC( fCarry )                                  // jb / jnae / jc    b = below, ae = above or equal, c = carry
            JCC_CASE( 0x3 ): JCC( !fCarry )                                 // jnb / jae / jnc
            JCC_CASE( 0x4 ): JCC( fZero )                                   // je / jz           e = equal, z = zero
            JCC_CASE( 0x5 ): JCC( !fZero )                                  // jne / jnz
            JCC_CASE( 0x6 ): JCC( fCarry || fZero )                         // jbe / jna         be = below or equal, na = not above
            JCC_CASE( 0x7 ): JCC( !fCarry && !fZero )                       // jnbe / ja
            JCC_CASE( 0x8 ): JCC( fSign )                                   // js                s = signed
            JCC_CASE( 0x9 ): JCC( !fSign )                                  // jns
            JCC_CASE( 0xa ): JCC( fParityEven )                             // jp / jpe          p / pe = parity even
            JCC_CASE( 0xb ): JCC( !fParityEven )                            // jnp / jpo         po = parity odd
            JCC_CASE( 0xc ): JCC( fSign != fOverflow )                      // jl / jnge         l = less than, nge = not greater than or equal
            JCC_CASE( 0xd ): JCC( fSign == fOverflow )                      // jnl / jge
            JCC_CASE( 0xe ): JCC( fZero || ( fSign != fOverflow ) )         // jle / jng         le = less than or equal, ng = not greather than
            JCC_CASE( 0xf ): JCC( !fZero && ( fSign == fOverflow ) )        // jnle / jg
            #undef JCC
            #undef JCC_CASE
            case 0x80: case 0x81: case 0x82: case 0x83: // math: reg8/mem8, imm8; reg16/mem16, imm16; reg16/mem16, imm8
            {
                uint8_t math = get_reg(); // the reg field is the math operator, not a register
                AddMemCycles( 7 == math ? 6 : 13 ); // register 4; mem, imm 17+EA, except cmp 10+EA
                _bc = 2; // get_rm_ptr advances past the displacement to the immediate
                if ( isword() )
                {
                    uint16_t * pdst = get_rm_ptr16();
                    uint16_t rhs;
                    if ( 0x83 == _b0 )
                        rhs = (int8_t) _pcode[ _bc++ ]; // sign extend imm8
                    else
                    {
                        rhs = read_iword( _pcode + _bc );
                        _bc += 2;
                    }
                    do_math16( math, pdst, rhs );
                }
                else
                {
                    uint8_t * pdst = get_rm_ptr8();
                    do_math8( math, pdst, _pcode[ _bc++ ] );
                }
                break;
            }
            case 0x84: // test reg8/mem8, reg8
            {
                _bc++;
                AddMemCycles( 6 );
                uint8_t src;
                uint8_t * pleft = get_op_args8( src );
                op_and8( read_byte( pleft ), src );
                break;
            }
            case 0x85: // test reg16/mem16, reg16
            {
                _bc++;
                AddMemCycles( 6 );
                uint16_t src;
                uint16_t * pleft = get_op_args16( src );
                op_and16( read_word( pleft ), src );
                break;
            }
            case 0x86: // xchg reg8, reg8/mem8
            {
                AddMemCycles( 13 );
                uint8_t * reg = get_preg8( get_reg() ), * dst = get_rm_ptr8();
                uint8_t value = read_byte( dst );
                write_byte( dst, *reg );
                *reg = value;
                _bc++;
                break;
            }
            case 0x87: // xchg reg16, reg16/mem16
            {
                AddMemCycles( 13 );
                {
                    uint16_t * preg = get_preg16( get_reg() );
                    uint16_t * prm = get_rm_ptr16();
                    uint16_t tmp = *preg;
                    *preg = read_word( prm );
                    write_word( prm, tmp );
                }
                _bc++;
                break;
            }
            case 0x88: // mov reg8/mem8, reg8
            {
                _bc++;
                AddMemCycles( 7 );
                uint8_t src;
                uint8_t * pdst = get_op_args8( src );
                write_byte( pdst, src );
                break;
            }
            case 0x89: // mov reg16/mem16, reg16
            {
                _bc++;
                AddMemCycles( 7 );
                uint16_t src;
                uint16_t * pdst = get_op_args16( src );
                write_word( pdst, src );
                break;
            }
            case 0x8a: // mov reg8, r/m8
            {
                _bc++;
                AddMemCycles( 6 );
                * get_preg8( get_reg() ) = read_byte( get_rm_ptr8() );
                break;
            }
            case 0x8b: // mov reg16, r/m16
            {
                _bc++;
                AddMemCycles( 6 );
                * get_preg16( get_reg() ) = read_word( get_rm_ptr16() );
                break;
            }
            case 0x8c: // mov reg16/m16, sreg
            {
                _bc++;
                AddMemCycles( 7 );
                write_word( get_rm_ptr16(), * seg_reg( get_reg() & 3 ) ); // the 8086 only checks the lower 2 bits of reg. 0x8c is even, but it's a word instruction not byte
                break;
            }
            case 0x8d: { _bc++; * get_preg16( get_reg() ) = get_rm_ea(); AddDisplacementCycles(); break; } // lea reg16, mem16
            case 0x8e: // mov sreg, reg16/mem16
            {
                _bc++;
                AddMemCycles( 6 );
                * seg_reg( get_reg() & 3 ) = read_word( get_rm_ptr16() ); // the 8086 only checks the lower 2 bits of reg
                break;
            }
            case 0x8f: // pop reg16/mem16
            {
                AddMemCycles( 9 );
                write_word( get_rm_ptr16(), pop() );
                _bc++;
                break;
            }
            case 0x90: case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: // nop + xchg ax, cx/dx/bx/sp/bp/si/di
            {
                swap( ax, * get_preg16( _b0 & 7 ) );
                ip = fetch_ip + 1;
                continue;
            }
            case 0x98: { set_ah( ( al() & 0x80 ) ? 0xff : 0 ); break; } // cbw -- covert byte in al to word in ax. sign extend
            case 0x99: { dx = ( ax & 0x8000 ) ? 0xffff : 0; break; } // cwd -- convert word in ax to to double-word in dx:ax. sign extend
            case 0x9a: // call far proc
            {
                push( cs );
                push( ip + 5 );
                ip = b12();
                cs = b34();
                continue;
            }
            case 0x9b: // WAIT
                if ( fpu.enabled )
                {
#ifdef I8086_TRACK_CYCLES
                    if ( cycles < fpu_ready ) cycles = fpu_ready;
#endif
                    // With 8087 interrupts disabled, a pending request still interrupts a waiting CPU.
                    if ( fpu.update_interrupt( true ) )
                        request_fpu_interrupt( 0 );
                }
                break;
            case 0x9c: { materializeFlags(); push( flags ); break; } // pushf
            case 0x9d: { flags = pop(); unmaterializeFlags(); break; } // popf
            case 0x9e: { op_sahf(); break; } // sahf -- stores a subset of flags from ah
            case 0x9f: { op_lahf(); break; } // lahf -- loads a subset of flags to ah
            case 0xa0: // mov al, mem8
            {
                set_al( mbyte( get_seg_value(), b12() ) );
                _bc += 2;
                break;
            }
            case 0xa1: // mov ax, mem16
            {
                // one byte at a time for segment wrapping
                uint16_t seg = get_seg_value();
                uint16_t off = b12();
                ax = ( (uint16_t) mbyte( seg, off + 1 ) << 8 ) | (uint16_t) mbyte( seg, off );
                _bc += 2;
                break;
            }
            case 0xa2: // mov mem8, al
            {
                setmbyte( get_seg_value(), b12(), al() );
                _bc += 2;
                break;
            }
            case 0xa3: // mov mem16, ax
            {
                // one byte at a time for segment wrapping
                uint16_t seg = get_seg_value();
                uint16_t off = b12();
                setmbyte( seg, off + 1, ah() );
                setmbyte( seg, off, al() );
                _bc += 2;
                break;
            }
            case 0xa4: // movs dst-str8, src-str8.  movsb
            {
                if ( 0xff != prefix_repeat_opcode ) // f3 is legal, but f2 is used here in ms-dos link.exe v2.0
                {
                    RemoveOpcodeCycles(); // undo the flat per-opcode cost; rep's cost is the prefix byte's 9 plus 17/rep
                    while ( 0 != cx )
                    {
                        AddCycles( 17 );
                        op_movs8();
                        cx--;
                    }
                }
                else
                    op_movs8();
                break;
            }
            case 0xa5: // movs dest-str16, src-str16.  movsw
            {
                if ( 0xff != prefix_repeat_opcode ) // f3 is legal, but f2 is used here in ms-dos link.exe v2.0
                {
                    RemoveOpcodeCycles(); // undo the flat per-opcode cost; rep's cost is the prefix byte's 9 plus 17/rep
                    while ( 0 != cx )
                    {
                        AddCycles( 17 );
                        op_movs16();
                        cx--;
                    }
                }
                else
                    op_movs16();
                break;
            }
            case 0xa6: // cmps m8, m8. cmpsb
            {
                if ( 0xff != prefix_repeat_opcode )
                {
                    RemoveOpcodeCycles(); // undo the flat per-opcode cost; rep's cost is the prefix byte's 9 plus 22/rep
                    while ( 0 != cx )
                    {
                        AddCycles( 22 );
                        op_cmps8();
                        cx--;
                        if ( (  fZero && ( 0xf2 == prefix_repeat_opcode ) ) ||
                             ( !fZero && ( 0xf3 == prefix_repeat_opcode ) ) )
                            break;
                    }
                }
                else
                    op_cmps8();
                break;
            }
            case 0xa7: // cmps dest-str16, src-str16. cmpsw
            {
                if ( 0xff != prefix_repeat_opcode )
                {
                    RemoveOpcodeCycles(); // undo the flat per-opcode cost; rep's cost is the prefix byte's 9 plus 22/rep
                    while ( 0 != cx )
                    {
                        AddCycles( 22 );
                        op_cmps16();
                        cx--;
                        if ( (  fZero && ( 0xf2 == prefix_repeat_opcode ) ) ||
                             ( !fZero && ( 0xf3 == prefix_repeat_opcode ) ) )
                            break;
                    }
                }
                else
                    op_cmps16();
                break;
            }
            case 0xa8: { _bc++; op_and8( al(), _b1 ); break; } // test al, immed8
            case 0xa9: // test ax, immed16
            {
                _bc += 2;
                op_and16( ax, b12() );
                break;
            }
            case 0xaa: // stos8 -- fill bytes with al. stosb
            {
                if ( 0xff != prefix_repeat_opcode ) // f3 is legal, but f2 is used here in ms-dos link.exe v2.0
                {
                    RemoveOpcodeCycles(); // undo the flat per-opcode cost; rep's cost is the prefix byte's 9 plus 10/rep
                    while ( 0 != cx )
                    {
                        AddCycles( 10 );
                        op_sto8();
                        cx--;
                    }
                }
                else
                    op_sto8();
                break;
            }
            case 0xab: // stos16 -- fill words with ax. stosw
            {
                if ( 0xff != prefix_repeat_opcode ) // f3 is legal, but f2 is used here in ms-dos link.exe v2.0
                {
                    RemoveOpcodeCycles(); // undo the flat per-opcode cost; rep's cost is the prefix byte's 9 plus 10/rep
                    while ( 0 != cx )
                    {
                        AddCycles( 10 );
                        op_sto16();
                        cx--;
                    }
                }
                else
                    op_sto16();
                break;
            }
            case 0xac: // lods8 src-str8. lodsb
            {
                if ( 0xff != prefix_repeat_opcode ) // f3 is odd but supported. f2 here is illegal but used
                {
                    RemoveOpcodeCycles(); // undo the flat per-opcode cost; rep's cost is the prefix byte's 9 plus 13/rep
                    while ( 0 != cx )
                    {
                        AddCycles( 13 );
                        op_lods8();
                        cx--;
                    }
                }
                else
                    op_lods8();
                break;
            }
            case 0xad: // lods16 src-str16. lodsw
            {
                if ( 0xff != prefix_repeat_opcode ) // f3 is odd but supported. f2 here is illegal but used
                {
                    RemoveOpcodeCycles(); // undo the flat per-opcode cost; rep's cost is the prefix byte's 9 plus 13/rep
                    while ( 0 != cx )
                    {
                        AddCycles( 13 );
                        op_lods16();
                        cx--;
                    }
                }
                else
                    op_lods16();
                break;
            }
            case 0xae: // scas8 compare al with byte at es:di. scasb
            {
                if ( 0xff != prefix_repeat_opcode )
                {
                    RemoveOpcodeCycles(); // undo the flat per-opcode cost; rep's cost is the prefix byte's 9 plus 15/rep
                    while ( 0 != cx )
                    {
                        AddCycles( 15 );
                        op_scas8();
                        cx--;
                        if ( (  fZero && ( 0xf2 == prefix_repeat_opcode ) ) ||
                             ( !fZero && ( 0xf3 == prefix_repeat_opcode ) ) )
                            break;
                    }
                }
                else
                    op_scas8();
                break;
            }
            case 0xaf: // scas16 compare ax with word at es:di. scasw
            {
                if ( 0xff != prefix_repeat_opcode )
                {
                    RemoveOpcodeCycles(); // undo the flat per-opcode cost; rep's cost is the prefix byte's 9 plus 15/rep
                    while ( 0 != cx )
                    {
                        AddCycles( 15 );
                        op_scas16();
                        cx--;
                        if ( (  fZero && ( 0xf2 == prefix_repeat_opcode ) ) ||
                             ( !fZero && ( 0xf3 == prefix_repeat_opcode ) ) )
                            break;
                    }
                }
                else
                    op_scas16();
                break;
            }
            case 0xb0: case 0xb1: case 0xb2: case 0xb3: case 0xb4: case 0xb5: case 0xb6: case 0xb7: // mov r8, immed
            {
                * get_preg8( _b0 & 7 ) = _b1;
                ip = fetch_ip + 2;
                continue;
            }
            case 0xb8: case 0xb9: case 0xba: case 0xbb: case 0xbc: case 0xbd: case 0xbe: case 0xbf: // mov r16, immed
            {
                * get_preg16( _b0 & 7 ) = b12();
                ip = fetch_ip + 3;
                continue;
            }
#if I8086_UNDOCUMENTED
            case 0xc0:
#endif
            case 0xc2: { ip = pop(); sp += b12(); continue; } // ret immed16 intrasegment
#if I8086_UNDOCUMENTED
            case 0xc1:
#endif
            case 0xc3: { ip = pop(); continue; } // ret intrasegment
            case 0xc4: // les reg16, [mem16]
            {
                _bc++;
                uint16_t * preg = get_preg16( get_reg() );
                uint16_t * pvalue = get_rm_ptr16();
                *preg = read_word( pvalue );
                pvalue = add_two_wrap( pvalue );
                es = read_word( pvalue );
                break;
            }
            case 0xc5: // lds reg16, [mem16]
            {
                _bc++;
                uint16_t * preg = get_preg16( get_reg() );
                uint16_t * pvalue = get_rm_ptr16();
                *preg = read_word( pvalue );
                pvalue = add_two_wrap( pvalue );
                ds = read_word( pvalue );
                break;
            }
            case 0xc6: // mov mem8, immed8
            {
                // reg != 0 is undefined for the 8086
                _bc++;
                uint8_t * pdst = get_rm_ptr8();
                write_byte( pdst, _pcode[ _bc ] );
                _bc++;
                break;
            }
            case 0xc7: // mov mem16, immed16
            {
                // reg != 0 is undefined for the 8086
                _bc++;
                uint16_t * pdst = get_rm_ptr16();
                write_word( pdst, read_iword( & _pcode[ _bc ] ) );
                _bc += 2;
                break;
            }
#if I8086_UNDOCUMENTED
            case 0xc8:
#endif
            case 0xca: { ip = pop(); cs = pop(); sp += b12(); continue; } // retf immed16
#if I8086_UNDOCUMENTED
            case 0xc9:
#endif
            case 0xcb: { ip = pop(); cs = pop(); continue; } // retf
            case 0xcc:  // int3
            {
                op_interrupt( 3, 1 );
                fIgnoreTrap = true; // don't trap after an int3
                continue;
            }
            case 0xcd: // int
            {
                if ( fSyscallEnabled && ( i8086_interrupt_syscall == _b1 ) && ( flatten( cs, ip ) < 0x1000 ) ) // int 0x69 from ntvdm
                {
                    uint16_t old_ip = ip;
                    uint16_t old_cs = cs;

                    i8086_invoke_syscall( _pcode[ 2 ] ); // grab the real interrupt to invoke

                    // if ip or cs changed, it's likely the interrupt loaded or ended an app via int21 4b execute program or int21 4c exit app
                    // the ip/cs now point to the new app or old parent app.

                    if ( old_ip != ip || old_cs != cs )
                    {
                        tracer.Trace( "after a syscall, old cs::ip %02x::%02x. new cs::ip %02x::%02x.\n", old_cs, old_ip, cs, ip );
                        continue;
                    }

                    reset_disassembler(); // i8086_interrupt_syscall (0x69) from ntvdm is a 3-byte instruction, not 2
                    _bc += 2;
                    break;
                }

                op_interrupt( _b1, 2 );
                continue;
            }
            case 0xce: // into
            {
                if ( fOverflow )
                {
                    AddCycles( 49 ); // 53 when taken
                    op_interrupt( 4, 1 ); // overflow
                    continue;
                }
                break;
            }
            case 0xcf: // iret
            {
                bool previousTrap = fTrap;
                ip = pop();
                cs = pop();
                flags = pop();
                unmaterializeFlags();

                if ( fTrap )
                {
                    trap_set();
                    if ( !previousTrap )  // don't trap if it's just now set until after the next instruction
                        fIgnoreTrap = true;
                }
                continue;
            }
            case 0xd0: // bit shift reg8/mem8, 1
            {
                _bc++;
                AddMemCycles( 13 );
                uint8_t *pval = get_rm_ptr8();
                op_rotate8( pval, get_reg(), 1 );
                break;
            }
            case 0xd1: // bit shift reg16/mem16, 1
            {
                _bc++;
                AddMemCycles( 13 );
                uint16_t *pval = get_rm_ptr16();
                op_rotate16( pval, get_reg(), 1 );
                break;
            }
            case 0xd2: // bit shift reg8/mem8, cl
            {
                _bc++;
                AddMemCycles( 12 );
                uint8_t *pval = get_rm_ptr8();
                uint8_t amount = mode186 ? cl() & 31 : cl();
                AddCycles( 4 * amount );
                op_rotate8( pval, get_reg(), amount );
                break;
            }
            case 0xd3: // bit shift reg16/mem16, cl
            {
                _bc++;
                AddMemCycles( 12 );
                uint16_t *pval = get_rm_ptr16();
                uint8_t amount = mode186 ? cl() & 31 : cl();
                AddCycles( 4 * amount );
                if ( !mode186 || amount ) op_rotate16( pval, get_reg(), amount );
                break;
            }
            case 0xd4: // aam
            {
                _bc++;
                if ( 0 != _b1 )
                {
                    uint8_t tempal = al();
                    set_ah( tempal / _b1 );
                    set_al( tempal % _b1 );
                    set_PSZ8( al() );
                }
                else
                {
                    set_PSZ8( 0 ); // hardware does this per ProcessorTests
                    op_interrupt( 0, _bc );
                    continue;
                }
                break;
            }
            case 0xd5: // aad
            {
                set_al( ( al() + ( ah() * _b1 ) ) & 0xff );
                set_ah( 0 );
                set_PSZ8( al() );
                _bc++;
                break;
            }
#if I8086_UNDOCUMENTED
            case 0xd6: { set_al( fCarry ? 0xff : 0 ); break; } // salc ( IP protection scheme?)
#endif
            case 0xd7: // xlat
            {
                set_al( mbyte( get_seg_value(), bx + al() ) );
                break;
            }
            case 0xd8: case 0xd9: case 0xda: case 0xdb: case 0xdc: case 0xdd: case 0xde: case 0xdf:  // esc (8087 instructions)
            {
                _bc++;
                if ( fpu.enabled )
                    execute_8087();
                else
                {
                    AddMemCycles( 6 ); // register 2; memory 8+EA
                    if ( isword() )
                        get_rm_ptr16();
                    else
                        get_rm_ptr8();
                }
                break;
            }
            case 0xe0: // loopne/loopnz short-label
            {
                cx--;
                if ( 0 != cx && !fZero )
                {
                    AddCycles( 14 );
                    ip += ( 2 + (int16_t) (int8_t) _b1 );
                    continue;
                }
                _bc++;
                break;
            }
            case 0xe1: // loope/loopz short-label
            {
                cx--;
                if ( 0 != cx && fZero )
                {
                    AddCycles( 12 );
                    ip += ( 2 + (int16_t) (int8_t) _b1 );
                    continue;
                }
                _bc++;
                break;
            }
            case 0xe2: // loop short-label
            {
                cx--;
                if ( 0 != cx )
                {
                    AddCycles( 12 );
                    ip += ( 2 + (int16_t) (int8_t) _b1 );
                    continue;
                }
                _bc++;
                break;
            }
            case 0xe3: // jcxz rel8  jump if cx is 0
            {
                if ( 0 == cx )
                {
                    AddCycles( 12 );
                    ip += ( 2 + (int16_t) (int8_t) _b1 );
                    continue;
                }
                _bc++;
                break;
            }
            case 0xe4: { set_al( i8086_invoke_in_byte( _b1 ) ); _bc++; break; } // in al, immed8
            case 0xe5: { ax = i8086_invoke_in_word( _b1 ); _bc++; break; } // in ax, immed8
            case 0xe6: { i8086_invoke_out_byte( _b1, al() ); _bc++; break; } // out al, immed8
            case 0xe7: { i8086_invoke_out_word( _b1, ax ); _bc++; break; } // out ax, immed8
            case 0xe8: // call rel16
            {
                uint16_t return_address = ip + 3;
                push( return_address );
                ip = return_address + b12();
                continue;
            }
            case 0xe9: { ip += ( 3 + (int16_t) b12() ); continue; } // jmp near
            case 0xea: { ip = b12(); cs = b34(); continue; } // jmp far
            case 0xeb: { ip += ( 2 + (int16_t) (int8_t) _b1 ); continue; } // jmp short i8
            case 0xec: { set_al( i8086_invoke_in_byte( dx ) ); break; } // in al, dx
            case 0xed: { ax = i8086_invoke_in_word( dx ); break; } // in ax, dx
            case 0xee: { i8086_invoke_out_byte( dx, al() ); break; } // out al, dx
            case 0xef: { i8086_invoke_out_word( dx, ax ); break; } // out ax, dx
            case 0xf0: { break; } // lock prefix. ignore since interrupts won't happen
            case 0xf2: // repne/repnz -- fall through to the f3 code
            case 0xf3: { prefix_repeat_opcode = _b0; fetch_ip = ++ip; goto _prefix_set; } // rep/repe/repz
            case 0xf4: { i8086_invoke_halt(); goto _all_done; } // hlt
            case 0xf5: { fCarry = !fCarry; break; } //cmc
            case 0xf6: // test/UNUSED/not/neg/mul/imul/div/idiv r/m8
            {
                if ( op_f6() )
                {
                    op_interrupt( 0, _bc ); // divide by 0
                    continue;
                }
                break;
            }
            case 0xf7: // test/UNUSED/not/neg/mul/imul/div/idiv r/m16
            {
                if ( op_f7() )
                {
                    op_interrupt( 0, _bc ); // divide by 0
                    continue;
                }
                break;
            }
            case 0xf8: { fCarry = false; break; } // clc
            case 0xf9: { fCarry = true; break; } // stc
            case 0xfa: { fInterrupt = false; break; } // cli
            case 0xfb: { fInterrupt = true; break; } // sti
            case 0xfc: { fDirection = false; break; } // cld
            case 0xfd: { fDirection = true; break; } // std
            case 0xfe: // inc/dec reg8/mem8
            {
                _bc++;
                AddMemCycles( 12 );
                uint8_t * pdst = get_rm_ptr8();

                if ( 0 == get_reg() ) // inc
                    write_byte( pdst, op_inc8( read_byte( pdst ) ) );
                else
                    write_byte( pdst, op_dec8( read_byte( pdst ) ) );
                break;
            }
            case 0xff: { if ( op_ff() ) continue; break; } // many
            default:
                unhandled_instruction();
        } //switch

        ip += _bc;
    } //for

_all_done:
    // Carry only unfinished work across slices, including single-step mode.
    fpu_ready = fpu_ready > cycles ? fpu_ready - cycles : 0;
    fpu_interrupt_due = fpu_interrupt_due > cycles ? fpu_interrupt_due - cycles : 0;
    return cycles;
} //emulate

not_inlined uint16_t * i8086::add_two_wrap( uint16_t * p )
{
    // _effective_offset must always advance by 2 (with wraparound) to track the true
    // offset of the word p now points at -- read_word/write_word rely on it being
    // accurate to detect their own wrap case. Compute the offset-wrap condition from
    // the old value first, since it reflects where p started, not where it ends up.
    bool offset_wraps = ( 0xfffe == _effective_offset || 0xffff == _effective_offset );
    _effective_offset += 2;

    p = (uint16_t *) ( (uint8_t *) p + 2 );
    uint8_t * beyond = memory + 1024 * 1024;

    if ( offset_wraps ) // check this first because the segment may also cross 1MB
    {
        tracer.Trace( "_effective_offset in add_two_wrap wrapped to %04x, p start is %p\n", _effective_offset, p );
        p = (uint16_t *) ( memory + ( ( (uint8_t *) p - memory - 65536 ) & 0xfffff ) );
    }
    else if ( (uint8_t *) p == beyond )
    {
        tracer.Trace( "wrapped back to start of memory in add_two_wrap\n" );
        p = (uint16_t *) memory;
    }
    else if ( (uint8_t *) p == ( beyond + 1 ) )
    {
        tracer.Trace( "wrapped back to start of memory plus one in add_two_wrap\n" );
        p = (uint16_t *) ( memory + 1 );
    }

    return p;
} //add_two_wrap

not_inlined uint8_t * i8086::fetch_wrapped()
{
    for ( uint16_t i = 0; i < _countof( _wrap_scratch ); i++ )
        _wrap_scratch[ i ] = mbyte( cs, ip + i ); // ip+i wraps via uint16_t arithmetic
    return _wrap_scratch;
} //fetch_wrapped
