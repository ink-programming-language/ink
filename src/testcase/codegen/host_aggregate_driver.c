#include <stdint.h>

typedef struct
{
        int32_t X;
        int32_t Y;
} Pair;

typedef struct
{
        double X;
        int64_t Y;
} Mixed;

typedef struct
{
        int64_t X;
        int64_t Y;
        int64_t Z;
} Large;

typedef union
{
        double A;
        double B;
} FloatUnion;

extern FloatUnion ink_union(FloatUnion Input);
extern Pair ink_pair(Pair Input);
extern Mixed ink_mixed(Mixed Input, Mixed (*Callback)(Mixed));
extern Large ink_large(Large Input);

static unsigned PairCalls;
static unsigned MixedCalls;
static unsigned LargeCalls;

FloatUnion host_union(FloatUnion Input)
{
    Input.A *= 2;
    return Input;
}

Pair host_pair(Pair Input)
{
    ++PairCalls;
    Input.X += 4;
    Input.Y -= 2;
    return Input;
}

static Mixed hostMixed(Mixed Input)
{
    ++MixedCalls;
    Input.X *= 2;
    Input.Y -= 10;
    return Input;
}

Large host_large(Large Input)
{
    ++LargeCalls;
    Input.X += Input.Z;
    Input.Y -= 3;
    Input.Z = 1;
    return Input;
}

#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
typedef struct
{
        float X;
        float Y;
} H2;

typedef struct
{
        float X;
        float Y;
        float Z;
} H3;

typedef struct
{
        float X;
        float Y;
        float Z;
        float W;
} H4;

typedef H2(__vectorcall* Apply2)(H2);
typedef H3(__vectorcall* Apply3)(H3);
typedef H4(__vectorcall* Apply4)(H4);
typedef Pair(__vectorcall* ApplyPlain)(Pair);
typedef FloatUnion(__vectorcall* ApplyUnion)(FloatUnion);

extern H2 __vectorcall ink_h2(H2 Input, Apply2 Callback);
extern H3 __vectorcall ink_h3(H3 Input, Apply3 Callback);
extern H4 __vectorcall ink_h4(H4 Input, Apply4 Callback);
extern Pair __vectorcall ink_plain(Pair Input, ApplyPlain Callback);
extern FloatUnion __vectorcall ink_vector_union(FloatUnion Input, ApplyUnion Callback);

FloatUnion __vectorcall host_vector_union(FloatUnion Input)
{
    Input.A *= 3;
    return Input;
}

H2 __vectorcall host_h2(H2 Input)
{
    Input.X += 2;
    Input.Y -= 6;
    return Input;
}

H3 __vectorcall host_h3(H3 Input)
{
    Input.X -= 1;
    Input.Y += 3;
    Input.Z *= 2;
    return Input;
}

H4 __vectorcall host_h4(H4 Input)
{
    Input.X *= 3;
    Input.Y -= 1;
    Input.Z *= 2;
    Input.W += 7;
    return Input;
}

Pair __vectorcall host_plain(Pair Input)
{
    Input.X += 3;
    Input.Y -= 2;
    return Input;
}

static int checkVectorCalls(void)
{
    const H2 Two = {1, 3};
    const H3 Three = {5, 6, 7};
    const H4 Four = {2, 5, 8, 11};
    const Pair Plain = {10, 90};
    const FloatUnion Overlay = {2.5};
    H3(__vectorcall* volatile Indirect)(H3, Apply3) = ink_h3;
    const H2 A = ink_h2(Two, host_h2);
    const H3 B = Indirect(Three, host_h3);
    const H4 C = ink_h4(Four, host_h4);
    const Pair D = ink_plain(Plain, host_plain);
    const FloatUnion E = ink_vector_union(Overlay, host_vector_union);
    if (E.A != 31.5)
    {
        return 6;
    }
    if (A.X != 5 || A.Y != -9 || B.X != 3 || B.Y != 12 || B.Z != 28)
    {
        return 4;
    }
    if (C.X != 18 || C.Y != 3 || C.Z != 32 || C.W != 25 || D.X != 16 || D.Y != 86)
    {
        return 5;
    }
    return 0;
}
#endif

int main(void)
{
    const Pair PairInput = {1, 22};
    const Mixed MixedInput = {3.25, 44};
    const Large LargeInput = {5, 66, 777};
    const FloatUnion UnionInput = {4.25};
    Mixed (*volatile Indirect)(Mixed, Mixed (*)(Mixed)) = ink_mixed;
    const Pair P = ink_pair(PairInput);
    const Mixed M = Indirect(MixedInput, hostMixed);
    const Large L = ink_large(LargeInput);
    const FloatUnion U = ink_union(UnionInput);
    if (U.A != 10.5)
    {
        return 7;
    }
    if (P.X != 5 || P.Y != 20 || PairCalls != 1)
    {
        return 1;
    }
    if (M.X != 6.5 || M.Y != 34 || MixedCalls != 1)
    {
        return 2;
    }
    if (L.X != 782 || L.Y != 63 || L.Z != 1 || LargeCalls != 1)
    {
        return 3;
    }
#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
    return checkVectorCalls();
#else
    return 0;
#endif
}
