/**
 * @file tests/unit/test_span_transport.cpp
 * @brief Test negotiated frame pacing and feedback without network traffic or a GPU.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <string>

// local includes
#include "src/span_transport.h"

namespace {
  /**
   * @brief Make one Moonlight frame repair report in network byte order.
   * @param frame Frame identifier.
   * @param received Number of received data packets out of ten.
   * @return Wire report with two parity packets received.
   */
  std::string repair_report(std::uint32_t frame, unsigned received) {
    std::string data(21, '\0');
    for (int i = 0; i < 4; ++i) {
      data[i] = static_cast<char>(frame >> (24 - i * 8));
    }
    data[11] = 10;
    data[13] = 2;
    data[15] = static_cast<char>(received);
    data[17] = 2;
    data[18] = 20;
    data[20] = 1;
    return data;
  }
}  // namespace

TEST(SpanTransport, SingleAndConcurrentSessionsKeepOriginalSender) {
  EXPECT_EQ(span_transport::pacing(false, 1, 76652, 144, 1008).batch, 0U);
  EXPECT_EQ(span_transport::pacing(true, 2, 76652, 144, 1008).batch, 0U);
  EXPECT_EQ(span_transport::pacing(true, 0, 76652, 144, 1008).batch, 0U);
}

TEST(SpanTransport, SingleRequiresExplicitOptInAndDoesNotOverrideSpan) {
  EXPECT_FALSE(span_transport::single_requested(false, ""));
  EXPECT_FALSE(span_transport::single_requested(false, "1"));
  EXPECT_FALSE(span_transport::single_requested(true, "auto"));
  EXPECT_FALSE(span_transport::single_requested(true, "manual"));
  EXPECT_TRUE(span_transport::single_requested(false, "manual"));
  EXPECT_TRUE(span_transport::single_requested(false, "auto"));
}

TEST(SpanTransport, CountsRepairShardsPerBlockIncludingMinimum) {
  EXPECT_EQ(span_transport::wire_packets(0, 20, 2), 0U);
  EXPECT_EQ(span_transport::wire_packets(2, 20, 2), 4U);
  EXPECT_EQ(span_transport::wire_packets(7, 0, 2), 7U);
  EXPECT_EQ(span_transport::wire_packets(88, 20, 2), 106U);
  EXPECT_EQ(span_transport::wire_packets(213, 20, 2) + span_transport::wire_packets(2, 20, 2), 260U);
}

TEST(SpanTransport, BypassesSmallUpdatesInvalidAndSharedStreams) {
  EXPECT_EQ(span_transport::single_pacing(1, 41388, 60, 1408, 4).batch, 0U);
  EXPECT_EQ(span_transport::single_pacing(2, 41388, 60, 1408, 108).batch, 0U);
  EXPECT_EQ(span_transport::single_pacing(1, 41388, 0, 1408, 108).batch, 0U);
  EXPECT_EQ(span_transport::single_pacing(1, 41388, 60, 1408, 4097).batch, 0U);
}

TEST(SpanTransport, SingleDesktopFrameUsesShortDeadlinesAllTheWayThroughRepair) {
  const auto plan = span_transport::single_pacing(1, 41388, 60, 1408, 106);
  EXPECT_EQ(plan.batch, 14U);
  EXPECT_EQ(plan.offset(0).count(), 0);
  EXPECT_TRUE(plan.offset(98) > plan.offset(84));
  EXPECT_TRUE(plan.offset(106).count() <= 4000000);
  EXPECT_EQ(plan.offset(0).count(), 0);
}

TEST(SpanTransport, SinglePacingBoundsWaitAtHighRefreshAndMultipleBlocks) {
  for (int fps : {30, 60, 120, 144, 240}) {
    for (std::size_t count = 5; count <= 1020; ++count) {
      const auto plan = span_transport::single_pacing(1, 41388, fps, 1408, count);
      EXPECT_TRUE(plan.batch >= 4 && plan.batch <= 24);
      EXPECT_TRUE(plan.offset(count).count() <= 250000000 / fps);
      EXPECT_TRUE(plan.offset(count).count() <= 4000000);
      EXPECT_TRUE(plan.offset(count) > plan.offset(count - 1));
    }
  }
}

