/**
 * @file src/platform/windows/display_pair.cpp
 * @brief Windows desktop pair switching inside Sunshine. No helper process or polling of DDC.
 */
#include "display_pair.h"

// standard includes
#include <atomic>
#include <chrono>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>

// local includes
#include "display_pair_ccd.h"

// platform includes
#include <sddl.h>

namespace display_pair {
  namespace {
    using namespace std::chrono_literals;
    constexpr auto title = L"Sunshine - Dual monitor pair";  ///< Local prompts, never network input.
    constexpr UINT refresh_message = WM_APP + 31;  ///< Coalesced hotplug notification.
    constexpr UINT_PTR debounce_timer = 1;  ///< One-shot display change debounce.
    constexpr UINT_PTR reconnect_timer = 2;  ///< Active only while waiting for missing connectors.

    std::atomic<unsigned long long> generation {};  ///< Invalidate cached dual capture after a verified change.

    /// @brief CCD implementation, kept separate from decision logic for test isolation.
    struct desktop_t {
      /// @brief Fail closed on a partial inventory. Inactive outputs can still have usable routes.
      inventory_t read(bool all) const {
        const UINT32 flags = all ? QDC_ALL_PATHS : QDC_ONLY_ACTIVE_PATHS;
        for (unsigned attempt = 0; attempt < 4; ++attempt) {
          UINT32 paths = 0, modes = 0;
          if (GetDisplayConfigBufferSizes(flags, &paths, &modes) != ERROR_SUCCESS || (all && !paths) || paths > 8192 || modes > 16384) {
            throw std::runtime_error("Cannot enumerate the console desktop.");
          }
          inventory_t scan;
          if (!paths) {
            return scan;
          }
          scan.raw.paths.resize(paths);
          scan.raw.modes.resize(modes);
          const auto status = QueryDisplayConfig(flags, &paths, scan.raw.paths.data(), &modes, scan.raw.modes.data(), nullptr);
          if (status == ERROR_INSUFFICIENT_BUFFER) {
            continue;
          }
          if (status != ERROR_SUCCESS) {
            throw std::runtime_error("Display paths are unavailable.");
          }
          scan.raw.paths.resize(paths);
          scan.raw.modes.resize(modes);
          for (const auto &r : scan.raw.paths) {
            const auto &target = r.targetInfo;
            if (!target.targetAvailable && !(r.flags & DISPLAYCONFIG_PATH_ACTIVE)) {
              continue;
            }
            if (!target.targetAvailable || !same_adapter(r.sourceInfo.adapterId, target.adapterId)) {
              throw std::runtime_error("Display topology is changing.");
            }
            auto found = std::find_if(scan.outputs.begin(), scan.outputs.end(), [&](const auto &o) {
              return same_adapter(o.adapter(), target.adapterId) && o.routes.front().targetInfo.id == target.id;
            });
            if (found == scan.outputs.end()) {
              DISPLAYCONFIG_TARGET_DEVICE_NAME name {};
              name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(name), target.adapterId, target.id};
              if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS || !name.monitorDevicePath[0]) {
                throw std::runtime_error("An output has no stable display path.");
              }
              output_t next {};
              std::copy_n(name.monitorDevicePath, next.id.size() - 1, next.id.begin());
              if (scan.find(next.id)) {
                throw std::runtime_error("Ambiguous monitor identity.");
              }
              next.name = name.monitorFriendlyDeviceName;
              next.routes.push_back(r);
              scan.outputs.emplace_back(std::move(next));
            } else {
              if (found->active() && (r.flags & DISPLAYCONFIG_PATH_ACTIVE)) {
                throw std::runtime_error("Multiple active output paths.");
              }
              found->routes.push_back(r);
            }
          }
          return scan;
        }
        throw std::runtime_error("Display enumeration did not settle.");
      }

