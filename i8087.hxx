// Optional DOS math coprocessor. Arithmetic uses the portable x87.hxx, kept identical
// to the copy in davidly/x64os. The instruction and real-mode state handling is local to NTVDM.
#pragma once
// Plain inline: forcing all of x87.hxx into the interpreter exhausts memory on some build hosts.
#define X87_EXT80_FORCEINLINE inline
#include "x87.hxx"

class i8087
{
    using Real = x87::ext80;
    enum : uint16_t { C0 = 0x100, C1 = 0x200, C2 = 0x400, C3 = 0x4000, CC = C0 | C1 | C2 | C3 };
    // Status IR (interrupt request), control IEM (interrupt-enable mask) and IC (infinity control).
    enum : uint16_t { IR = 0x80, IEM = 0x80, IC = 0x1000, BEFORE = Real::SW_IE | Real::SW_DE | Real::SW_ZE };
    Real regs[8];
    uint16_t control, status, tags;
    unsigned top;
    uint32_t instruction, operand;
    uint16_t opcode;

    // Stores of one instruction, held until its exceptions are known. An unmasked
    // exception detected before execution (or an unmasked overflow or underflow
    // of a store) leaves memory unchanged.
    struct Pending
    {
        unsigned n = 0;
        uint16_t off[ 16 ];
        uint8_t value[ 16 ];
    };

    // Keep offsets 16-bit even within a ten-byte operand or a 94-byte save area.
    struct Memory
    {
        i8086 & cpu;
        uint16_t seg, off;
        Pending * pending = nullptr;

        uint64_t read( unsigned n, unsigned at = 0 ) const
        {
            uint64_t v = 0;
            for ( unsigned i = 0; i < n; ++i )
                v |= uint64_t( cpu.mbyte( seg, uint16_t( off + at + i ) ) ) << ( 8 * i );
            return v;
        }

        void write( uint64_t v, unsigned n, unsigned at = 0 ) const
        {
            for ( unsigned i = 0; i < n; ++i )
            {
                uint16_t o = uint16_t( off + at + i );
                if ( pending && pending->n < 16 )
                {
                    pending->off[ pending->n ] = o;
                    pending->value[ pending->n++ ] = uint8_t( v >> ( 8 * i ) );
                }
                else
                    cpu.setmbyte( seg, o, uint8_t( v >> ( 8 * i ) ) );
            }
        }

        Real extended( unsigned at = 0 ) const
        {
            uint16_t se = uint16_t( read( 2, at + 8 ) );
            return pack( se >> 15, se & 0x7fff, read( 8, at ) );
        }

        void store( Real v, unsigned at = 0 ) const
        {
            write( v.sig, 8, at );
            write( v.exp | ( v.sign << 15 ), 2, at + 8 );
        }
    };

    static Real pack( bool sign, int exponent, uint64_t significand )
    {
        Real x;
        x.sign = sign;
        x.exp = uint16_t( exponent );
        x.sig = significand;
        return x;
    }

    static Real indefinite() { return pack( true, 0x7fff, 0xc000000000000000ULL ); }
    unsigned physical( unsigned i ) const { return ( top + i ) & 7; }
    bool empty( unsigned i ) const { return ( ( tags >> ( 2 * physical( i ) ) ) & 3 ) == 3; }
    void free_reg( unsigned i ) { tags |= uint16_t( 3u << ( 2 * physical( i ) ) ); }

    Real raw_get( unsigned i )
    {
        if ( !empty( i ) )
            return regs[physical( i )];
        status = ( status & ~C1 ) | 0x41; // masked stack underflow
        return indefinite();
    }

    Real get( unsigned i )
    {
        Real v = raw_get( i );
        // A guest can supply arbitrary extended encodings via FLD or FRSTOR.
        // Preserve them for transfers, but reject missing integer bits in math.
        if ( v.exp && !( v.sig & Real::SIG_INT_BIT ) )
        {
            status |= Real::SW_IE;
            return indefinite();
        }
        if ( !v.exp && ( v.sig & Real::SIG_INT_BIT ) ) v.exp = 1;
        return v;
    }

    void put( unsigned i, Real v )
    {
        unsigned p = physical( i );
        regs[p] = v;
        unsigned tag = v.is_zero() ? 1 : ( !v.exp || v.exp == 0x7fff || !( v.sig >> 63 ) ) ? 2 : 0;
        tags = uint16_t( ( tags & ~( 3u << ( 2 * p ) ) ) | ( tag << ( 2 * p ) ) );
    }

    void push( Real v )
    {
        top = physical( 7 );
        if ( !empty( 0 ) )
        {
            status |= 0x41 | C1;
            v = indefinite();
        }
        put( 0, v );
    }

    void pop()
    {
        free_reg( 0 );
        top = physical( 1 );
    }

    uint16_t sw() const { return uint16_t( status | ( top << 11 ) ); }

