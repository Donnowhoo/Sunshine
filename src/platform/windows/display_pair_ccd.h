/**
 * @file src/platform/windows/display_pair_ccd.h
 * @brief Plan complete Windows display layouts from registered monitor interface paths.
 */
#pragma once

// standard includes
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

// platform includes
#include <windows.h>

// local includes
#include "src/display_pair_policy.h"

namespace display_pair {
  /// @brief Interface paths distinguish even two EDID-identical dongles connected on different ports.
  using id_t = std::array<wchar_t, 128>;

  /// @brief Original source location and exact output timing, without boot-specific adapter IDs.
  struct panel_t {
    id_t id {};  ///< Physical target identity.
    UINT32 source_id {};  ///< Preferred source, subject to current route availability.
    DISPLAYCONFIG_SOURCE_MODE source {};  ///< Original desktop position and geometry.
    DISPLAYCONFIG_TARGET_MODE target {};  ///< Original signal timing.
    DISPLAYCONFIG_SCALING scaling {};  ///< Original scaling.
  };

  /// @brief Private, local versioned registration. No device path is exposed in serverinfo.
  struct profile_t {
    std::uint32_t version {1};  ///< Format version.
    std::array<panel_t, 2> panels {};  ///< Primary first, then secondary.
    std::array<id_t, 2> dongles {};  ///< Explicitly approved pair.
    std::uint32_t flags {};  ///< Standby and power history across restarts.

    /// @brief Require either a complete physical snapshot or a complete four-device enrollment.
    bool valid() const {
      if (version != 1 || flags > 7 || panels[0].source_id == panels[1].source_id ||
          panels[0].source.position.x != 0 || panels[0].source.position.y != 0 ||
          (!panels[1].source.position.x && !panels[1].source.position.y)) {
        return false;
      }
      for (const auto &p : panels) {
        if (!p.source.width || !p.source.height || p.source.width > 32768 || p.source.height > 32768) {
          return false;
        }
      }
      const std::array ids {panels[0].id, panels[1].id, dongles[0], dongles[1]};
      if (bool(ids[2][0]) != bool(ids[3][0])) {
        return false;
      }
      const auto count = ids[2][0] ? 4u : 2u;
      for (unsigned i = 0; i < count; ++i) {
        if (!ids[i][0] || ids[i].back()) {
          return false;
        }
        for (unsigned j = 0; j < i; ++j) {
          if (ids[i] == ids[j]) {
            return false;
          }
        }
      }
      return true;
    }
  };

  /// @brief A CCD mode array with paths indexing it.
  struct layout_t {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;  ///< Active paths or possible routes.
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;  ///< Source and target modes.
  };

  /// @brief Compare adapter IDs only within the same scan or transaction.
  inline bool same_adapter(LUID a, LUID b) {
    return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
  }

  /// @brief All available source routes to one output.
  struct output_t {
    id_t id {};  ///< Current device interface.
    std::wstring name;  ///< Friendly label for local confirmation.
    std::vector<DISPLAYCONFIG_PATH_INFO> routes;  ///< Possible source assignments.

    /// @brief Current adapter, valid after successful enumeration.
    LUID adapter() const {
      return routes.front().targetInfo.adapterId;
    }

    /// @brief Find the unique active route, if one exists.
    const DISPLAYCONFIG_PATH_INFO *active() const {
      for (const auto &route : routes) {
        if (route.flags & DISPLAYCONFIG_PATH_ACTIVE) {
          return &route;
        }
      }
      return nullptr;
    }
  };

  /// @brief Coherent CCD snapshot. A failed query never becomes an empty snapshot.
  struct inventory_t {
    std::vector<output_t> outputs;  ///< One entry per connected output.
    layout_t raw;  ///< Original data for recovery.

    /// @brief Resolve a registered target against this scan only.
    const output_t *find(const id_t &id) const {
      for (const auto &o : outputs) {
        if (o.id == id) {
          return &o;
        }
      }
      return nullptr;
    }

