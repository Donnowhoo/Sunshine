/**
 * @file tests/unit/test_desktop_pointer.cpp
 * @brief Verify single-view pointer negotiation and fixed-size metrics without device access.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <vector>

// local includes
#include "src/desktop_pointer.h"

TEST(DesktopPointer, RequiresSingleViewAndExactVersion) {
  EXPECT_TRUE(desktop_pointer::requested(true, "1"));
  EXPECT_FALSE(desktop_pointer::requested(false, "1"));
  EXPECT_FALSE(desktop_pointer::requested(true, "1x"));
  EXPECT_FALSE(desktop_pointer::requested(true, ""));
}

TEST(DesktopPointer, VisibilityIsPerTransport) {
  using namespace desktop_pointer;
  std::vector<std::uint8_t> bytes {0, 0, 0, 4, 0x31, 0x50, 0x54, 0x44};
  EXPECT_EQ(parse(bytes), kind_e::local);
  bytes[4] = 0x30;
  EXPECT_EQ(parse(bytes), kind_e::remote);
  bytes[4] = 0x35;
  EXPECT_EQ(parse(bytes), kind_e::invalid);
  bytes[7] = 0;
  EXPECT_EQ(parse(bytes), kind_e::legacy);
  state_t first, second;
  first.visible.store(false);
  EXPECT_TRUE(second.visible.load());
}

TEST(DesktopPointer, ValidatesEveryBoundaryBeforeReadingMotion) {
  using namespace desktop_pointer;
  std::vector<std::uint8_t> bytes {0, 0, 0, 14, 0x32, 0x50, 0x54, 0x44, 0x0b, 0x3f, 7, 7, 0, 0, 0x0b, 0x3f, 7, 7};
  EXPECT_EQ(parse(bytes), kind_e::hover);
  bytes[4] = 0x33;
  EXPECT_EQ(parse(bytes), kind_e::exact);
  for (std::size_t n = 0; n < bytes.size(); ++n) {
    EXPECT_EQ(parse(std::span<const std::uint8_t>(bytes).first(n)), n < 8 ? kind_e::legacy : kind_e::invalid);
  }
  for (const int offset : {0, 1, 2, 3, 4, 8, 9, 10, 11, 12, 13, 14, 16}) {
    auto bad = bytes;
    bad[offset] = 255;
    EXPECT_EQ(parse(bad), kind_e::invalid);
  }
  bytes[10] = bytes[11] = bytes[16] = bytes[17] = 0;
  EXPECT_EQ(parse(bytes), kind_e::invalid);
}

TEST(DesktopPointer, PreservesSignedRelativeExtremesAndExactLength) {
  using namespace desktop_pointer;
  std::vector<std::uint8_t> bytes {0, 0, 0, 8, 0x34, 0x50, 0x54, 0x44, 0x80, 0, 0x7f, 0xff};
  EXPECT_EQ(parse(bytes), kind_e::relative);
  bytes[3] = 7;
  EXPECT_EQ(parse(bytes), kind_e::invalid);
  bytes.pop_back();
  EXPECT_EQ(parse(bytes), kind_e::invalid);
  bytes.resize(18);
  bytes[3] = 14;
  EXPECT_EQ(parse(bytes), kind_e::invalid);
  state_t stream;
  stream.relative_timing.add(45, 7, 0);
  EXPECT_EQ(stream.timing.count, 0U);
  EXPECT_EQ(stream.relative_timing.waiting, 45U);
}

TEST(DesktopPointer, CountsHostQueueAndDispatchIndependently) {
  desktop_pointer::window_t timing;
  for (int i = 0; i < 100000; ++i) {
    timing.add(25, 37, 1);
  }
  timing.add(16667, 12, 0);
  EXPECT_EQ(timing.slow, 1U);
  EXPECT_EQ(timing.peak, 16667U);
  EXPECT_EQ(timing.backend, 37U);
  EXPECT_EQ(timing.count, 100001U);
  EXPECT_EQ(timing.merged, 100000U);
  EXPECT_EQ(timing.waiting, 2516667U);
}
