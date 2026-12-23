// Licensed to the .NET Foundation under one or more agreements.
// The .NET Foundation licenses this file to you under the MIT license.

using System;
using System.Runtime.CompilerServices;

internal static class JitIR
{
    private static int Main() => Add(40, 2) == 42 ? RunTests() : 6;

    // First call arrives from the native JIT. The remaining calls arrive
    // from an interpreted caller with its own live references and EH.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int Add(int a, int b) => unchecked(a + b);

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static long Mix(long x, long shift)
    {
        // Optimization can fold the casts into 32-bit reads of the 64-bit argument.
        return unchecked((x << (int)shift) ^ (x >> (int)shift) ^ -81985529216486896L);
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static double Floating(float x, double y) => x * 1.5f - y;

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int Sum(int count)
    {
        int sum = 0;
        for (int i = 0; i < count; i++)
            sum += (i & 1) == 0 ? i : -i;
        return sum;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int Choose(int value)
    {
        switch (value)
        {
            case 0: return 71;
            case 1: return -42;
            case 2: return 100000;
            case 3: return 8;
            case 4: return -300;
            default: return 245;
        }
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static long NativeWidth(long x) => (nint)x;

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int Reference(string value) => value.Length;

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int CheckedAdd(int x, int y) => checked(x + y);

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static bool Compare(double x, double y) => x <= y;

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static uint Unsigned(uint x, uint y) => x / y + x % y;

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static short Narrow(int x) => (short)x;

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void Collect() => GC.Collect();

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int AcrossCall(string text)
    {
        Collect();
        return Add(text.Length, 2) * 3;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int Bump(ref int x)
    {
        int old = x;
        x += 7;
        return old;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int Mutate(int x) => x + Bump(ref x) + x;

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void Replace(ref object location, object value) => location = value;

    // Force an unsupported operation after the backend has emitted a call.
    private static volatile int s_value;

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int ReadVolatile(int x) => Add(x, 1) + s_value;

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int WithEH(int x)
    {
        try { return 10 / x; }
        catch (DivideByZeroException) { return -1; }
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int RunTests()
    {
        string text = new string('x', 123);
        long x = long.MinValue + 1;
        if (Add(int.MaxValue, 1) != int.MinValue || Mix(x, (1L << 34) + 67) != ((x << 3) ^ (x >> 3) ^ -81985529216486896L))
            return 1;
        if (Floating(-2.5f, 0.5) != -4.25 || !double.IsNaN(Floating(float.NaN, 0)))
            return 2;
        if (Sum(0) != 0 || Sum(10) != -5 || Sum(100001) != 50000)
            return 3;
        if (Choose(-1) != 245 || Choose(1) != -42 || Choose(2) != 100000 || Choose(5) != 245)
            return 4;
        if (NativeWidth(x) != (nint)x || Reference(text) != 123 || WithEH(0) != -1 || WithEH(2) != 5)
            return 5;
        if (!Compare(-1, 0) || !Compare(0, 0) || Compare(double.NaN, 0) || Compare(0, double.NaN))
            return 7;
        if (Unsigned(uint.MaxValue, 2) != 0x80000000 || Narrow(65535) != -1)
            return 8;
        if (AcrossCall(text) != 375)
            return 9;
        s_value = 37;
        if (ReadVolatile(4) != 42)
            return 10;

        try
        {
            CheckedAdd(int.MaxValue, 1);
            return 11;
        }
        catch (OverflowException)
        {
        }

        try
        {
            Reference(null);
            return 12;
        }
        catch (NullReferenceException)
        {
        }
        if (Mutate(10) != 37)
            return 13;
        object location = null;
        Replace(ref location, text);
        if (!ReferenceEquals(location, text))
            return 14;
        return 100;
    }
}