    void save( Memory m, bool full )
    {
        m.write( control, 2 );
        m.write( sw(), 2, 2 );
        m.write( tags, 2, 4 );
        m.write( instruction, 2, 6 );
        m.write( ( ( instruction >> 4 ) & 0xf000 ) | opcode, 2, 8 );
        m.write( operand, 2, 10 );
        m.write( ( operand >> 4 ) & 0xf000, 2, 12 );
        if ( full )
        {
            for ( unsigned i = 0; i < 8; ++i )
                m.store( regs[physical( i )], 14 + 10 * i );
            init();
        }
        else
            control |= 0x3f;
    }

    void restore( Memory m, bool full )
    {
        control = uint16_t( m.read( 2 ) );
        status = uint16_t( m.read( 2, 2 ) );
        top = ( status >> 11 ) & 7;
        status &= ~0xb800; // TOP is separate and BUSY follows the live timing state
        tags = uint16_t( m.read( 2, 4 ) );
        instruction = uint32_t( m.read( 2, 6 ) | ( ( m.read( 2, 8 ) & 0xf000 ) << 4 ) );
        opcode = uint16_t( m.read( 2, 8 ) & 0x7ff );
        operand = uint32_t( m.read( 2, 10 ) | ( ( m.read( 2, 12 ) & 0xf000 ) << 4 ) );
        if ( full )
            for ( unsigned i = 0; i < 8; ++i )
                regs[physical( i )] = m.extended( 14 + 10 * i );
    }

    // Exact conversion of magnitude * 2^power to an extended register.
    static Real scaled( bool sign, uint64_t magnitude, int power = 0 )
    {
        if ( !magnitude ) return Real::make_zero( sign );
        int shift = x87::clz64( magnitude );
        int e = Real::EXP_BIAS + power + 63 - shift;
        if ( e <= -63 ) return Real::make_zero( sign );
        uint64_t sig = magnitude << shift;
        return e > 0 ? pack( sign, e, sig ) : pack( sign, 0, sig >> ( 1 - e ) );
    }

    static Real integer( uint64_t bits, unsigned n )
    {
        unsigned shift = 64 - n * 8;
        bits <<= shift;
        bool sign = ( bits >> 63 ) != 0;
        return scaled( sign, ( sign ? 0 - bits : bits ) >> shift );
    }

    // A denormal operand of arithmetic is reported through operand_denormal, because a NaN or invalid
    // operation takes precedence over the denormal exception. Arithmetic also gets signaling NaNs as
    // they are, so it can raise IE and choose between two NaNs.
    Real load_real( uint64_t bits, unsigned n, bool * operand_denormal = 0 )
    {
        int frac = n == 4 ? 23 : 52;
        int bias = n == 4 ? 127 : 1023;
        unsigned limit = 2 * bias + 1;
        bool sign = ( bits >> ( 8 * n - 1 ) ) != 0;
        int e = int( ( bits >> frac ) & limit );
        uint64_t mantissa = bits & ( ( 1ULL << frac ) - 1 );
        if ( e == int( limit ) )
        {
            if ( !mantissa ) return Real::make_inf( sign );
            if ( operand_denormal ) return pack( sign, 0x7fff, 0x8000000000000000ULL | ( mantissa << ( 63 - frac ) ) );
            if ( !( mantissa >> ( frac - 1 ) ) ) status |= Real::SW_IE;
            return pack( sign, 0x7fff, 0xc000000000000000ULL | ( mantissa << ( 63 - frac ) ) );
        }
        if ( e ) mantissa |= 1ULL << frac;
        else if ( mantissa )
        {
            if ( operand_denormal ) *operand_denormal = true;
            else status |= Real::SW_DE;
        }
        return scaled( sign, mantissa, ( e ? e : 1 ) - bias - frac );
    }

    unsigned rc() const { return ( control >> 10 ) & 3; }

    // Round the discarded bits once, directly from the extended significand.
    uint64_t rounded( Real x, int shift, unsigned mode )
    {
        if ( shift <= 0 ) return x.sig;
        uint64_t q = shift < 64 ? x.sig >> shift : 0;
        uint64_t rem = shift < 64 ? x.sig & ( ( 1ULL << shift ) - 1 ) : x.sig;
        if ( !rem ) return q;
        status |= Real::SW_PE;
        bool up = mode == ( x.sign ? 1u : 2u );
        if ( mode == 0 && shift <= 64 )
        {
            uint64_t half = 1ULL << ( shift - 1 );
            up = rem > half || ( rem == half && ( q & 1 ) );
        }
        if ( up ) status |= C1;
        return q + up;
    }

