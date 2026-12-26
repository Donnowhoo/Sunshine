/**
 * @file src/platform/windows/display_pair.h
 * @brief Opt-in physical and standby display pairs owned by the Windows Sunshine process.
 */
#pragma once

// standard includes
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace display_pair {
  /// @brief Explicit local tray commands. No network endpoint can enroll or replace a display.
  enum class action_e {
    snapshot,  ///< Remember the two original extended panels.
    enroll,  ///< Confirm the only two newly attached devices.
    standby,  ///< Manually signal that both real panels are off.
    wake,  ///< Request primary layout recovery.
    disable,  ///< Disarm after the original layout has returned.
    status  ///< Display the last result and recovery shortcut.
  };

  /// @brief Serialize display transitions. Pass true if no session owns the current display mode.
  using serialize_t = void (*)(const std::function<void(bool)> &);
  /// @brief Write a diagnostic to the existing application log.
  using report_t = void (*)(const char *);

  /// @brief Open an existing registration. A host without one has no background worker.
  void init(const std::filesystem::path &directory, serialize_t serialize, report_t report);
  /// @brief Stop listening before the application tears down its display manager.
  void shutdown();
  /// @brief Handle an interactive request from the local Windows tray.
  void manage(action_e action);
  /// @brief Return true only while a registered pair controller is running.
  bool enabled();
  /// @brief Check whether a preset on the same two registered standby outputs allows a direct capture reopen.
  bool can_reopen_standby(const std::vector<std::string> &names);
  /// @brief Wait only for a current BrightControl write on an already enrolled pair.
  bool settle_standby(const std::function<bool()> &live);
  /// @brief Revision of the verified monitor pair, even when Windows reuses the same display names.
  unsigned long long capture_generation();
}  // namespace display_pair
