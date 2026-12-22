/**
 * Texture-budget ceiling tests (Point 3 - 500x4K texture hardening).
 * Tests the pure GL-free helper texture_budget::DimensionsWithinBudget
 * (editor/texture_budget.h) — no stbi/GL context required.
 * Run with: make test
 */
#include <gtest/gtest.h>

#include "../editor/texture_budget.h"

using texture_budget::DimensionsWithinBudget;
using texture_budget::kMaxDimension;

TEST(TextureBudget, AcceptsBoundedDimensions) {
    EXPECT_TRUE(DimensionsWithinBudget(1, 1));
    EXPECT_TRUE(DimensionsWithinBudget(1, 4096));
    EXPECT_TRUE(DimensionsWithinBudget(4096, 1));
    EXPECT_TRUE(DimensionsWithinBudget(4096, 4096));
}

TEST(TextureBudget, RejectsOversizedDimensions) {
    // The 500x4K OOM case: one dimension over the cap.
    EXPECT_FALSE(DimensionsWithinBudget(kMaxDimension + 1, 50));
    EXPECT_FALSE(DimensionsWithinBudget(50, kMaxDimension + 1));
    EXPECT_FALSE(DimensionsWithinBudget(kMaxDimension + 1, kMaxDimension + 1));
}

TEST(TextureBudget, RejectsNonPositiveDimensions) {
    EXPECT_FALSE(DimensionsWithinBudget(0, 100));
    EXPECT_FALSE(DimensionsWithinBudget(100, 0));
    EXPECT_FALSE(DimensionsWithinBudget(0, 0));
    EXPECT_FALSE(DimensionsWithinBudget(-4, 100));
}