      /// @brief Validate or apply complete layouts without altering the Windows persistence database.
      bool submit(layout_t &layout, bool validate) const {
        if (layout.paths.empty() || layout.modes.empty()) {
          return false;
        }
        return SetDisplayConfig(static_cast<UINT32>(layout.paths.size()), layout.paths.data(), static_cast<UINT32>(layout.modes.size()), layout.modes.data(), SDC_USE_SUPPLIED_DISPLAY_CONFIG | (validate ? SDC_VALIDATE : SDC_APPLY)) == ERROR_SUCCESS;
      }
    };

    /// @brief Registration is private to the local host and independent of the native mode restore journal.
    std::optional<profile_t> load(const std::filesystem::path &path) {
      static_assert(std::is_trivially_copyable_v<profile_t>);
      std::ifstream in(path, std::ios::binary);
      profile_t p {};
      if (!in.read(reinterpret_cast<char *>(&p), sizeof(p)) || in.peek() != std::char_traits<char>::eof() || !p.valid()) {
        return std::nullopt;
      }
      return p;
    }

    /// @brief Replace the registration only after writing and reading back the entire record.
    void store(const std::filesystem::path &path, const profile_t &p) {
      auto temp = path;
      temp += L".tmp";
      std::ofstream out(temp, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char *>(&p), sizeof(p));
      out.close();
      if (!out || !load(temp) || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        throw std::runtime_error("Cannot save the local display registration.");
      }
    }

    /// @brief RAII for Windows events. The interactive local sender needs only signal and wait rights.
    struct signal_t {
      HANDLE handle {};  ///< Owned by this Sunshine instance.

      explicit signal_t(bool manual, const wchar_t *name = nullptr) {
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (name && !ConvertStringSecurityDescriptorToSecurityDescriptorW(
                      L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x00100002;;;IU)",
                      SDDL_REVISION_1,
                      &descriptor,
                      nullptr
                    )) {
          throw std::runtime_error("Cannot create local display event permissions.");
        }
        SECURITY_ATTRIBUTES attrs {sizeof(attrs), descriptor, FALSE};
        SetLastError(ERROR_SUCCESS);
        handle = CreateEventW(name ? &attrs : nullptr, manual, FALSE, name);
        const auto status = GetLastError();
        if (descriptor) {
          LocalFree(descriptor);
        }
        if (!handle || (name && status == ERROR_ALREADY_EXISTS)) {
          if (handle) {
            CloseHandle(handle);
          }
          throw std::runtime_error("Another display controller owns the local events.");
        }
      }

      signal_t(const signal_t &) = delete;
      signal_t &operator=(const signal_t &) = delete;

      ~signal_t() {
        CloseHandle(handle);
      }
    };

    /// @brief Optional extension. A name conflict must not disable the existing recovery hotkey.
    struct direct_link_t {
      signal_t topology {true, L"Local\\Donnowhoo.DualMonitor.TopologyOnly.v1"};  ///< Skip per-panel power commands.
      signal_t standby {true, L"Local\\Donnowhoo.DualMonitor.StandbyReady.v1"};  ///< Both registered dongles are active.

      ~direct_link_t() {
        ResetEvent(topology.handle);
        ResetEvent(standby.handle);
      }
    };

    /// @brief A hidden top-level window receives broadcast changes, unlike a message-only window.
    LRESULT CALLBACK window_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
      if (msg == WM_DISPLAYCHANGE || msg == WM_DEVICECHANGE || (msg == WM_POWERBROADCAST && wp == PBT_APMRESUMEAUTOMATIC)) {
        SetTimer(window, debounce_timer, 250, nullptr);
      } else if (msg == WM_TIMER && (wp == debounce_timer || wp == reconnect_timer)) {
        if (wp == debounce_timer) {
          KillTimer(window, debounce_timer);
        }
        PostThreadMessageW(GetCurrentThreadId(), refresh_message, 0, 0);
        return 0;
      }
      return DefWindowProcW(window, msg, wp, lp);
    }

    /// @brief All CCD actions run on a single worker, including device arrival and wake requests.
    class worker_t {
    public:
      signal_t stop {true};  ///< Interrupt an infinite idle wait.
      signal_t off {false, L"Local\\Donnowhoo.DualMonitor.PairOff.v1"};  ///< Both panels in standby.
      signal_t on {false, L"Local\\Donnowhoo.DualMonitor.PairOn.v1"};  ///< Wake requested before DDC.
      signal_t ready {true, L"Local\\Donnowhoo.DualMonitor.PhysicalReady.v1"};  ///< Physical desktop verified.
      signal_t busy {true, L"Local\\Donnowhoo.DualMonitor.PowerBusy.v1"};  ///< BrightControl owns an in-flight whole-pair power command.
      std::optional<direct_link_t> link;  ///< Open only on the enrolled monitor worker.
      std::atomic<bool> hotkey {};  ///< Availability of the local recovery shortcut.
      std::atomic<const wchar_t *> status {L"Checking monitors."};  ///< Local status, no monitor identifiers.

      /// @brief Start only after enrollment.
      worker_t(profile_t p, std::filesystem::path file, serialize_t serialize, report_t log):
          profile(p),
          path(std::move(file)),
          exclusive(serialize),
          report(log),
          policy {bool(p.flags & 1), bool(p.flags & 2), bool(p.flags & 4), choice_e::hold},
          thread([this]() {
            run();
          }) {}

      ~worker_t() {
        SetEvent(stop.handle);
        thread.join();
      }

    private:
      profile_t profile;  ///< Immutable identities plus power history.
      std::filesystem::path path;  ///< Profile path in Sunshine's configuration directory.
      serialize_t exclusive;  ///< Serializes with the native display scheduler.
      report_t report;  ///< Sunshine log sink.
      policy_t policy;  ///< Pair switch state.
      recovery_t recovery;  ///< Bound automatic corrections during device re-enumeration.
      desktop_t desktop;  ///< Windows configuration adapter.
      unsigned attempts {};  ///< Rate limit for repeated driver failures.
      unsigned retries {};  ///< Limit transient enumeration retries.
      std::chrono::steady_clock::time_point epoch {};  ///< Beginning of the current change window.
      choice_e last_pair {};  ///< Most recently verified active pair on this worker.
      bool restoring {};  ///< Restore physical geometry even when Windows already reattached both.
      std::jthread thread;  ///< Constructed last and joined before any owned handles are closed.

      /// @brief A negative physical acknowledgement never counts as proof of a successful standby.
      void publish_ready(choice_e verified) {
        if (verified != choice_e::physical) {
          ResetEvent(ready.handle);
        }
        if (link && verified != choice_e::dummy) {
          ResetEvent(link->standby.handle);
        }
        if (verified == choice_e::physical) {
          SetEvent(ready.handle);
        } else if (link && verified == choice_e::dummy) {
          SetEvent(link->standby.handle);
        }
      }

      /// @brief Save only changes in intent. Persistence errors must never prevent manual recovery.
      void remember() {
        const unsigned flags = unsigned(policy.off) | (unsigned(policy.standby) << 1) | (unsigned(policy.missing) << 2);
        if (flags == profile.flags) {
          return;
        }
        profile.flags = flags;
        try {
          store(path, profile);
        } catch (const std::exception &e) {
          report(e.what());
        }
      }

      /// @brief Reconcile the complete inventory in a serialized display transaction.
      void reconcile(HWND window, bool command, bool idle) {
        const auto started = GetTickCount64();
        auto map = desktop.read(true);
        const unsigned physical = unsigned(map.find(profile.panels[0].id) != nullptr) + unsigned(map.find(profile.panels[1].id) != nullptr);
        const unsigned dummy = unsigned(map.find(profile.dongles[0]) != nullptr) + unsigned(map.find(profile.dongles[1]) != nullptr);
        if (physical < 2 || dummy < 2) {
          SetTimer(window, reconnect_timer, 8000, nullptr);
        } else {
          KillTimer(window, reconnect_timer);
        }
        const auto current = map.current(profile);
        const bool known = map.known(profile);
        if (link && (!known || dummy != 2)) {
          ResetEvent(link->topology.handle);
        }
        const auto tick = GetTickCount64();
        const bool visible = std::any_of(map.outputs.begin(), map.outputs.end(), [](const auto &o) {
          return o.active() != nullptr;
        });
        const bool waking = recovery.waking(tick) && !policy.off;
        const bool drift = idle && waking && current == choice_e::physical && !map.restored(profile);
        // Do not fight a panel detach before PairOff, nor a transient third
        // output during wake. Never wait on BrightControl under the scheduler lock.
        const bool power_busy = WaitForSingleObject(busy.handle, 0) == WAIT_OBJECT_0;
        const auto wait = recovery.wait_ms(tick, power_busy, command, visible, current != choice_e::physical || drift, physical < 2);
        if (wait) {
          if (current != last_pair) {
            publish_ready(choice_e::hold);
          }
          SetTimer(window, debounce_timer, wait, nullptr);
          return;
        }

        // Preserve the signal-only path during transient wake hotplug. Otherwise
        // a second key press could race recovery with an old per-panel command.
        if (link && physical != 2) {
          ResetEvent(link->topology.handle);
        }
        const bool was_dummy = policy.standby;
        const auto choice = policy.select(physical, dummy, !known, current, !waking);
        if (choice != choice_e::hold && was_dummy != (choice == choice_e::dummy)) {
          // Windows may have already enabled the new pair with default positions.
          restoring = true;
        }
        remember();
        if (choice == choice_e::hold) {
          publish_ready(current);
          status = L"Incomplete or unknown display pair. Keeping current outputs.";
          return;
        }
        const bool begin_wake = choice == choice_e::physical && (was_dummy || last_pair == choice_e::dummy || command);
        const bool repair = choice == choice_e::physical && drift;
        if (current != choice || restoring || repair) {
          publish_ready(choice_e::hold);
          const auto now = std::chrono::steady_clock::now();
          if (now - epoch > 12s) {
            epoch = now;
            attempts = 0;
          }
          if (++attempts > 3) {
            status = L"Repeated switch blocked. Check the displays and use Restore physical monitors.";
            return;
          }
          report(command ? "Processing an explicit pair switch." : "Reconciling an automatic layout change.");
          if (!transition(desktop, map, profile, choice, restoring || repair)) {
            throw std::runtime_error("Display pair validation or activation failed. Check both devices.");
          }
          const std::string result = choice == choice_e::physical ? "Physical monitor pair restored." : "Standby monitor pair enabled.";
          report((result + " Scan and transition: " + std::to_string(GetTickCount64() - started) + " ms.").c_str());
        }
        if (begin_wake) {
          recovery.wake(GetTickCount64());
        } else if (choice == choice_e::dummy) {
          recovery.wake_until = 0;
        }
        if (last_pair != choice) {
          ++generation;
          last_pair = choice;
        }
        restoring = false;
        publish_ready(choice);
        if (link && direct_power(known, physical, dummy, choice)) {
          SetEvent(link->topology.handle);
        }
        status = choice == choice_e::physical ? L"Both physical monitors are active." : L"Both standby dongles are active.";
      }

      /// @brief Wait without polling while both pairs are present.
      void run() {
        WNDCLASSW wc {};
        wc.lpfnWndProc = window_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"Sunshine.DualMonitorPair.v1";
        if (!RegisterClassW(&wc)) {
          status = L"Failed to register the desktop notification window.";
          report("Cannot register display pair notifications.");
          return;
        }
        const auto window = CreateWindowExW(0, wc.lpszClassName, title, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
        if (!window) {
          UnregisterClassW(wc.lpszClassName, wc.hInstance);
          status = L"Cannot subscribe to desktop notification messages.";
          report("Cannot open display pair notifications.");
          return;
        }
        try {
          link.emplace();
        } catch (const std::exception &e) {
          report(e.what());
        }
        hotkey = RegisterHotKey(window, 1, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, VK_HOME) != FALSE;
        HANDLE events[] {stop.handle, off.handle, on.handle};
        bool command = false;
        bool refresh = true;
        while (WaitForSingleObject(stop.handle, 0) != WAIT_OBJECT_0) {
          if (refresh) {
            refresh = false;
            try {
              exclusive([&](bool idle) {
                reconcile(window, command, idle);
              });
              command = false;
              retries = 0;
            } catch (const std::exception &e) {
              publish_ready(choice_e::hold);
              status = L"Transition paused. Check both connectors and the Sunshine log.";
              if (retries == 0) {
                report(e.what());
              }
              if (retries < 2) {
                ++retries;
                SetTimer(window, debounce_timer, 900, nullptr);
              }
            }
          }
          const auto result = MsgWaitForMultipleObjectsEx(3, events, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
          if (result == WAIT_OBJECT_0 || result == WAIT_FAILED) {
            break;
          }
          if (result == WAIT_OBJECT_0 + 1 || result == WAIT_OBJECT_0 + 2) {
            bool wake = result == WAIT_OBJECT_0 + 2;
            // Prefer a queued request for recovery over a simultaneous standby request.
            if (!wake && WaitForSingleObject(on.handle, 0) == WAIT_OBJECT_0) {
              wake = true;
            }
            publish_ready(choice_e::hold);
            if (wake) {
              attempts = 0;
            }
            policy.power(wake);
            command = true;
            retries = 0;
            refresh = true;
          }
          MSG message {};
          while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == refresh_message) {
              refresh = true;
            } else if (message.message == WM_HOTKEY && message.wParam == 1) {
              SetEvent(on.handle);
            } else {
              DispatchMessageW(&message);
            }
          }
        }
        link.reset();
        publish_ready(choice_e::hold);
        if (hotkey) {
          UnregisterHotKey(window, 1);
        }
        DestroyWindow(window);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
      }
    };

    /// @brief Protect creation and destruction only. Display callbacks never acquire this lock.
    std::mutex controller_lock;
    std::unique_ptr<worker_t> worker;  ///< Absent for a normal single-display installation.
    std::filesystem::path profile_path;  ///< Local registration path.
    serialize_t serialized {};  ///< Supplied by Sunshine during startup.
    report_t logger {};  ///< Existing application logger.
    std::atomic_bool armed {};  ///< Read without taking controller_lock from the scheduler.

    /// @brief Start processing an explicitly enrolled pair.
    void start(const profile_t &p) {
      armed = true;
      try {
        worker = std::make_unique<worker_t>(p, profile_path, serialized, logger);
      } catch (...) {
        armed = false;
        throw;
      }
    }

    /// @brief Require an explicit local confirmation, defaulting to cancellation.
    bool confirm(const std::wstring &text) {
      return MessageBoxW(nullptr, text.c_str(), title, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 | MB_SETFOREGROUND) == IDYES;
    }
  }  // namespace

  void init(const std::filesystem::path &directory, serialize_t serialize, report_t report) {
    std::lock_guard lock {controller_lock};
    serialized = serialize;
    logger = report;
    profile_path = directory / "dual-monitor-pair.bin";
    try {
      const auto p = load(profile_path);
      if (p && p->dongles[0][0]) {
        start(*p);
      }
    } catch (const std::exception &e) {
      logger(e.what());
    }
  }

  unsigned long long capture_generation() {
    return generation.load();
  }

  bool enabled() {
    return armed.load();
  }

  void shutdown() {
    std::lock_guard lock {controller_lock};
    worker.reset();
    armed = false;
    serialized = nullptr;
  }

  void manage(action_e action) {
    try {
      std::unique_lock lock {controller_lock};
      if (!serialized) {
        return;
      }
      auto saved = load(profile_path);
      std::wstring message;
      if (action == action_e::status) {
        if (worker) {
          message = worker->status.load();
          message += worker->hotkey ? L"\nLocal restore: Ctrl+Alt+Shift+Home." : L"\nRecovery key unavailable. Use Restore physical monitors.";
        } else {
          message = saved ? L"Physical layout saved. Attach both dongles and register them." : L"Not enabled. Save two physical monitors before attaching dongles.";
        }
        message += L"\nMoonlight single display: Ctrl+Alt+Shift+F1 or F2.";
      } else if (action == action_e::wake || action == action_e::standby) {
        if (!worker) {
          throw std::runtime_error("Enroll both dongles first.");
        }
        if (action == action_e::standby) {
          lock.unlock();
          if (!confirm(L"Are both physical panels off? Use the two registered standby dongles now?")) {
            return;
          }
          lock.lock();
          if (!worker) {
            return;
          }
          SetEvent(worker->off.handle);
        } else {
          SetEvent(worker->on.handle);
        }
        return;
      } else if (action == action_e::disable) {
        lock.unlock();
        if (!confirm(L"Remove the saved pair and stop automatic switching? Restore the physical monitors first.")) {
          return;
        }
        lock.lock();
        if (!serialized) {
          return;
        }
        const bool running = worker != nullptr;
        if (running) {
          if (!saved || desktop_t {}.read(false).current(*saved) != choice_e::physical) {
            throw std::runtime_error("Restore both physical monitors before disabling automatic switching.");
          }
          worker.reset();
          armed = false;
        }
        try {
          // A standby request may have won the race with the stop event.
          if (running && desktop_t {}.read(false).current(*saved) != choice_e::physical) {
            throw std::runtime_error("Display pair changed. Restore both monitors and retry.");
          }
          std::filesystem::remove(profile_path);
        } catch (...) {
          if (running) {
            start(load(profile_path).value_or(*saved));
          }
          throw;
        }
        message = L"Pair switching disabled.";
      } else {
        if (worker) {
          throw std::runtime_error("Disable the existing pair before replacing its registration.");
        }
        const auto map = desktop_t {}.read(true);
        profile_t p {};
        std::wstring prompt;
        if (action == action_e::snapshot) {
          p = desktop_t {}.read(false).snapshot();
          if (map.outputs.size() != 2 || !map.known(p)) {
            throw std::runtime_error("Disconnect both dongles before saving the original pair.");
          }
          prompt = L"Save these two physical monitors before attaching either dongle?";
        } else {
          if (!saved || saved->dongles[0][0]) {
            throw std::runtime_error("Save a new physical pair before registering the dongles.");
          }
          p = *saved;
          if (!map.enroll(p)) {
            throw std::runtime_error("Connect the original panels and exactly two new dongles to the same GPU.");
          }
          prompt = L"Confirm both new outputs are dummy dongles. This will activate the physical pair and enable automatic switching. Do this at the host PC.";
        }
        for (const auto &o : map.outputs) {
          prompt += o.id == p.panels[0].id || o.id == p.panels[1].id ? L"\nPhysical: " : L"\nNew: ";
          prompt += o.name.empty() ? L"(no label)" : o.name;
        }
        lock.unlock();
        if (!confirm(prompt)) {
          return;
        }
        lock.lock();
        if (!serialized || worker) {
          return;
        }
        if (!map.still_matches(desktop_t {}.read(true))) {
          throw std::runtime_error("Displays changed during confirmation. Please try again.");
        }
        store(profile_path, p);
        if (action == action_e::enroll) {
          start(p);
          message = L"Registered. Check Pair status before leaving this PC. Ctrl+Alt+Shift+Home restores the physical pair.";
        } else {
          message = L"Physical layout saved. Attach both dongles, then select Register two dongles.";
        }
      }
      lock.unlock();
      MessageBoxW(nullptr, message.c_str(), title, MB_OK | MB_ICONINFORMATION);
    } catch (const std::exception &e) {
      MessageBoxA(nullptr, e.what(), "Sunshine - Dual monitor pair", MB_OK | MB_ICONWARNING);
    }
  }
}  // namespace display_pair