    uint64_t store_real( Real x, unsigned n )
    {
        int frac = n == 4 ? 23 : 52;
        int bias = n == 4 ? 127 : 1023;
        uint64_t sign = uint64_t( x.sign ) << ( 8 * n - 1 );
        uint64_t inf = uint64_t( 2 * bias + 1 ) << frac;
        if ( x.is_zero() ) return sign;
        if ( x.is_inf() ) return sign | inf;
        if ( x.is_nan() )
        {
            if ( x.is_snan() ) status |= Real::SW_IE;
            return sign | inf | ( 1ULL << ( frac - 1 ) ) | ( ( x.sig & Real::SIG_FRAC_MASK ) >> ( 63 - frac ) );
        }
        int e = ( x.exp ? x.exp : 1 ) - Real::EXP_BIAS + bias;
        int shift = 63 - frac + ( e <= 0 ? 1 - e : 0 );
        uint64_t q = rounded( x, shift, rc() );
        if ( e <= 0 )
        {
            if ( q < ( 1ULL << frac ) && ( shift >= 64 || ( x.sig << ( 64 - shift ) ) ) )
                status |= Real::SW_UE;
            return sign | q;
        }
        if ( e <= 2 * bias ) // otherwise the shift below wraps the exponent of a real8
        {
            uint64_t bits = ( uint64_t( e - 1 ) << frac ) + q;
            if ( bits < inf ) return sign | bits;
        }
        bool infinity = !rc() || rc() == ( x.sign ? 1u : 2u );
        status = ( status & ~C1 ) | Real::SW_OE | Real::SW_PE | ( infinity ? C1 : 0 );
        return sign | ( infinity ? inf : inf - 1 );
    }

    bool to_integer( Real x, uint64_t limit, uint64_t & magnitude )
    {
        int shift = Real::EXP_BIAS + 63 - x.exp;
        uint16_t before = status;
        if ( shift >= 0 )
        {
            magnitude = rounded( x, shift, rc() );
            if ( magnitude <= limit ) return true;
        }
        status = before | Real::SW_IE;
        return false;
    }

    void store_integer( Memory m, unsigned n )
    {
        Real x = get( 0 );
        uint64_t limit = 1ULL << ( 8 * n - 1 ), magnitude;
        if ( !to_integer( x, limit - !x.sign, magnitude ) )
            m.write( limit, n );
        else
            m.write( x.sign ? 0 - magnitude : magnitude, n );
    }

    void bcd( Memory m, bool store )
    {
        uint64_t value = 0;
        if ( !store )
        {
            for ( int i = 8; i >= 0; --i )
            {
                unsigned pair = unsigned( m.read( 1, i ) );
                value = value * 100 + ( pair >> 4 ) * 10 + ( pair & 15 );
            }
            push( scaled( ( m.read( 1, 9 ) & 128 ) != 0, value ) );
            return;
        }
        Real x = get( 0 );
        if ( to_integer( x, 999999999999999999ULL, value ) )
        {
            for ( int i = 0; i < 9; ++i )
            {
                m.write( ( value / 10 % 10 ) * 16 + value % 10, 1, i );
                value /= 100;
            }
            m.write( x.sign ? 128 : 0, 1, 9 );
        }
        else
        {
            m.write( 0xc000000000000000ULL, 8 );
            m.write( 0xffff, 2, 8 );
        }
        pop();
    }

    // The 8087 defaults to projective closure, with one unsigned infinity.
    bool projective() const { return !( control & IC ); }

    void compare( Real a, Real b, bool quiet = false )
    {
        const uint16_t codes[] = { 0, C0, C3, C0 | C2 | C3 };
        if ( projective() && !a.is_nan() && !b.is_nan() && ( a.is_inf() || b.is_inf() ) )
        {
            // Projective infinity cannot be compared, even with itself (table S-32).
            status = ( status & ~CC ) | codes[ 3 ] | Real::SW_IE;
            return;
        }
        unsigned result = Real::compare( a, b );
        status = ( status & ~CC ) | codes[result];
        if ( result == 3 && ( !quiet || a.is_snan() || b.is_snan() ) ) status |= Real::SW_IE;
        if ( result != 3 && ( a.is_denormal() || b.is_denormal() ) ) status |= Real::SW_DE;
    }

    void arithmetic( unsigned op, unsigned dest, Real rhs, bool drop, bool rhs_denormal = false )
    {
        Real lhs = get( dest );
        if ( rhs_denormal && !lhs.is_nan() && !rhs.is_nan() ) status |= Real::SW_DE;
        bool add_or_sub = op == 0 || op == 4 || op == 5;
        if ( add_or_sub && projective() && lhs.is_inf() && rhs.is_inf() )
        {
            // Two projective infinities have no defined sum or difference.
            status |= Real::SW_IE;
            put( dest, indefinite() );
        }
        else
        {
            // The result goes to a register, so unmasked overflow and underflow
            // store it with an adjusted exponent.
            Real::exponent_wrap_ref() = true;
            switch ( op )
            {
                case 0: put( dest, lhs + rhs ); break;
                case 1: put( dest, lhs * rhs ); break;
                case 2: case 3: compare( lhs, rhs ); break;
                case 4: put( dest, lhs - rhs ); break;
                case 5: put( dest, rhs - lhs ); break;
                case 6: put( dest, lhs / rhs ); break;
                case 7: put( dest, rhs / lhs ); break;
            }
            Real::exponent_wrap_ref() = false;
        }
        if ( drop || op == 3 ) pop();
    }

