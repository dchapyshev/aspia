//
// Aspia Project
// Copyright (C) 2016-2026 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#ifndef BASE_BITSET_H
#define BASE_BITSET_H

#include <limits>
#include <cstddef>

template<typename NumericType>
class BitSet
{
public:
    BitSet() = default;
    BitSet(NumericType value) : value_(value) { /* Nothing */ }
    BitSet(const BitSet& other) { copyFrom(other); }
    virtual ~BitSet() = default;

    static constexpr size_t kBitsPerByte = 8;
    static constexpr NumericType kMaxValue = std::numeric_limits<NumericType>::max();

    bool test(size_t pos) const { return !!range(pos, pos); }

    NumericType range(size_t from, size_t to) const
    {
        if (from > size() - 1)
            return 0;

        NumericType v = value_ >> from;

        to -= from;
        if (to >= size() - 1)
            return v;

        const NumericType mask = (static_cast<NumericType>(1) << (to + 1)) - 1;
        return v & mask;
    }

    bool all() const { return value_ == kMaxValue; }

    bool none() const { return value_ == 0; }

    bool any() const { return value_ != 0; }

    BitSet& set()
    {
        value_ = kMaxValue;
        return *this;
    }

    BitSet& set(size_t pos, bool value = true)
    {
        if (pos > size() - 1)
            return *this;

        const NumericType mask = static_cast<NumericType>(1) << pos;

        if (value)
            value_ |= mask;
        else
            value_ &= ~mask;

        return *this;
    }

    BitSet& reset()
    {
        value_ = 0;
        return *this;
    }

    BitSet& reset(size_t pos) { return set(pos, false); }

    BitSet& flip()
    {
        value_ = ~value_;
        return *this;
    }

    BitSet& flip(size_t pos)
    {
        if (pos > size() - 1)
            return *this;

        value_ ^= static_cast<NumericType>(1) << pos;
        return *this;
    }

    size_t count() const
    {
        size_t counter = 0;

        for (size_t pos = 0; pos < size(); ++pos)
        {
            if (test(pos))
                ++counter;
        }

        return counter;
    }

    NumericType value() const { return value_; }

    void copyFrom(NumericType value) { value_ = value; }
    void copyFrom(const BitSet& other) { value_ = other.value_; }

    static size_t size() { return sizeof(NumericType) * kBitsPerByte; }

    bool operator==(const BitSet& other) const { return value_ == other.value_; }

    bool operator!=(const BitSet& other) const { return value_ != other.value_; }

    BitSet& operator=(const BitSet& other)
    {
        copyFrom(other);
        return *this;
    }

private:
    NumericType value_ = 0;
};

#endif // BASE_BITSET_H
