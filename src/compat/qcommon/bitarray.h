#pragma once

// Override Android/ARM de qcommon/bitarray.h (corrige `char *argList` -> `va_list argList`)
#include <universal/assertive.h>
#include <stdarg.h>

template <int BIT_COUNT>
struct bitarray
{
    bitarray()
    {
        for (int j = 0; j < ((BIT_COUNT + 31) / 32); ++j)
            this->array[j] = 0;
    }
    bitarray(unsigned int first, ...)
    {
        unsigned int v2;
        int i;
        va_list argList;
        va_list va;

        va_start(va, first);
        for (i = 0; i < ((BIT_COUNT + 31) / 32); ++i)
            this->array[i] = 0;
        setBit(first);
        va_copy(argList, va);
        while (1)
        {
            v2 = va_arg(argList, unsigned int);
            if (v2 == (unsigned int)-1)
                break;
            setBit(v2);
        }
        va_end(argList);
        va_end(va);
    }

    void setBit(unsigned int pos)
    {
        iassert(pos < BIT_COUNT);
        array[pos / 32] |= 0x80000000 >> (pos & 0x1F);
    }

    void resetBit(unsigned int pos)
    {
        iassert(pos < BIT_COUNT);
        array[pos / 32] &= ~(0x80000000 >> (pos & 0x1F));
    }

    bool testBit(unsigned int pos) const
    {
        iassert(pos < BIT_COUNT);
        return (array[pos / 32] & (0x80000000 >> (pos & 0x1F))) != 0;
    }

    int &operator[](int i)
    {
        iassert(i >= 0 && (i * 32) < BIT_COUNT);
        return array[i];
    }

    const int &operator [](int i) const
    {
        iassert(i >= 0 && (i * 32) < BIT_COUNT);
        return array[i];
    }

    bool areAllBitsEqual(const bitarray<BIT_COUNT> *otherBitSet, const bitarray<BIT_COUNT> *ignoreMaskBitSet) const
    {
        for (int i = 0; i < (BIT_COUNT + 31) / 32; i++)
        {
            if ((this->array[i] & ~ignoreMaskBitSet->array[i]) != (otherBitSet->array[i] & ~ignoreMaskBitSet->array[i]))
                return false;
        }
        return true;
    }

    int array[(BIT_COUNT + 31) / 32];
};