TEST(SpanTransport, RecoveryExpiresAndNeverTaxesManualOrRepairedTraffic) {
  span_transport::feedback_t auto_mode;
  span_transport::feedback_t manual;
  auto_mode.adaptive = true;
  EXPECT_FALSE(auto_mode.report(repair_report(28, 8)));
  EXPECT_FALSE(auto_mode.take_recovery_frame());
  EXPECT_TRUE(manual.report(repair_report(29, 7)));
  EXPECT_FALSE(manual.take_recovery_frame());
  EXPECT_TRUE(auto_mode.report(repair_report(29, 7)));
  for (int i = 0; i < 8; ++i) {
    EXPECT_TRUE(auto_mode.take_recovery_frame());
    EXPECT_FALSE(auto_mode.report(repair_report(29, 7)));
  }
  EXPECT_FALSE(auto_mode.take_recovery_frame());
  EXPECT_EQ(auto_mode.losses.load(), 1U);
}

TEST(SpanTransport, SpreadsOnlyHeavyRepairBurstsAndLeavesFirstSendImmediate) {
  using span_transport::single_pacing;
  const auto normal = single_pacing(1, 41388, 60, 1408, 106);
  const auto repair = single_pacing(1, 41388, 60, 1408, 106, true);
  EXPECT_EQ(repair.batch, 9U);
  EXPECT_TRUE(repair.batch < normal.batch);
  EXPECT_EQ(repair.offset(0).count(), 0);
  EXPECT_EQ(single_pacing(2, 41388, 60, 1408, 106, true).batch, 0U);
  EXPECT_EQ(single_pacing(1, 41388, 60, 1408, 31, true).batch, single_pacing(1, 41388, 60, 1408, 31).batch);
  for (int fps : {30, 60, 120, 144, 240}) {
    for (std::size_t n = 32; n <= 1020; ++n) {
      const auto plan = single_pacing(1, 41388, fps, 1408, n, true);
      EXPECT_TRUE(plan.offset(n).count() <= 6000000);
      EXPECT_TRUE(plan.offset(n).count() <= 375000000 / fps);
    }
  }
}

TEST(SpanTransport, RejectsInvalidPacingInputs) {
  EXPECT_EQ(span_transport::pacing(true, 1, 76652, 0, 1008).batch, 0U);
  EXPECT_EQ(span_transport::pacing(true, 1, -1, 144, 1008).batch, 0U);
  EXPECT_EQ(span_transport::pacing(true, 1, 76652, 144, 0).batch, 0U);
}

TEST(SpanTransport, SmoothsObservedDualBurstWithoutDeadlineDrift) {
  const auto plan = span_transport::pacing(true, 1, 76652, 144, 1008);
  EXPECT_EQ(plan.batch, 11U);
  EXPECT_EQ(plan.offset(0).count(), 0);
  EXPECT_TRUE(plan.offset(11).count() > 900000);
  EXPECT_TRUE(plan.offset(44) > plan.offset(33));
  EXPECT_TRUE(plan.offset(82).count() < 5600000);
  EXPECT_EQ(plan.offset(4096), plan.limit);
  EXPECT_EQ(plan.offset(0).count(), 0);
}

TEST(SpanTransport, LimitsWaitAndBatchSizeAtExtremeBitrates) {
  EXPECT_EQ(span_transport::pacing(true, 1, 1000, 30, 1408).batch, 4U);
  EXPECT_EQ(span_transport::pacing(true, 1, 500000, 60, 1008).batch, 24U);
  EXPECT_EQ(span_transport::pacing(true, 1, 20000, 30, 1408).limit.count(), 7000000);
}

TEST(SpanTransport, RejectsMalformedAndRepairedReports) {
  span_transport::feedback_t feedback;
  EXPECT_FALSE(feedback.report({}));
  EXPECT_FALSE(feedback.report(repair_report(5, 8)));
  auto bad = repair_report(5, 7);
  bad[19] = 1;
  EXPECT_FALSE(feedback.report(bad));
  bad[20] = 5;
  EXPECT_FALSE(feedback.report(bad));
  bad[20] = 2;
  bad[17] = 3;
  EXPECT_FALSE(feedback.report(bad));
  EXPECT_EQ(feedback.incomplete, 0U);
}

