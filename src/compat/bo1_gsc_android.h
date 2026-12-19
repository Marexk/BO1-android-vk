#pragma once
#include <ctype.h>
#include <setjmp.h>
#include <stdio.h>
using _iobuf = FILE;
#define sprintf_s snprintf
inline unsigned int InterlockedIncrement(volatile unsigned int* p) {
    return _InterlockedIncrement(p);
}
inline unsigned int InterlockedCompareExchange(volatile unsigned int* p, unsigned int value, unsigned int expected) {
    return _InterlockedCompareExchange(p, value, expected);
}
