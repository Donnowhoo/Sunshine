/**
 * @file tests/unit/test_span_transport.cpp
 * @brief Test dual frame pacing and feedback without network traffic or a GPU.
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