    /// @brief Require the same adapter for all enrolled displays and reject unexpected devices.
    bool known(const profile_t &p) const {
      for (const auto &o : outputs) {
        if (o.routes.empty() || !same_adapter(o.routes.front().targetInfo.adapterId, outputs.front().routes.front().targetInfo.adapterId) ||
            (o.id != p.panels[0].id && o.id != p.panels[1].id && o.id != p.dongles[0] && o.id != p.dongles[1])) {
          return false;
        }
      }
      return !outputs.empty();
    }

    /// @brief Accept exactly two independent sources. A clone cannot provide a dual desktop.
    choice_e current(const profile_t &p) const {
      if (std::count_if(outputs.begin(), outputs.end(), [](const auto &o) {
            return o.active() != nullptr;
          }) != 2) {
        return choice_e::hold;
      }
      const auto matches = [this](const auto &a, const auto &b) {
        const auto *x = find(a);
        const auto *y = find(b);
        return x && y && x->active() && y->active() &&
               x->active()->sourceInfo.id != y->active()->sourceInfo.id;
      };
      if (matches(p.panels[0].id, p.panels[1].id)) {
        return choice_e::physical;
      }
      if (matches(p.dongles[0], p.dongles[1])) {
        return choice_e::dummy;
      }
      return choice_e::hold;
    }

    /// @brief Resolve the desktop source independently of the scaled target signal.
    const DISPLAYCONFIG_SOURCE_MODE *source(const DISPLAYCONFIG_PATH_INFO &path) const {
      if (path.sourceInfo.modeInfoIdx >= raw.modes.size()) {
        return nullptr;
      }
      const auto &m = raw.modes[path.sourceInfo.modeInfoIdx];
      if (m.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE || m.id != path.sourceInfo.id || !same_adapter(m.adapterId, path.sourceInfo.adapterId) || !m.sourceMode.width || !m.sourceMode.height) {
        return nullptr;
      }
      return &m.sourceMode;
    }

    /**
     * @brief Verify the two previous capture names against the live enrolled standby desktop.
     * @param p Registration identities copied before the scan.
     * @param names Previously capturable DXGI outputs, in their original order.
     * @param lookup Resolve a live CCD source to its GDI name, or an empty string on failure.
     * @return True only for an intact, extended pair with both names still present.
     */
    template<class Lookup>
    bool standby_capture(const profile_t &p, const std::vector<std::string> &names, Lookup lookup) const {
      if (names.size() != 2 || names[0].empty() || names[1].empty() || names[0] == names[1] || raw.paths.size() != 2 || !known(p) || current(p) != choice_e::dummy) {
        return false;
      }
      unsigned matched = 0;
      for (const auto &id : p.dongles) {
        const auto &r = *find(id)->active();
        if (!source(r) || !r.targetInfo.targetAvailable || r.targetInfo.rotation != DISPLAYCONFIG_ROTATION_IDENTITY) {
          return false;
        }
        const auto name = lookup(r.sourceInfo);
        matched |= name == names[0] ? 1u : name == names[1] ? 2u :
                                                              0u;
      }
      return matched == 3;
    }

    /// @brief Detect a known timing mismatch only. Unknown timings must not cause blind writes.
    bool standby_drift(const profile_t &p) const {
      if (current(p) != choice_e::dummy || !known(p)) {
        return false;
      }
      bool mismatch = false;
      for (const auto &id : p.dongles) {
        const auto &path = *find(id)->active();
        const auto &rate = path.targetInfo.refreshRate;
        if (!source(path) || path.targetInfo.rotation != DISPLAYCONFIG_ROTATION_IDENTITY || !rate.Numerator || !rate.Denominator) {
          return false;
        }
        // Nominal 60 and 60000/1001 are both normal. Allow small clock rounding.
        const auto mhz = std::uint64_t(rate.Numerator) * 1000 / rate.Denominator;
        mismatch |= mhz < 59800 || mhz > 60200;
      }
      return mismatch;
    }

