/**
 * @file src/display_pair_policy.h
 * @brief Decide which pair owns the Windows desktop without touching any devices.
 */
#pragma once

namespace display_pair {
  /// @brief Hold keeps the current desktop intact.
  enum class choice_e {
    hold,  ///< Do not change any paths.
    physical,  ///< Both real monitors are available.
    dummy  ///< Both registered dongles are available.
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
    choice_e select(unsigned physical, unsigned dummy, bool unknown, choice_e active = choice_e::hold) {
      if (unknown) {
        return choice_e::hold;
      }
      if (physical == 2 && dummy == 2 && active != choice_e::hold) {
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