    void constant( unsigned i )
    {
        static const uint16_t exponents[] = { 0x3fff, 0x4000, 0x3fff, 0x4000, 0x3ffd, 0x3ffe, 0 };
        static const uint64_t significands[] = {
            0x8000000000000000ULL, 0xd49a784bcd1b8afeULL, 0xb8aa3b295c17f0bcULL, 0xc90fdaa22168c235ULL,
            0x9a209a84fbcff799ULL, 0xb17217f7d1cf79acULL, 0
        };
        uint64_t sig = significands[i];
        if ( i == 1 && rc() == 2 ) ++sig;
        if ( i >= 2 && i <= 5 && ( rc() & 1 ) ) --sig;
        push( pack( false, exponents[i], sig ) );
    }

    // A denormal or pseudo-denormal register operand. get() gives pseudo-denormals exponent 1 for math.
    bool denormal_operand( unsigned i ) const
    {
        if ( empty( i ) ) return false;
        const Real & v = regs[ physical( i ) ];
        return !v.exp && v.sig;
    }

    bool nan_operand( unsigned i ) const { return !empty( i ) && regs[ physical( i ) ].is_nan(); }

    void examine()
    {
        Real x = regs[top];
        status &= ~CC;
        if ( x.sign ) status |= C1;
        if ( empty( 0 ) ) status |= C3 | C0;
        else if ( x.exp == 0x7fff && !( x.sig >> 63 ) ) {} // pseudo-infinity and pseudo-NaN are unsupported
        else if ( x.is_zero() ) status |= C3;
        else if ( x.is_denormal() ) status |= C3 | C2;
        else if ( x.is_inf() ) status |= C2 | C0;
        else if ( x.is_nan() ) status |= C0;
        else if ( x.sig >> 63 ) status |= C2;
    }

    // Divide normalized significands, keeping the low quotient bits. Large
    // exponent differences require repeated FPREM instructions (C2 set).
    void remainder( Real a, Real b, bool nearest )
    {
        status &= ~CC;
        if ( a.is_nan() || b.is_nan() ) { put( 0, a + b ); return; }
        if ( a.is_inf() || b.is_zero() )
        {
            status |= Real::SW_IE;
            put( 0, indefinite() );
            return;
        }
        if ( a.is_denormal() || b.is_denormal() ) status |= Real::SW_DE;
        if ( a.is_zero() || b.is_inf() ) return;
        int sa = x87::clz64( a.sig ), sb = x87::clz64( b.sig );
        uint64_t r = a.sig << sa, divisor = b.sig << sb;
        int ea = ( a.exp ? a.exp : 1 ) - sa, eb = ( b.exp ? b.exp : 1 ) - sb;
        int d = ea - eb;
        if ( d < 0 )
        {
            if ( nearest && d == -1 && r > divisor )
            {
                put( 0, scaled( !a.sign, divisor - ( r - divisor ), ea - Real::EXP_BIAS - 63 ) );
                status |= C1;
            }
            return;
        }
        int steps = d < 64 ? d : 32 + ( d & 31 );
        unsigned q = 0;
        bool carry = false;
        for ( int i = 0; i <= steps; ++i )
        {
            q <<= 1;
            if ( carry || r >= divisor ) { r -= divisor; ++q; }
            if ( i != steps ) { carry = ( r >> 63 ) != 0; r <<= 1; }
        }
        if ( d >= 64 ) status |= C2;
        else
        {
            if ( nearest && ( r > divisor - r || ( r == divisor - r && ( q & 1 ) ) ) )
            {
                r = divisor - r;
                a.sign = !a.sign;
                ++q;
            }
            if ( q & 4 ) status |= C0;
            if ( q & 2 ) status |= C3;
            if ( q & 1 ) status |= C1;
        }
        put( 0, scaled( a.sign, r, ea - steps - Real::EXP_BIAS - 63 ) );
    }

    Real logarithm( Real x, Real y, bool plus_one )
    {
        if ( x.is_nan() || y.is_nan() ) return x + y;
        if ( x.sign && ( plus_one ? x.exp >= Real::EXP_BIAS : !x.is_zero() ) )
        {
            if ( !plus_one || x.exp != Real::EXP_BIAS || x.sig != Real::SIG_INT_BIT )
            {
                status |= Real::SW_IE;
                return indefinite();
            }
            x = Real::make_zero();
            plus_one = false;
        }
        if ( !plus_one && x.is_zero() )
        {
            if ( !y.is_zero() ) status |= Real::SW_ZE;
            return Real::make_inf( true ) * y;
        }
        if ( x.is_inf() ) return x * y;
        if ( plus_one && ( x.is_zero() || y.is_zero() || y.is_inf() ) ) return x * y;
        if ( plus_one )
        {
            if ( x.exp < 0x3ffd || ( x.exp == 0x3ffd && x.sig <= 0x95f619980c4336f7ULL ) )
                return Real::fyl2xp1_series( x, y );
            return Real::fyl2xp1_wide( x, y );
        }
        // Reduce before evaluating the logarithm so huge and tiny extended
        // values never have to pass through a host double.
        int shift = x87::clz64( x.sig );
        int e = ( x.exp ? x.exp : 1 ) - Real::EXP_BIAS - shift;
        x = pack( false, Real::EXP_BIAS, x.sig << shift );
        if ( x.sig > 0xb504f333f9de6484ULL ) { --x.exp; ++e; }
        Real delta = x - Real::make_one( false );
        Real result = integer( uint64_t( e ), 8 );
        if ( !delta.is_zero() )
            result += logarithm( delta, Real::make_one( false ), true );
        return result * y;
    }

