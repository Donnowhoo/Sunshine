/**
 * @file src/desktop_pointer.h
 * @brief Negotiated single-view pointer messages and bounded timing counters.
 */
#pragma once

// standard includes
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <span>
#include <string_view>

namespace desktop_pointer {
  /** @brief Only a paired Windows single-view launch may opt into this revision. */
  inline bool requested(bool single, std::string_view version) {
    return single && version == "1";
  }

  /** @brief Pointer commands on the existing reliable mouse channel. */
  enum class kind_e : std::uint32_t {
    legacy = 0,  ///< Ordinary input, handled by the standard validator.
    remote = 0x44545030,  ///< Include the host cursor in this video.
    local = 0x44545031,  ///< Client draws the cursor.
    hover = 0x44545032,  ///< Replaceable absolute position.
    exact = 0x44545033,  ///< Drag or boundary position, never merge.
    relative = 0x44545034,  ///< Ordered relative displacement on an explicitly acknowledged desktop.
    invalid = 0xffffffff  ///< Malformed extension, never dispatch.
  };

  /** @brief Decode only the negotiated wire format, checking all lengths before reading fields. */
  inline kind_e parse(std::span<const std::uint8_t> bytes) {
    using enum kind_e;
    if (bytes.size() < 8 || bytes[5] != 0x50 || bytes[6] != 0x54 || bytes[7] != 0x44) {
      return legacy;
    }
    if (bytes[0] || bytes[1] || bytes[2] || bytes[3] != bytes.size() - 4) {
      return invalid;
    }
    if (bytes.size() == 8 && (bytes[4] == 0x30 || bytes[4] == 0x31)) {
      return bytes[4] == 0x30 ? remote : local;
    }
    if (bytes.size() == 12 && bytes[4] == 0x34) {
      return relative;
    }
    if (bytes.size() != 18 || (bytes[4] != 0x32 && bytes[4] != 0x33) || bytes[12] || bytes[13]) {
      return invalid;
    }
    for (const auto offset : {8, 10}) {
      const auto coordinate = bytes[offset] * 256 + bytes[offset + 1];
      const auto extent = bytes[offset + 6] * 256 + bytes[offset + 7];
      if (extent <= 0 || extent > 32766 || coordinate > extent) {
        return invalid;
      }
    }
    return bytes[4] == 0x32 ? hover : exact;
  }

  /** @brief Timing window updated only by the serialized input consumer. */
  struct window_t {
    std::uint64_t count {};  ///< Delivered positions.
    std::uint64_t merged {};  ///< Consecutive hovers replaced at the queue tail.
    std::uint64_t waiting {};  ///< Sum of host queue times in microseconds.
    std::uint64_t peak {};  ///< Largest host queue time in microseconds.
    std::uint64_t slow {};  ///< Queue delays of at least one 60 Hz interval.
    std::uint64_t backend {};  ///< Longest call to the platform input path in microseconds.

    /** @brief Record durations without retaining input values or event timestamps. */
    void add(std::uint64_t wait_us, std::uint64_t dispatch_us, std::uint64_t skipped) {
      ++count;
      merged += skipped;
      waiting += wait_us;
      peak = std::max(peak, wait_us);
      slow += wait_us >= 16667;
      backend = std::max(backend, dispatch_us);
    }
  };

  /** @brief Each Windows transport owns its capture flag independently of display switches. */
  struct state_t {
    std::atomic<bool> visible {true};  ///< Read by this connection's capture thread.
    window_t timing {};  ///< Absolute statistics, owned by the input task.
    window_t relative_timing {};  ///< Never mix relative samples with absolute positions.
    std::chrono::steady_clock::time_point next_relative {std::chrono::steady_clock::now() + std::chrono::seconds(10)};  ///< Relative reporting boundary.
    std::chrono::steady_clock::time_point next {std::chrono::steady_clock::now() + std::chrono::seconds(10)};  ///< Next active reporting boundary.
  };
}  // namespace desktop_pointer
