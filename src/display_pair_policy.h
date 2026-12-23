/**
 * @file src/display_pair_policy.h
 * @brief Decide which pair owns the Windows desktop without touching any devices.
 */
#pragma once

// standard includes
#include <cstdint>

namespace display_pair {
  /// @brief Hold keeps the current desktop intact.
  enum class choice_e {
    hold,  ///< Do not change any paths.
    physical,  ///< Both real monitors are available.
    dummy  ///< Both registered dongles are available.
  };

  /// @brief Offer signal-only switching only if both destinations are present and one is verified active.
  constexpr bool direct_power(bool known, unsigned physical, unsigned dummy, choice_e verified) {
    return known && physical == 2 && dummy == 2 && verified != choice_e::hold;
  }

  /// @brief Bound the quiet period for transient panels without sleeping in the display scheduler.
  struct recovery_t {
    std::uint64_t busy_until {};  ///< Deadline for one uninterrupted BrightControl operation.
    std::uint64_t wake_until {};  ///< Watch for re-enumeration only immediately after returning to physical panels.
    std::uint64_t repair_after {};  ///< One deadline shared by notifications for the same unstable state.

    /// @brief Begin a limited observation window after the initial physical desktop is available.
    void wake(std::uint64_t now) {
      wake_until = now + 7000;
      repair_after = 0;
    }

    /// @brief Is this notification close enough to wake to be a re-enumeration?
    bool waking(std::uint64_t now) const {
      return now < wake_until;
    }

    /// @brief Return milliseconds until another inventory check, or zero for immediate handling.
    unsigned wait_ms(std::uint64_t now, bool busy, bool command, bool visible, bool disturbed, bool missing_panel = false) {
      if (!busy) {
        busy_until = 0;
      } else if (!busy_until) {
        busy_until = now + 6000;
      }
      if (command || !visible) {
        repair_after = 0;
        return 0;
      }
      if (now < busy_until) {
        return 350;
      }
      if (!disturbed || !waking(now)) {
        repair_after = 0;
        return 0;
      }
      // A link can disappear briefly after the first successful wake. Leave a
      // visible desktop alone until a device notification or the wake deadline.
      if (missing_panel) {
        return static_cast<unsigned>(wake_until - now);
      }
      if (!repair_after) {
        repair_after = now + 1300;
      }
      return now < repair_after ? static_cast<unsigned>(repair_after - now) : 0;
    }
  };

  /// @brief Per-host power and connection history, serialized by the monitor worker.
  struct policy_t {
    bool off {};  ///< Confirmed explicit standby even if EDID is still available.
    bool standby {};  ///< Keep the standby pair until both primary panels return.
    bool missing {};  ///< Both physical connectors were observed absent.
    choice_e previous {};  ///< Last complete Windows layout seen with all devices present.

    /// @brief Record an explicit pair power command.
    void power(bool on) {
      off = !on;
      missing = false;
      previous = choice_e::hold;
    }

    /// @brief Choose a pair only from an unambiguous, complete inventory.
    choice_e select(unsigned physical, unsigned dummy, bool unknown, choice_e active = choice_e::hold, bool detect_manual = true) {
      if (unknown) {
        return choice_e::hold;
      }
      if (detect_manual && physical == 2 && dummy == 2 && active != choice_e::hold) {
        if (previous == choice_e::physical && active == choice_e::dummy && !missing) {
          power(false);
        } else if (previous == choice_e::dummy && active == choice_e::physical) {
          power(true);
        }
        previous = active;
      }
      if (physical == 0) {
        missing = true;
      } else if (physical == 2 && missing) {
        power(true);
      }
      if (off || physical == 0 || (physical == 1 && standby)) {
        if (dummy != 2) {
          return choice_e::hold;
        }
        standby = true;
        return choice_e::dummy;
      }
      if (physical != 2) {
        return choice_e::hold;
      }
      standby = false;
      return choice_e::physical;
    }
  };
}  // namespace display_pair
