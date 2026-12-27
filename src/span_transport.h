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
#include <span>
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

    /**
     * @brief Compute a deadline relative to this frame's first send, across all FEC blocks.
     * @param sent Number of packets sent in this frame.
     * @return Delay from the start of the frame.
     */
    std::chrono::nanoseconds offset(std::size_t sent) const {
      return std::min(limit, per_packet * static_cast<std::int64_t>(sent));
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
   * @param bound_tail Keep the original final batch deadline unless the client reports persistent queueing.
   * @return An empty plan for small updates or a shared sender. The first batch never waits.
   */
  inline pacing_t single_pacing(unsigned sessions, int kbps, int fps, std::size_t bytes, std::size_t packets, bool recovering = false, bool bound_tail = false) {
    auto plan = pacing(true, sessions, kbps, fps, bytes);
    if (!plan.batch || packets <= plan.batch || packets > 4096) {
      return {};
    }
    // Limit the number of timer wakeups. Compress the entire schedule for
    // keyframes instead of sending the remaining repair packets all at once.
    const bool spread = recovering && packets >= 32;
    const std::size_t groups = spread ? 12 : 8;
    const auto regular_batch = std::max(plan.batch, std::min<std::size_t>(24, (packets + 7) / 8));
    plan.limit = std::chrono::nanoseconds {spread && !bound_tail ? std::min(6000000, 375000000 / fps) : std::min(4000000, 250000000 / fps)};
    plan.batch = std::max(plan.batch, std::min<std::size_t>(24, (packets + groups - 1) / groups));
    plan.per_packet = std::min(plan.per_packet, plan.limit / static_cast<std::int64_t>(packets));
    if (spread && bound_tail && plan.batch != regular_batch) {
      const auto old_last = (packets - 1) / regular_batch * regular_batch;
      const auto new_last = (packets - 1) / plan.batch * plan.batch;
      if (new_last > old_last) {
        plan.per_packet = plan.offset(old_last) / static_cast<std::int64_t>(new_last);
      }
    }
    return plan;
  }

  /**
   * @brief Only the control thread parses reports. The encoder consumes one counter per sampling window.
   */
  struct feedback_t {
    bool adaptive {};  ///< Only an explicit automatic client may change the encoder bitrate.

    bool delay_enabled {};  ///< Only for an explicitly negotiated automatic Windows desktop stream.
    std::atomic<std::int64_t> pressure_until {};  ///< Monotonic millisecond expiry shared by control, video and encoder threads.

    /// @brief Current monotonic timestamp in milliseconds.
    static std::int64_t now_ms() {
      return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    /**
     * @brief Consume the eight-byte DTP5 signal on this session only, before input dispatch.
     * @param bytes Decrypted control-channel payload with big-endian length and little-endian magic.
     * @param now Monotonic time in milliseconds.
     * @return True only for a valid advisory signal on an eligible stream.
     */
    bool mark_delay(std::span<const std::uint8_t> bytes, std::int64_t now) {
      constexpr std::uint32_t magic = 0x44545035;  ///< Desktop pressure indication, no input or timing data.
      if (!delay_enabled || !adaptive || bytes.size() != 8 || bytes[0] || bytes[1] || bytes[2] || bytes[3] != 4 || bytes[4] != (magic & 255) || bytes[5] != ((magic >> 8) & 255) || bytes[6] != ((magic >> 16) & 255) || bytes[7] != (magic >> 24)) {
        return false;
      }
      pressure_until.store(now + 2100, std::memory_order_relaxed);
      return true;
    }

    /**
     * @brief Count each fresh advisory at most once across encoder sampling intervals.
     * @param now Monotonic timestamp in milliseconds.
     * @param seen Last expiry observed by this encoder.
     * @return True for a fresh negotiated advisory.
     */
    bool consume_delay(std::int64_t now, std::int64_t &seen) const {
      const auto until = pressure_until.load(std::memory_order_relaxed);
      const bool fresh = delay_enabled && adaptive && until > now && until != seen;
      seen = until;
      return fresh;
    }

    /// @brief Check the short feedback lease without extending it or sending probes.
    bool under_pressure(std::int64_t now) const {
      return delay_enabled && adaptive && pressure_until.load(std::memory_order_relaxed) > now;
    }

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
    std::int64_t next_cut {};  ///< Earliest subsequent transit-based cut, in steady milliseconds.
    std::int64_t hold_until {};  ///< Do not restore bitrate while the queue is draining.

    /**
     * @brief Act on a new queue signal immediately without shortening the loss accounting interval.
     * @param now Monotonic time in milliseconds.
     * @param fresh A new negotiated delay indication for this encoder.
     * @param due Whether the normal two-second loss window has ended.
     * @param frames Frames in the loss window.
     * @param losses Distinct missing frames, consumed only at the end of a window.
     * @return Whether to reconfigure the encoder once for this frame.
     */
    bool control(std::int64_t now, bool fresh, bool due, unsigned frames, unsigned losses) {
      if (fresh) {
        healthy = 0;
        hold_until = now + 2100;
      }
      if (due && frames >= 20 && losses >= 3 && losses * 100ULL >= frames * 3ULL) {
        // Let loss recovery cut more deeply, but do not stack two cuts on this frame.
        if (sample(frames, losses)) {
          next_cut = now + 750;
          return true;
        }
      } else if (due) {
        if (now >= hold_until && !fresh) {
          return sample(frames, losses);
        }
        pressure = 0;
      }
      if (!fresh || now < next_cut || percent <= 75) {
        return false;
      }
      next_cut = now + 750;
      percent = std::max(75, percent - 8);
      return true;
    }

    /**
     * @brief Evaluate a two-second sample. Sparse reports provide a lower bound on loss.
     * @param frames Number of frames encoded during the interval.
     * @param losses Number of unique unrecoverable frames reported.
     * @param delayed Sustained loaded RTT increase validated by a negotiated desktop client.
     * @return Whether the hardware encoder should be updated.
     */
    bool sample(unsigned frames, unsigned losses, bool delayed = false) {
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
      } else if (delayed) {
        healthy = pressure = 0;
        // A client can only slow its own automatic stream. Loss control can still go lower.
        if (percent > 75) {
          percent = std::max(75, percent - 8);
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
