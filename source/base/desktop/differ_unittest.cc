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

#include "base/desktop/differ.h"

#include <gtest/gtest.h>

#include "base/desktop/frame_aligned.h"

namespace {

const QSize kFrameSize(100, 60);
const QRect kFrameRect(QPoint(0, 0), kFrameSize);

class DifferTest : public testing::Test
{
protected:
    void SetUp() final
    {
        ASSERT_TRUE(prev_);
        ASSERT_TRUE(curr_);
        ASSERT_NE(prev_->stride(), curr_->stride());
    }

    void changePixel(int x, int y) { *curr_->frameDataAtPos(x, y) ^= 1; }

    std::vector<QRect> changedRects(Region region)
    {
        differ_.removeUnchangedBlocks(prev_->frameData(), prev_->stride(),
                                      curr_->frameData(), curr_->stride(), &region);
        return std::vector<QRect>(region.begin(), region.end());
    }

    std::unique_ptr<Frame> prev_ = FrameAligned::create(kFrameSize, 32);
    std::unique_ptr<Frame> curr_ = FrameAligned::create(kFrameSize, 256);
    Differ differ_{ kFrameSize };
};

} // namespace

TEST_F(DifferTest, DirtyRegionOfImagesWithDifferentStrides)
{
    changePixel(37, 20);
    changePixel(99, 59);

    Region region;
    differ_.calcDirtyRegion(prev_->frameData(), prev_->stride(), curr_->frameData(), curr_->stride(), &region);

    const std::vector<QRect> expected = { QRect(32, 16, 16, 16), QRect(96, 48, 4, 12) };
    EXPECT_EQ(std::vector<QRect>(region.begin(), region.end()), expected);
}

TEST_F(DifferTest, UnchangedAreaIsRemoved)
{
    EXPECT_TRUE(changedRects(Region()).empty());
    EXPECT_TRUE(changedRects(kFrameRect).empty());
}

TEST_F(DifferTest, OnlyChangedBlockStays)
{
    changePixel(37, 20);

    EXPECT_EQ(changedRects(kFrameRect), std::vector<QRect>({ QRect(32, 16, 16, 16) }));

    changePixel(37, 20);
    EXPECT_TRUE(changedRects(kFrameRect).empty());
}

TEST_F(DifferTest, LastPixelOfPartialBlocksIsFound)
{
    changePixel(99, 5);
    changePixel(20, 59);
    changePixel(99, 59);

    const std::vector<QRect> expected = { QRect(96, 0, 4, 16), QRect(16, 48, 16, 12), QRect(96, 48, 4, 12) };
    EXPECT_EQ(changedRects(kFrameRect), expected);
}

TEST_F(DifferTest, BlocksOutOfRegionAreIgnored)
{
    changePixel(5, 5);
    changePixel(70, 40);

    EXPECT_EQ(changedRects(QRect(66, 34, 2, 2)), std::vector<QRect>({ QRect(64, 32, 16, 16) }));
}

TEST_F(DifferTest, RectsInSameBlockGiveOneBlock)
{
    changePixel(5, 5);

    Region region(QRect(0, 0, 4, 2));
    region += QRect(8, 4, 4, 2);
    region += QRect(2, 10, 20, 2);

    EXPECT_EQ(changedRects(region), std::vector<QRect>({ QRect(0, 0, 16, 16) }));
}

TEST_F(DifferTest, RegionIsClippedToFrame)
{
    changePixel(99, 59);

    EXPECT_EQ(changedRects(QRect(-50, -50, 300, 300)), std::vector<QRect>({ QRect(96, 48, 4, 12) }));
    EXPECT_TRUE(changedRects(QRect(200, 200, 10, 10)).empty());
}