    void special( unsigned op )
    {
        if ( op == 0xe5 ) { examine(); return; }
        if ( op >= 0xe8 && op <= 0xee ) { constant( op - 0xe8 ); return; }
        if ( op == 0xf6 || op == 0xf7 ) { top = physical( op == 0xf6 ? 7 : 1 ); return; }
        if ( op == 0xe0 || op == 0xe1 )
        {
            // FCHS and FABS only change the sign bit, whatever the encoding. An empty
            // register gives the indefinite unchanged.
            bool underflow = empty( 0 );
            Real r = raw_get( 0 );
            if ( !underflow ) r.sign = op == 0xe0 ? !r.sign : false;
            put( 0, r );
            return;
        }
        bool x_denormal = denormal_operand( 0 );
        Real x = get( 0 );
        if ( op == 0xe4 )
        {
            compare( x, Real::make_zero() );
            if ( x_denormal ) status |= Real::SW_DE;
            return;
        }
        if ( op == 0xfa )
        {
            if ( projective() && x.is_inf() ) { status |= Real::SW_IE; put( 0, indefinite() ); }
            else put( 0, Real::sqrt( x ) );
            if ( x_denormal ) status |= Real::SW_DE;
            return;
        }
        if ( op == 0xfc )
        {
            Real r = x.round_mode( control );
            if ( x.is_snan() ) status |= Real::SW_IE;
            if ( x_denormal ) status |= Real::SW_DE;
            if ( !x.is_nan() && Real::compare( r, x ) != 2 )
            {
                status |= Real::SW_PE;
                if ( Real::compare( r.abs(), x.abs() ) == 0 ) status |= C1;
            }
            put( 0, r );
            return;
        }
        Real::set_pc_bits( Real::CW_PC_64 );
        // Two-operand instructions also use ST1. A NaN operand takes precedence over a denormal one.
        bool binary = op == 0xf1 || op == 0xf3 || op == 0xf5 || op == 0xf8 || op == 0xf9 || op == 0xfd;
        if ( !binary ? x_denormal : ( ( x_denormal || denormal_operand( 1 ) ) && !x.is_nan() && !nan_operand( 1 ) ) )
            status |= Real::SW_DE;
        if ( ( op == 0xf2 || op == 0xf4 || op == 0xfb ) && !empty( 7 ) )
        {
            // FPTAN, FXTRACT and FSINCOS push a second result. On a full stack both are the indefinite.
            put( 0, indefinite() );
            push( indefinite() );
            return;
        }
        switch ( op )
        {
            case 0xf0: // F2XM1
                if ( x.is_inf() ) put( 0, x.sign ? Real::make_one( true ) : x );
                else if ( x.is_nan() ) put( 0, x + x );
                else if ( !x.is_zero() && ( x.exp < 0x3fff || ( x.exp == 0x3fff && x.sig == Real::SIG_INT_BIT ) ) )
                    put( 0, Real::f2xm1_series( x ) );
                break;
            case 0xf1: case 0xf9:
                put( 1, logarithm( x, get( 1 ), op == 0xf9 ) );
                pop();
                break;
            case 0xf3:
                {
                    Real y = get( 1 );
                    put( 1, ( x.is_nan() || y.is_nan() ) ? x + y : Real::atan2( y, x ) );
                }
                pop();
                break;
            case 0xf4: // FXTRACT
            {
                Real exponent = x;
                if ( x.is_zero() ) { status |= Real::SW_ZE; exponent = Real::make_inf( true ); }
                else if ( x.is_inf() ) exponent = Real::make_inf();
                else if ( x.is_nan() ) exponent = x = x + x; // quiets a signaling NaN, raising IE
                else
                {
                    int shift = x87::clz64( x.sig );
                    exponent = integer( uint64_t( ( x.exp ? x.exp : 1 ) - Real::EXP_BIAS - shift ), 8 );
                    x = pack( x.sign, Real::EXP_BIAS, x.sig << shift );
                }
                put( 0, exponent );
                push( x );
                break;
            }
            case 0xf5: case 0xf8: remainder( x, get( 1 ), op == 0xf5 ); break;
            case 0xfd: // FSCALE
            {
                Real y = get( 1 );
                if ( x.is_nan() || y.is_nan() ) { put( 0, x + y ); break; }
                if ( y.is_inf() )
                {
                    // 0 scaled by +infinity and infinity scaled by -infinity are invalid.
                    if ( y.sign ? x.is_inf() : x.is_zero() ) { status |= Real::SW_IE; put( 0, indefinite() ); }
                    else if ( !x.is_zero() && !x.is_inf() ) put( 0, y.sign ? Real::make_zero( x.sign ) : Real::make_inf( x.sign ) );
                    break;
                }
                int scale = y.exp < 0x3fff ? 0 : y.exp >= 0x400e ? 32768 : int( y.sig >> ( 0x403e - y.exp ) );
                put( 0, x.ldexp( y.sign ? -scale : scale ) );
                break;
            }
            case 0xf2: case 0xfb: case 0xfe: case 0xff:
                if ( !x.is_nan() && !x.is_inf() && x.exp >= 0x403e ) { status |= C2; break; }
                status &= ~C2;
                if ( x.is_nan() )
                {
                    // A quiet NaN result (IE for a signaling one), twice for FPTAN and FSINCOS. An empty
                    // stack gives the indefinite the same way.
                    x = x + x;
                    put( 0, x );
                    if ( op == 0xf2 || op == 0xfb ) push( x );
                    break;
                }
                if ( op == 0xf2 ) { put( 0, Real::tan( x ) ); push( Real::make_one( false ) ); }
                else if ( op == 0xff ) put( 0, Real::cos( x ) );
                else
                {
                    put( 0, Real::sin( x ) );
                    if ( op == 0xfb ) push( Real::cos( x ) );
                }
                break;
        }
    }