    /// @brief Compare active desktop modes by stable panel path, not by reusable Windows source numbers.
    bool restored(const profile_t &p) const {
      if (current(p) != choice_e::physical) {
        return false;
      }
      for (const auto &panel : p.panels) {
        const auto &r = *find(panel.id)->active();
        if (r.sourceInfo.modeInfoIdx >= raw.modes.size() || r.targetInfo.modeInfoIdx >= raw.modes.size() ||
            r.targetInfo.rotation != DISPLAYCONFIG_ROTATION_IDENTITY) {
          return false;
        }
        const auto &src = raw.modes[r.sourceInfo.modeInfoIdx];
        const auto &dst = raw.modes[r.targetInfo.modeInfoIdx];
        if (src.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE || dst.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_TARGET ||
            src.id != r.sourceInfo.id || dst.id != r.targetInfo.id) {
          return false;
        }
        const auto &a = src.sourceMode;
        const auto &b = panel.source;
        const auto &active = dst.targetMode.targetVideoSignalInfo;
        const auto &saved = panel.target.targetVideoSignalInfo;
        if (a.width != b.width || a.height != b.height || a.position.x != b.position.x || a.position.y != b.position.y ||
            active.activeSize.cx != saved.activeSize.cx || active.activeSize.cy != saved.activeSize.cy ||
            std::uint64_t(active.vSyncFreq.Numerator) * saved.vSyncFreq.Denominator !=
              std::uint64_t(saved.vSyncFreq.Numerator) * active.vSyncFreq.Denominator ||
            (saved.vSyncFreq.Denominator && !active.vSyncFreq.Denominator)) {
          return false;
        }
      }
      return true;
    }

    /// @brief Reject unplug, target ID reassignment or active-source changes during validation.
    bool still_matches(const inventory_t &other) const {
      if (outputs.size() != other.outputs.size()) {
        return false;
      }
      for (const auto &o : outputs) {
        const auto *n = other.find(o.id);
        if (!n || n->routes.empty() || o.routes.empty()) {
          return false;
        }
        const auto &a = o.routes.front().targetInfo;
        const auto &b = n->routes.front().targetInfo;
        if (!same_adapter(a.adapterId, b.adapterId) || a.id != b.id ||
            bool(o.active()) != bool(n->active()) || (o.active() && o.active()->sourceInfo.id != n->active()->sourceInfo.id)) {
          return false;
        }
      }
      return true;
    }

    /// @brief Capture two physical extended outputs before attaching either dongle.
    profile_t snapshot() const {
      profile_t p {};
      if (outputs.size() != 2) {
        throw std::runtime_error("Connect only the two physical monitors in extended mode.");
      }
      for (unsigned i = 0; i < 2; ++i) {
        const auto *r = outputs[i].active();
        if (!r || r->targetInfo.rotation != DISPLAYCONFIG_ROTATION_IDENTITY) {
          throw std::runtime_error("Both physical monitors must be active and unrotated.");
        }
        const auto &s = raw.modes.at(r->sourceInfo.modeInfoIdx);
        const auto &t = raw.modes.at(r->targetInfo.modeInfoIdx);
        if (s.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE || t.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_TARGET ||
            s.id != r->sourceInfo.id || t.id != r->targetInfo.id) {
          throw std::runtime_error("Invalid display modes.");
        }
        p.panels[i] = {outputs[i].id, s.id, s.sourceMode, t.targetMode, r->targetInfo.scaling};
      }
      if (p.panels[1].source.position.x == 0 && p.panels[1].source.position.y == 0) {
        std::swap(p.panels[0], p.panels[1]);
      }
      if (!p.valid() || !known(p)) {
        throw std::runtime_error("Use two extended displays on the same GPU.");
      }
      return p;
    }

    /// @brief Select exactly two additional outputs, without treating an unknown device as a dongle later.
    bool enroll(profile_t &p) const {
      if (outputs.size() != 4 || !find(p.panels[0].id) || !find(p.panels[1].id)) {
        return false;
      }
      auto next = p;
      unsigned i = 0;
      for (const auto &o : outputs) {
        if (o.id != p.panels[0].id && o.id != p.panels[1].id) {
          if (i >= 2) {
            return false;
          }
          next.dongles[i++] = o.id;
        }
      }
      if (i != 2 || !next.valid() || !known(next)) {
        return false;
      }
      std::sort(next.dongles.begin(), next.dongles.end());
      p = next;
      return true;
    }
  };

