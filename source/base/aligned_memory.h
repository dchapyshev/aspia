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

// alignedAlloc() gives aligned memory with a number of bytes that you know at runtime:
//   float* my_array = static_cast<float*>(alignedAlloc(size, alignment));
//   // After you use the memory, you can release the memory with alignedFree():
//   alignedFree(my_array);
// You can also use std::unique_ptr:
//   std::unique_ptr<float, AlignedFreeDeleter> my_array(
//       static_cast<float*>(alignedAlloc(size, alignment)));

#ifndef BASE_ALIGNED_MEMORY_H
#define BASE_ALIGNED_MEMORY_H

#include <QtSystemDetection>
#include <cstddef>

#if defined(Q_OS_WINDOWS)
#include <malloc.h>
#else
#include <cstdlib>
#endif

void* alignedAlloc(size_t size, size_t alignment);

inline void alignedFree(void* ptr)
{
#if defined(Q_OS_WINDOWS)
    _aligned_free(ptr);
#else
    free(ptr);
#endif
}

// This deleter is for std::unique_ptr (for example, std::unique_ptr<Foo, AlignedFreeDeleter> foo).
struct AlignedFreeDeleter
{
    void operator()(void* ptr) const
    {
        alignedFree(ptr);
    }
};

#endif // BASE_ALIGNED_MEMORY_H