    bool memory_op( unsigned op, unsigned field, Memory m )
    {
        if ( !( op & 1 ) )
        {
            unsigned n = op == 0xde ? 2 : op == 0xdc ? 8 : 4;
            uint64_t bits = m.read( n );
            bool denormal = false;
            Real rhs = ( op & 2 ) ? integer( bits, n ) : load_real( bits, n, &denormal );
            arithmetic( field, 0, rhs, false, denormal );
            return true;
        }
        if ( op == 0xd9 || op == 0xdd )
        {
            unsigned n = op == 0xd9 ? 4 : 8;
            switch ( field )
            {
                case 0: push( load_real( m.read( n ), n ) ); break;
                case 2: case 3:
                    m.write( store_real( get( 0 ), n ), n );
                    if ( field == 3 ) pop();
                    break;
                default: return false;
            }
            return true;
        }
        unsigned n = op == 0xdb ? 4 : 2;
        switch ( field )
        {
            case 0: push( integer( m.read( n ), n ) ); break;
            case 2: case 3:
                store_integer( m, n );
                if ( field == 3 ) pop();
                break;
            case 4: case 6:
                if ( op != 0xdf ) return false;
                bcd( m, field == 6 );
                break;
            case 5: push( op == 0xdb ? m.extended() : integer( m.read( 8 ), 8 ) ); break;
            case 7:
                if ( op == 0xdb ) m.store( raw_get( 0 ) );
                else store_integer( m, 8 );
                pop();
                break;
            default: return false;
        }
        return true;
    }

    bool register_op( unsigned op, unsigned modrm, unsigned field, unsigned i )
    {
        if ( op == 0xd8 ) arithmetic( field, 0, get( i ), false );
        else if ( op == 0xde && modrm == 0xd9 ) { compare( get( 0 ), get( 1 ) ); pop(); pop(); }
        else if ( op == 0xda && modrm == 0xe9 ) { compare( get( 0 ), get( 1 ), true ); pop(); pop(); }
        else if ( op == 0xdc || op == 0xde )
        {
            if ( field == 2 || field == 3 ) { compare( get( 0 ), get( i ) ); if ( field == 3 || op == 0xde ) pop(); }
            else arithmetic( field >= 4 ? field ^ 1 : field, i, get( 0 ), op == 0xde );
        }
        else if ( op == 0xd9 && field == 0 ) push( raw_get( i ) );
        else if ( ( op == 0xdd || op == 0xdf ) && field == 0 )
        {
            free_reg( i );
            if ( op == 0xdf ) pop();
        }
        else if ( ( op == 0xd9 || op == 0xdd || op == 0xdf ) && field == 1 )
        {
            Real a = raw_get( 0 ), b = raw_get( i );
            put( 0, b );
            put( i, a );
        }
        else if ( ( ( op == 0xdd || op == 0xdf ) && field == 2 ) ||
                  ( ( op == 0xd9 || op == 0xdd || op == 0xdf ) && field == 3 ) )
        {
            put( i, raw_get( 0 ) );
            if ( field == 3 || op == 0xdf ) pop();
        }
        else if ( op == 0xdd && ( field == 4 || field == 5 ) )
        {
            compare( get( 0 ), get( i ), true );
            if ( field == 5 ) pop();
        }
        else if ( op == 0xd9 && ( modrm == 0xe0 || modrm == 0xe1 || modrm == 0xe4 || modrm == 0xe5 ||
                                   ( modrm >= 0xe8 && modrm != 0xef ) ) )
            special( modrm );
        else return false;
        return true;
    }