  /// @brief Find a Windows-validated, same-GPU extended layout. Never submit a one-output fallback.
  template<class Validate>
  std::optional<layout_t> plan(const inventory_t &map, const profile_t &p, choice_e pair, Validate validate) {
    if (pair == choice_e::hold || !map.known(p)) {
      return std::nullopt;
    }
    const bool real = pair == choice_e::physical;
    const auto *left = map.find(real ? p.panels[0].id : p.dongles[0]);
    const auto *right = map.find(real ? p.panels[1].id : p.dongles[1]);
    if (!left || !right) {
      return std::nullopt;
    }
    // Keep the saved desktop size first. Windows may otherwise select 30 Hz
    // for an inactive target even when the driver accepts 60 Hz on both.
    constexpr std::array<DISPLAYCONFIG_RATIONAL, 3> rates {{{60, 1}, {60000, 1001}, {0, 0}}};
    for (int width : {-1, 0, 1920, 1280}) {
      if ((real && width > 0) || (!real && width < 0)) {
        continue;
      }
      for (const auto &rate : rates) {
        if (real && rate.Numerator) {
          continue;
        }
        for (int cost = 0; cost <= 2; ++cost) {
          for (const auto &a : left->routes) {
            for (const auto &b : right->routes) {
              if (a.sourceInfo.id == b.sourceInfo.id || !a.targetInfo.targetAvailable || !b.targetInfo.targetAvailable ||
                  (a.sourceInfo.id != p.panels[0].source_id) + (b.sourceInfo.id != p.panels[1].source_id) != cost) {
                continue;
              }
              layout_t candidate {{a, b}, std::vector<DISPLAYCONFIG_MODE_INFO>(width < 0 ? 4 : 2)};
              for (unsigned i = 0; i < 2; ++i) {
                auto &r = candidate.paths[i];
                const auto &panel = p.panels[i];
                r.flags = DISPLAYCONFIG_PATH_ACTIVE;
                r.sourceInfo.statusFlags = r.targetInfo.statusFlags = 0;
                r.sourceInfo.modeInfoIdx = i;
                r.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
                r.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
                r.targetInfo.scaling = DISPLAYCONFIG_SCALING_PREFERRED;
                r.targetInfo.refreshRate = rate;
                r.targetInfo.scanLineOrdering = rate.Numerator ? DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE : DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;
                auto &s = candidate.modes[i];
                s.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
                s.id = r.sourceInfo.id;
                s.adapterId = r.sourceInfo.adapterId;
                s.sourceMode = panel.source;
                if (width > 0) {
                  s.sourceMode.width = width;
                  s.sourceMode.height = width * 9 / 16;
                  s.sourceMode.position = {i == 0 ? 0L : (panel.source.position.x < 0 ? -width : width), 0};
                } else if (width < 0) {
                  auto &t = candidate.modes[i + 2];
                  t.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
                  t.id = r.targetInfo.id;
                  t.adapterId = r.targetInfo.adapterId;
                  t.targetMode = panel.target;
                  r.targetInfo.modeInfoIdx = i + 2;
                  r.targetInfo.scaling = panel.scaling;
                }
              }
              if (validate(candidate)) {
                return candidate;
              }
            }
          }
        }
      }
    }
    return std::nullopt;
  }

  /// @brief Preserve the exact two active desktop sizes and positions during an idle timing correction.
  template<class Desktop, class Allowed>
  bool repair_standby(Desktop &desktop, const inventory_t &map, const profile_t &p, Allowed allowed) {
    if (!map.standby_drift(p)) {
      return false;
    }
    constexpr std::array<DISPLAYCONFIG_RATIONAL, 2> rates {{{60, 1}, {60000, 1001}}};
    for (const auto &rate : rates) {
      layout_t candidate;
      for (const auto &id : p.dongles) {
        auto path = *map.find(id)->active();
        auto mode = map.raw.modes[path.sourceInfo.modeInfoIdx];
        path.flags = DISPLAYCONFIG_PATH_ACTIVE;
        path.sourceInfo.modeInfoIdx = static_cast<UINT32>(candidate.modes.size());
        path.sourceInfo.statusFlags = path.targetInfo.statusFlags = 0;
        path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        path.targetInfo.refreshRate = rate;
        path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
        path.targetInfo.scaling = DISPLAYCONFIG_SCALING_PREFERRED;
        candidate.paths.emplace_back(path);
        candidate.modes.emplace_back(mode);
      }
      if (!desktop.submit(candidate, true)) {
        continue;
      }
      const auto fresh = desktop.read(true);
      if (!map.still_matches(fresh) || !fresh.standby_drift(p)) {
        return false;
      }
      for (const auto &id : p.dongles) {
        const auto &before = *map.find(id)->active();
        const auto &after = *fresh.find(id)->active();
        const auto &a = *map.source(before);
        const auto &b = *fresh.source(after);
        const auto &old_rate = before.targetInfo.refreshRate;
        const auto &new_rate = after.targetInfo.refreshRate;
        if (a.width != b.width || a.height != b.height || a.position.x != b.position.x || a.position.y != b.position.y ||
            a.pixelFormat != b.pixelFormat || old_rate.Numerator != new_rate.Numerator || old_rate.Denominator != new_rate.Denominator) {
          return false;
        }
      }
      return allowed() && desktop.submit(candidate, false);
    }
    return false;
  }