TEST(SpanTransport, DeduplicatesBlocksReorderingAndWrap) {
  span_transport::feedback_t feedback;
  feedback.adaptive = true;
  EXPECT_TRUE(feedback.report(repair_report(0xfffffffeU, 7)));
  EXPECT_FALSE(feedback.report(repair_report(0xfffffffeU, 2)));
  EXPECT_TRUE(feedback.report(repair_report(0, 6)));
  EXPECT_FALSE(feedback.report(repair_report(0xffffffffU, 6)));
  EXPECT_EQ(feedback.losses.exchange(0), 2U);
  EXPECT_EQ(feedback.losses.load(), 0U);
}

TEST(SpanTransport, ManualFeedbackIsDiagnosticOnly) {
  span_transport::feedback_t manual;
  span_transport::feedback_t automatic;
  automatic.adaptive = true;
  EXPECT_TRUE(manual.report(repair_report(1, 1)));
  EXPECT_EQ(manual.incomplete, 1U);
  EXPECT_EQ(manual.losses.load(), 0U);
  EXPECT_EQ(automatic.incomplete, 0U);
  EXPECT_TRUE(automatic.report(repair_report(1, 1)));
  EXPECT_EQ(automatic.losses.load(), 1U);
}

TEST(SpanTransport, RequiresSustainedModerateLoss) {
  span_transport::quality_t quality;
  EXPECT_FALSE(quality.sample(100, 4));
  EXPECT_FALSE(quality.sample(100, 0));
  EXPECT_FALSE(quality.sample(100, 4));
  EXPECT_TRUE(quality.sample(100, 4));
  EXPECT_EQ(quality.percent, 92);
  EXPECT_FALSE(quality.sample(10, 10));
  EXPECT_FALSE(quality.sample(100, 2));
}

TEST(SpanTransport, BoundsLossResponseAndGradualRecovery) {
  span_transport::quality_t quality;
  EXPECT_TRUE(quality.sample(200, 20));
  EXPECT_EQ(quality.percent, 85);
  for (int i = 0; i < 100; ++i) {
    quality.sample(100, 40);
  }
  EXPECT_EQ(quality.percent, 60);
  EXPECT_FALSE(quality.sample(100, 0));
  EXPECT_FALSE(quality.sample(100, 0));
  EXPECT_TRUE(quality.sample(100, 0));
  EXPECT_EQ(quality.percent, 65);
  for (int i = 0; i < 100; ++i) {
    quality.sample(100, 0);
  }
  EXPECT_EQ(quality.percent, 100);
}

TEST(SpanTransport, BoundsDeadlineWithoutLargerRecoveryBursts) {
  for (int fps : {30, 60, 120, 144, 240}) {
    for (std::size_t n = 32; n <= 1020; ++n) {
      const auto original = span_transport::single_pacing(1, 41388, fps, 1408, n);
      const auto recovery = span_transport::single_pacing(1, 41388, fps, 1408, n, true);
      const auto bounded = span_transport::single_pacing(1, 41388, fps, 1408, n, true, true);
      EXPECT_EQ(bounded.batch, recovery.batch);
      EXPECT_TRUE(bounded.offset((n - 1) / bounded.batch * bounded.batch) <= original.offset((n - 1) / original.batch * original.batch));
    }
  }
  EXPECT_EQ(span_transport::single_pacing(2, 41388, 60, 1408, 96, true, true).batch, 0U);
}