    bool int_output = false;

public:
    bool enabled = false;
    // Whether the last unmasked exception was detected after the computation
    // (overflow, underflow or precision) rather than before it.
    bool exception_after = false;

    // Table S-7: projective closure, nearest, 64 bits, interrupts disabled and
    // all exceptions masked. Later coprocessors use 0x037f.
    void init()
    {
        control = 0x03ff;
        tags = 0xffff;
        top = status = opcode = 0;
        instruction = operand = 0;
    }

    // Intel 8086 Family User's Manual, Numerics Supplement (July 1980),
    // table S-19. Typical clocks include ESC and average WAIT overhead,
    // excluding effective address calculation. Read operands before execution.
    unsigned clocks( i8086 & host, unsigned op, unsigned modrm, uint16_t seg, uint16_t offset ) const
    {
        unsigned t = table_clocks( host, op, modrm, seg, offset );
        // On an 8086 an odd-addressed operand takes two more 4-clock bus
        // cycles (one for word operands), from the S-19 transfer counts.
        if ( modrm < 0xc0 && ( offset & 1 ) )
        {
            unsigned field = ( modrm >> 3 ) & 7;
            bool word = op == 0xde || ( op == 0xdf && field == 0 ) || ( op == 0xd9 && field == 5 );
            t += word ? 4 : 8;
        }
        return t;
    }

    unsigned table_clocks( i8086 & host, unsigned op, unsigned modrm, uint16_t seg, uint16_t offset ) const
    {
        unsigned field = ( modrm >> 3 ) & 7;
        unsigned i = modrm & 7;
        // Multiplication has a fast path for a 24-bit significand.
        auto short_real = [this]( unsigned index )
        {
            return !( regs[physical( index )].sig & 0xffffffffffULL );
        };
        if ( modrm < 0xc0 )
        {
            // Columns are the ModR/M reg field. Zero denotes an unused encoding.
            static const uint16_t mem[8][8] =
            {
                { 105, 118, 65, 68, 105, 105, 220, 221 }, // D8 real32
                {  43,   0, 87, 89,  40,  10,  45,  15 }, // D9
                { 125, 136, 85, 87, 125, 125, 236, 237 }, // DA int32
                {  56,   0, 88, 90,   0,  57,   0,  55 }, // DB
                { 110, 161, 70, 72, 110, 110, 225, 226 }, // DC real64
                {  46,   0, 100, 102, 210,   0, 210,  15 }, // DD
                { 120, 130, 80, 82, 120, 120, 230, 230 }, // DE int16
                {  50,   0, 86, 88, 300,  64, 530, 100 }, // DF
            };
            if ( op == 0xdc && field == 1 )
            {
                Memory m = { host, seg, offset };
                if ( short_real( 0 ) || !( m.read( 4 ) & 0x1fffffff ) ) return 120;
            }
            return mem[op - 0xd8][field];
        }
        if ( op == 0xd8 || op == 0xdc || op == 0xde )
        {
            if ( modrm == 0xd9 && op == 0xde ) return 50; // FCOMPP
            if ( field == 1 )
            {
                bool fast = short_real( 0 ) || short_real( i );
                return op == 0xde ? ( fast ? 100 : 142 ) : ( fast ? 97 : 138 );
            }
            // DC and DE reverse the two divide encodings relative to D8.
            if ( field >= 6 )
            {
                bool reverse = ( op == 0xd8 ) ? field == 7 : field == 6;
                return ( op == 0xde ? 202 : 198 ) + reverse;
            }
            if ( field == 2 ) return 45;
            if ( field == 3 ) return 47;
            if ( op == 0xde ) return 90;
            // FSUBR takes 87 clocks; DC reverses the subtract encodings.
            return field == ( op == 0xd8 ? 5u : 4u ) ? 87 : 85;
        }
        if ( op == 0xd9 && modrm >= 0xe0 )
        {
            // Approximate later FPREM1 with FPREM, and sine/cosine with FPTAN.
            static const uint16_t special_clocks[32] =
            {
                 15,  14,   0,   0, 42,  17,  0,   0, // E0-E7
                 18,  19,  18,  19, 21,  20, 14,   0, // E8-EE constants
                500, 950, 450, 650, 50, 125,  9,   9, // F0-F7
                125, 850, 183, 450, 45,  35, 450, 450, // F8-FF
            };
            return special_clocks[modrm - 0xe0];
        }
        if ( op == 0xdb ) return 5; // control
        if ( op == 0xda ) return 50; // FUCOMPP
        if ( op == 0xdf && modrm == 0xe0 ) return 15; // FNSTSW AX
        if ( op == 0xd9 && modrm == 0xd0 ) return 13; // FNOP
        if ( field == 0 ) return op == 0xd9 ? 20 : 11; // FLD or FFREE
        if ( field == 1 ) return 12; // FXCH
        if ( field == 2 ) return op == 0xdf ? 20 : 18; // FST(P)
        if ( field == 3 ) return 20; // FSTP
        return field == 4 ? 45 : 47; // FUCOM(P)
    }

