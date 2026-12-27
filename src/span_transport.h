/**
 * @file src/span_transport.h
 * @brief Per-stream burst pacing and video feedback for negotiated streams.
 */
#pragma once

// standard includes
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace span_transport {
  constexpr std::uint16_t fec_status_type = 0x5502;  ///< Client-to-host Sunshine frame FEC status.

  /**
   * @brief Space groups within one frame, without carrying a new delay into the next frame.
   */
  struct pacing_t {
    std::size_t batch {};  ///< Zero selects the existing sender.
    std::chrono::nanoseconds per_packet {};  ///< Target interval including repair traffic.
    std::chrono::nanoseconds limit {};  ///< Maximum extra scheduling horizon for this frame.
    std::size_t shift {};  ///< Move this many packets from a large opening burst into spare tail slots.
    std::size_t last_start {};  ///< First packet of the final batch after a shift.

    /**
     * @brief Size the next contiguous batch without changing the number or order of shards.
     * @param sent Packet count already submitted in this frame.
     * @return Packet limit for the next batch.
     */
    std::size_t next_batch(std::size_t sent) const {
      return sent ? batch : batch - shift;
    }

    /**
     * @brief Compute a deadline relative to this frame's first send, across all FEC blocks.
     * @param sent Number of packets sent in this frame.
     * @return Delay from the start of the frame.
     */
    std::chrono::nanoseconds offset(std::size_t sent) const {
      // Keep all intermediate deadlines. The last group can start earlier.
      const auto slot = sent && sent < last_start ? sent + shift : sent;
      return std::min(limit, per_packet * static_cast<std::int64_t>(slot));
    }
  };

  /**
   * @brief Budget about one millisecond of video per batch. Avoid blocking other clients on the shared sender.
   * @param span Whether a spanned capture was requested.
   * @param sessions Number of active streams sharing the socket.
   * @param kbps Video bitrate after audio and FEC reservations.
   * @param fps Requested frames per second.
   * @param bytes Packet size including RTP and any encryption prefix.
   * @return Bounded frame pacing or an empty plan to keep the original sender.
   */
  inline pacing_t pacing(bool span, unsigned sessions, int kbps, int fps, std::size_t bytes) {
    if (!span || sessions != 1 || kbps <= 0 || fps <= 0 || bytes == 0 || bytes > 65535) {
      return {};
    }
    const auto rate = std::clamp<std::int64_t>(kbps * 5LL / 4, 8000, 800000);
    const auto bits = static_cast<std::int64_t>(bytes) * 8;
    return {
      static_cast<std::size_t>(std::clamp<std::int64_t>(rate / bits, 4, 24)),
      std::chrono::nanoseconds {bits * 1000000 / rate},
      std::chrono::nanoseconds {std::min(7000000, 800000000 / fps)}
    };
  }

  /**
   * @brief Allow single-screen pacing only for an explicit request from a compatible client.
   * @param span Whether the existing multi-display policy already owns the stream.
   * @param mode Launch or resume parameter supplied by the client.
   * @return True for a supported single-screen mode.
   */
  inline bool single_requested(bool span, std::string_view mode) {
    return !span && (mode == "manual" || mode == "auto");
  }

  /**
   * @brief Count data and parity packets in one aligned video block without encoding it twice.
   * @param data Number of data shards, including the last partially filled one.
   * @param percent Repair percentage, or zero if disabled.
   * @param minimum Negotiated minimum number of repair shards.
   * @return Total number of packets in this block.
   */
  inline std::size_t wire_packets(std::size_t data, std::size_t percent, std::size_t minimum) {
    return data + (percent && data ? std::max(minimum, (data * percent + 99) / 100) : 0);
  }

  /**
   * @brief Spread large desktop updates over at most four milliseconds, or six during brief automatic repair.
   * @param sessions Number of streams on the shared sender.
   * @param kbps Current video budget in kilobits per second.
   * @param fps Requested frames per second.
   * @param bytes Wire packet size in bytes.
   * @param packets Total packet count including repair packets in all blocks.
   * @param recovering Temporarily smooth large bursts following a distinct lost frame.
   * @return An empty plan for small updates or a shared sender. The first batch never waits.
   */
  inline pacing_t single_pacing(unsigned sessions, int kbps, int fps, std::size_t bytes, std::size_t packets, bool recovering = false) {
    auto plan = pacing(true, sessions, kbps, fps, bytes);
    if (!plan.batch || packets <= plan.batch || packets > 4096) {
      return {};
    }
    // Limit the number of timer wakeups. Compress the entire schedule for
    // keyframes instead of sending the remaining repair packets all at once.
    const bool spread = recovering && packets >= 32;
    const std::size_t groups = spread ? 12 : 8;
    plan.limit = std::chrono::nanoseconds {spread ? std::min(6000000, 375000000 / fps) : std::min(4000000, 250000000 / fps)};
    plan.batch = std::max(plan.batch, std::min<std::size_t>(24, (packets + groups - 1) / groups));
    plan.per_packet = std::min(plan.per_packet, plan.limit / static_cast<std::int64_t>(packets));
    return plan;
  }

  /**
   * @brief Reduce tiny waits and front-loaded bursts on a single negotiated Desktop FEC block.
   * @param plan Existing per-frame schedule. No bitrate or FEC settings are changed.
   * @param packets Total data and repair packets in the block.
   * @param kbps Negotiated video budget excluding audio and FEC.
   * @param bytes Complete wire packet size.
   */
  inline void balance_desktop(pacing_t &plan, std::size_t packets, int kbps, std::size_t bytes) {
    if (!plan.batch || packets <= plan.batch || packets > 4096 || kbps <= 0 || !bytes || bytes > 65535) {
      return;
    }

    // Skip the sub-millisecond timer for updates that fit in two milliseconds
    // at the existing wire-rate estimate. Never coalesce a large update.
    const auto wire_rate = std::clamp<std::int64_t>(kbps * 5LL / 4, 8000, 800000);
    const auto bits = static_cast<std::int64_t>(bytes) * 8;
    if (packets <= 8 && bits * static_cast<std::int64_t>(packets) <= wire_rate * 2) {
      plan.batch = packets;
      return;
    }

    // Only redistribute compressed schedules. Even half the first group
    // must cover the original first interval at the estimated wire rate.
    if (packets <= 2 * plan.batch || plan.per_packet.count() * wire_rate * 2 > bits * 1000000) {
      return;
    }
    const auto tail = (packets - 1) % plan.batch + 1;
    plan.shift = std::min(plan.batch / 2, plan.batch - tail);
    plan.last_start = packets - tail - plan.shift;
  }

  /**
   * @brief Only the control thread parses reports. The encoder consumes one counter per sampling window.
   */
  struct feedback_t {
    bool adaptive {};  ///< Only an explicit automatic client may change the encoder bitrate.

    /// @brief Consume at most one slot per encoded frame without blocking the control channel.
    bool take_recovery_frame() {
      auto left = recovery_frames.load(std::memory_order_relaxed);
      return left && recovery_frames.compare_exchange_strong(left, left - 1, std::memory_order_relaxed);
    }

    unsigned reports {};  ///< Frame repair reports processed by this session's control thread.
    unsigned invalidations {};  ///< Recovery requests including repeated ranges, never used as a loss estimate.
    unsigned incomplete {};  ///< Number of distinct unrecoverable frames in session diagnostics.
    std::atomic_uint losses {};  ///< Distinct frames with too few received shards for repair.
    std::atomic_uint recovery_frames {};  ///< Short recovery budget, spent by the single video sender.
    std::atomic_int video_kbps {};  ///< Last accepted adaptive setting, or zero before reconfiguration.
    std::uint32_t last_frame {};  ///< Latest counted loss, owned by the control thread.
    bool initialized {};  ///< Whether a frame number has been observed.

    /**
     * @brief Parse a packed, big-endian SS_FRAME_FEC_STATUS. A successfully repaired block is not a loss.
     * @param data Raw status message sent by Moonlight.
     * @return True for a new unrecoverable frame.
     */
    bool report(std::string_view data) {
      if (data.size() != 21) {
        return false;
      }
      ++reports;
      const auto *p = reinterpret_cast<const unsigned char *>(data.data());
      const auto word = [p](int i) {
        return (p[i] << 8) | p[i + 1];
      };
      const auto required = word(10);
      const auto received = word(14);
      const auto parity = word(16);
      if (p[19] >= p[20] || p[20] > 4 || required == 0 || required + word(12) > 255 ||
          parity > word(12) || received + parity >= required) {
        return false;
      }
      const auto frame = (static_cast<std::uint32_t>(word(0)) << 16) | word(2);
      if (initialized && (frame == last_frame || frame - last_frame >= 0x80000000U)) {
        return false;
      }
      initialized = true;
      last_frame = frame;
      ++incomplete;
      if (adaptive) {
        recovery_frames.store(8, std::memory_order_relaxed);
        losses.fetch_add(1, std::memory_order_relaxed);
      }
      return true;
    }
  };

  /**
   * @brief Slowly restore quality after sustained recovery. Never exceed the original video budget.
   */
  struct quality_t {
    int percent = 100;  ///< Percentage of the initial video bitrate.
    unsigned healthy {};  ///< Consecutive low-loss windows.
    unsigned pressure {};  ///< Consecutive windows with significant loss.

    /**
     * @brief Evaluate a two-second sample. Sparse reports provide a lower bound on loss.
     * @param frames Number of frames encoded during the interval.
     * @param losses Number of unique unrecoverable frames reported.
     * @return Whether the hardware encoder should be updated.
     */
    bool sample(unsigned frames, unsigned losses) {
      const auto old = percent;
      if (frames < 20) {
        healthy = pressure = 0;
      } else if (losses >= 3 && losses * 100ULL >= frames * 3ULL) {
        healthy = 0;
        const bool severe = losses * 100ULL >= frames * 10ULL;
        if (++pressure >= 2 || severe) {
          percent = std::max(60, percent - (severe ? 15 : 8));
          pressure = 0;
        }
      } else {
        pressure = 0;
        if (losses * 100ULL > frames || percent == 100) {
          healthy = 0;
        } else if (++healthy >= 3) {
          percent = std::min(100, percent + 5);
          healthy = 0;
        }
      }
      return old != percent;
    }
  };
}  // namespace span_transport