TEST(SpanTransport, ConsumesOnlyNegotiatedFreshDesktopPressure) {
  span_transport::feedback_t feedback;
  std::uint8_t packet[] = {0, 0, 0, 4, 0x35, 0x50, 0x54, 0x44};
  std::int64_t seen = 0;
  feedback.adaptive = true;
  EXPECT_FALSE(feedback.mark_delay(packet, 100));
  feedback.adaptive = false;
  feedback.delay_enabled = true;
  EXPECT_FALSE(feedback.mark_delay(packet, 100));
  feedback.adaptive = true;
  EXPECT_FALSE(feedback.mark_delay({}, 100));
  for (auto &byte : packet) {
    byte ^= 1;
    EXPECT_FALSE(feedback.mark_delay(packet, 100));
    byte ^= 1;
  }
  EXPECT_FALSE(feedback.under_pressure(100));
  EXPECT_TRUE(feedback.mark_delay(packet, 100));
  EXPECT_TRUE(feedback.consume_delay(101, seen));
  EXPECT_TRUE(feedback.under_pressure(2199));
  EXPECT_FALSE(feedback.consume_delay(2101, seen));
  EXPECT_FALSE(feedback.under_pressure(2200));
  EXPECT_TRUE(feedback.mark_delay(packet, 3000));
  EXPECT_FALSE(feedback.consume_delay(5100, seen));
  EXPECT_TRUE(feedback.mark_delay(packet, 6000));
  EXPECT_TRUE(feedback.consume_delay(6001, seen));
}

TEST(SpanTransport, SeparatesQueuePressureFromFrameLoss) {
  span_transport::quality_t quality;
  EXPECT_FALSE(quality.sample(5, 0, true));
  EXPECT_EQ(quality.percent, 100);
  EXPECT_TRUE(quality.sample(120, 0, true));
  EXPECT_EQ(quality.percent, 92);
  for (int i = 0; i < 100; ++i) {
    quality.sample(120, 0, true);
  }
  EXPECT_EQ(quality.percent, 75);
  EXPECT_TRUE(quality.sample(120, 20, true));
  EXPECT_EQ(quality.percent, 60);
  EXPECT_FALSE(quality.sample(120, 0, true));
  EXPECT_EQ(quality.percent, 60);
  EXPECT_FALSE(quality.sample(120, 0));
  EXPECT_FALSE(quality.sample(120, 0));
  EXPECT_TRUE(quality.sample(120, 0));
  EXPECT_EQ(quality.percent, 65);
}

TEST(SpanTransport, RespondsBeforeLossWindowWithoutDoubleCounting) {
  span_transport::quality_t quality;
  EXPECT_TRUE(quality.control(500, true, false, 30, 0));
  EXPECT_EQ(quality.percent, 92);
  EXPECT_FALSE(quality.control(1249, true, false, 74, 0));
  EXPECT_TRUE(quality.control(1250, true, false, 75, 0));
  EXPECT_EQ(quality.percent, 84);
  EXPECT_FALSE(quality.control(1300, false, false, 78, 0));
  EXPECT_TRUE(quality.control(2000, true, true, 120, 12));
  EXPECT_EQ(quality.percent, 69);
  EXPECT_FALSE(quality.control(3000, true, false, 60, 0));
  EXPECT_FALSE(quality.control(4000, false, true, 120, 0));
  EXPECT_EQ(quality.healthy, 0U);
  EXPECT_FALSE(quality.control(6000, false, true, 120, 0));
  EXPECT_FALSE(quality.control(8000, false, true, 120, 0));
  EXPECT_TRUE(quality.control(10000, false, true, 120, 0));
  EXPECT_EQ(quality.percent, 74);
}

TEST(SpanTransport, TransitOnlyFloorAndLegacyRateParity) {
  span_transport::quality_t adaptive;
  for (int i = 1; i <= 40; ++i) {
    adaptive.control(i * 1000, true, i % 2 == 0, 120, 0);
  }
  EXPECT_EQ(adaptive.percent, 75);
  EXPECT_FALSE(adaptive.control(42000, false, true, 120, 0));
  EXPECT_EQ(adaptive.healthy, 0U);
  span_transport::quality_t old;
  span_transport::quality_t revised;
  for (unsigned i = 1; i <= 20000; ++i) {
    const auto frames = i % 137;
    const auto lost = (i / 13) % 9;
    EXPECT_FALSE(revised.control(i * 2000 - 1, false, false, frames, 0));
    EXPECT_EQ(old.sample(frames, lost), revised.control(i * 2000, false, true, frames, lost));
    EXPECT_EQ(old.percent, revised.percent);
    EXPECT_EQ(old.pressure, revised.pressure);
    EXPECT_EQ(old.healthy, revised.healthy);
  }
}