    // An unmasked exception with interrupts disabled holds BUSY until IR is cleared.
    bool holding_busy() const { return ( status & IR ) && ( control & IEM ); }

    // The INT output (figure S-16) is IR with interrupts enabled. If the CPU
    // waits, the 8087 raises INT anyway to avoid an endless wait. Returns true
    // when INT rises; the PC routes it to NMI.
    bool update_interrupt( bool waiting )
    {
        bool line = ( status & IR ) && ( !( control & IEM ) || waiting );
        bool rose = line && !int_output;
        int_output = line;
        return rose;
    }

    bool execute( i8086 & host, unsigned op, unsigned modrm, uint16_t seg, uint16_t offset, bool busy )
    {
        unsigned field = ( modrm >> 3 ) & 7;
        Memory m = { host, seg, offset };
        busy = busy || holding_busy();

        // Control and state instructions must see the preceding operation's
        // pointers, exception flags and condition codes (including C1).
        if ( modrm < 0xc0 && ( op == 0xd9 || op == 0xdd ) && field >= 4 )
        {
            switch ( field )
            {
                case 4: restore( m, op == 0xdd ); break;
                case 5: if ( op == 0xdd ) return false; control = uint16_t( m.read( 2 ) ); break;
                case 6: save( m, op == 0xdd ); break;
                case 7: m.write( op == 0xdd ? sw() | ( busy ? 0x8000 : 0 ) : control, 2 ); break;
            }
            return true;
        }
        if ( op == 0xdf && modrm == 0xe0 ) { host.set_ax( uint16_t( sw() | ( busy ? 0x8000 : 0 ) ) ); return true; }
        if ( op == 0xd9 && modrm == 0xd0 ) return true;
        if ( op == 0xdb && modrm >= 0xe0 && modrm <= 0xe4 )
        {
            if ( modrm == 0xe0 ) control &= ~0x80; // FENI
            if ( modrm == 0xe1 ) control |= 0x80;  // FDISI
            if ( modrm == 0xe2 ) status &= CC;     // FNCLEX, including IR
            if ( modrm == 0xe3 ) init();
            return true;
        }

        instruction = ( uint32_t( host.get_cs() ) << 4 ) + host.get_ip();
        opcode = uint16_t( ( ( op & 7 ) << 8 ) | modrm );

        // Track this instruction's exceptions apart from the sticky flags, and
        // keep the state an unmasked "before" exception must leave unchanged.
        Real saved_regs[ 8 ];
        for ( unsigned i = 0; i < 8; ++i ) saved_regs[ i ] = regs[ i ];
        uint16_t saved_status = status, saved_tags = tags;
        unsigned saved_top = top;
        status &= uint16_t( ~( C1 | 0x7f ) );
        exception_after = false;
        Real::set_control_word( control );
        Real::clear_status();
        Pending pending;
        m.pending = &pending;
        bool ok;
        if ( modrm < 0xc0 )
        {
            operand = ( uint32_t( seg ) << 4 ) + offset;
            ok = memory_op( op, field, m );
        }
        else
            ok = register_op( op, modrm, field, modrm & 7 );
        status |= Real::get_status();

        // For register operands an invalid operation takes precedence over a denormal operand. A real4 or
        // real8 memory operand is converted first, so its denormal exception stands (except beside a NaN).
        if ( modrm >= 0xc0 && ( status & Real::SW_IE ) ) status &= uint16_t( ~Real::SW_DE );

        uint16_t raised = status & 0x7f;
        uint16_t unmasked = raised & ~control & 0x3f;
        bool abort = ( unmasked & BEFORE ) ||
                     ( ( unmasked & ( Real::SW_OE | Real::SW_UE ) ) && pending.n );
        if ( abort )
        {
            // Registers, stack and memory appear as if the instruction had not
            // run (section S.2). Over/underflow of a store also skips the pop.
            for ( unsigned i = 0; i < 8; ++i ) regs[ i ] = saved_regs[ i ];
            tags = saved_tags;
            top = saved_top;
            uint16_t flags = ( unmasked & BEFORE ) ? raised & ( BEFORE | 0x40 ) : raised;
            status = saved_status | flags;
        }
        else
        {
            status |= saved_status & 0x7f;
            for ( unsigned i = 0; i < pending.n; ++i )
                host.setmbyte( seg, pending.off[ i ], pending.value[ i ] );
        }
        if ( unmasked )
        {
            status |= IR;
            exception_after = !( unmasked & BEFORE );
        }
        return ok;
    }
};