  /// @brief Activate only a validated complete pair. Roll back an unexpected post-apply topology.
  template<class Desktop, class Allowed>
  bool transition(Desktop &desktop, const inventory_t &all, const profile_t &p, choice_e pair, bool restore, Allowed allowed) {
    if (pair == choice_e::hold || !all.known(p)) {
      return false;
    }
    if ((!restore && all.current(p) == pair) || (pair == choice_e::physical && all.restored(p))) {
      return true;
    }
    const auto previous = desktop.read(false);
    // Windows can report no active paths between unplugging the panels and enabling
    // the standby outputs. Require agreement with the complete device inventory.
    const auto active_count = std::count_if(all.outputs.begin(), all.outputs.end(), [](const auto &o) {
      return o.active() != nullptr;
    });
    if (previous.outputs.size() != static_cast<std::size_t>(active_count)) {
      return false;
    }
    for (const auto &o : previous.outputs) {
      const auto *active = all.find(o.id);
      if (!active || !active->active() || !o.active() || active->active()->sourceInfo.id != o.active()->sourceInfo.id ||
          active->active()->targetInfo.id != o.active()->targetInfo.id || !same_adapter(active->adapter(), o.adapter())) {
        return false;
      }
    }
    auto target = plan(all, p, pair, [&](auto &layout) {
      return desktop.submit(layout, true);
    });
    if (!target || !all.still_matches(desktop.read(true))) {
      return false;
    }
    if (!allowed() || !desktop.submit(*target, false)) {
      return false;
    }
    try {
      if (desktop.read(false).current(p) == pair) {
        return true;
      }
    } catch (const std::exception &) {
      // A hotplug between apply and verify can temporarily invalidate active paths.
    }
    const auto now = desktop.read(true);
    if (!now.known(p)) {
      return false;
    }
    // A mixed desktop observed during hotplug is not a valid recovery point.
    // Leave a visible desktop for the bounded retry instead of flashing three
    // outputs a second time. Preserve emergency rollback if all outputs vanished.
    if (previous.outputs.size() > 2 && std::any_of(now.outputs.begin(), now.outputs.end(), [](const auto &o) {
          return o.active() != nullptr;
        })) {
      return false;
    }
    for (const auto &o : previous.outputs) {
      const auto *n = now.find(o.id);
      if (!n || !same_adapter(n->adapter(), o.adapter()) ||
          std::none_of(n->routes.begin(), n->routes.end(), [&](const auto &r) {
            return r.targetInfo.id == o.active()->targetInfo.id && r.sourceInfo.id == o.active()->sourceInfo.id;
          })) {
        return false;
      }
    }
    auto recovery = previous.raw;
    if (!recovery.paths.empty() && desktop.submit(recovery, true)) {
      desktop.submit(recovery, false);
    }
    return false;
  }

  /// @brief Explicit enrollment and isolated tests already own their display transaction.
  template<class Desktop>
  bool transition(Desktop &desktop, const inventory_t &all, const profile_t &p, choice_e pair, bool restore) {
    return transition(desktop, all, p, pair, restore, []() {
      return true;
    });
  }
}  // namespace display_pair
