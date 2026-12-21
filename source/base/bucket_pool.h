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

#ifndef BASE_BUCKET_POOL_H
#define BASE_BUCKET_POOL_H

#include <array>
#include <cstdint>
#include <cstdlib>

// This is the descriptor of a bucket for BucketPool.
struct Bucket
{
    size_t size;
    size_t max_free;
};

// This pool gives memory from buckets. std::malloc gives blocks that are too large for the buckets.
// This is an example:
//   constexpr Bucket kBuckets[] = {
//       { 64,   32 },
//       { 128,  16 },
//       { 4096,  4 },
//   };
//   using MyPool = BucketPool<std::size(kBuckets)>;
//   thread_local MyPool pool(kBuckets); // Two threads must not use an instance at the same time.
//   void* p = pool.allocate(100); // The block is from the 128-byte bucket.
//   pool.deallocate(p); // The pool keeps the block for subsequent allocations.
template <size_t BucketCount>
class BucketPool
{
public:
    // In |buckets|, each |size| must not be less than the |size| before it.
    explicit BucketPool(const Bucket (&buckets)[BucketCount])
    {
        for (size_t i = 0; i < BucketCount; ++i)
            buckets_[i] = buckets[i];
    }

    ~BucketPool()
    {
        for (size_t i = 0; i < BucketCount; ++i)
        {
            FreeBlock* block = free_lists_[i];
            while (block)
            {
                FreeBlock* next = block->next;
                std::free(block);
                block = next;
            }
        }
    }

    void* allocate(size_t user_size)
    {
        // This check prevents an overflow of size_t when the function adds sizeof(AllocHeader).
        if (user_size > SIZE_MAX - sizeof(AllocHeader))
            return nullptr;

        const size_t total = sizeof(AllocHeader) + user_size;
        const size_t bucket = findBucket(total);

        void* raw = nullptr;

        if (bucket != kNoBucket && free_lists_[bucket])
        {
            FreeBlock* block = free_lists_[bucket];
            free_lists_[bucket] = block->next;
            --free_counts_[bucket];
            raw = block;
        }
        else
        {
            const size_t alloc_size = (bucket != kNoBucket) ? buckets_[bucket].size : total;
            raw = std::malloc(alloc_size);
            if (!raw)
                return nullptr;
        }

        auto* header = static_cast<AllocHeader*>(raw);
        header->alloc_size = (bucket != kNoBucket) ? buckets_[bucket].size : total;
        header->bucket = bucket;

        return header + 1;
    }

    void deallocate(void* ptr)
    {
        if (!ptr)
            return;

        auto* header = reinterpret_cast<AllocHeader*>(
            static_cast<char*>(ptr) - sizeof(AllocHeader));
        const size_t bucket = header->bucket;

        if (bucket != kNoBucket && free_counts_[bucket] < buckets_[bucket].max_free)
        {
            auto* block = reinterpret_cast<FreeBlock*>(header);
            block->next = free_lists_[bucket];
            free_lists_[bucket] = block;
            ++free_counts_[bucket];
        }
        else
        {
            std::free(header);
        }
    }

    BucketPool(const BucketPool&) = delete;
    BucketPool& operator=(const BucketPool&) = delete;

private:
    static constexpr size_t kNoBucket = static_cast<size_t>(-1);

    struct AllocHeader
    {
        size_t alloc_size;
        size_t bucket;
    };

    struct FreeBlock
    {
        FreeBlock* next;
    };

    size_t findBucket(size_t total_size) const
    {
        for (size_t i = 0; i < BucketCount; ++i)
        {
            if (total_size <= buckets_[i].size)
                return i;
        }
        return kNoBucket;
    }

    std::array<Bucket, BucketCount> buckets_ = {};
    std::array<FreeBlock*, BucketCount> free_lists_ = {};
    std::array<size_t, BucketCount> free_counts_ = {};
};

#endif // BASE_BUCKET_POOL_H
