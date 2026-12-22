# Windows dual monitor standby

Registration is optional. No registration means no window, worker, hotkey, or display actions.
The worker lives inside Sunshine. Do not start a separate controller.

## Enroll at the host

1. Disconnect the dongles. Turn on both physical panels, use an extended desktop on one GPU, and check position, primary display and modes.
2. Open Sunshine's tray menu, **Dual monitor pair**, **1. Save physical monitors**. Confirm the two panels.
3. Connect both dongles to the same GPU without moving the original panels. Choose **2. Register two dongles** and check the local confirmation. The physical pair will be selected.
4. Check **Pair status and shortcuts**. Test standby and recovery locally before relying on remote access.

The file `dual-monitor-pair.bin` stores the display paths, layout, and standby history in Sunshine's local data directory. Re-enroll after changing ports or replacing a display. Restore both physical monitors before disabling automatic switching.

## Operation

Both physical displays must disappear before automatic standby. The controller keeps the selected pair when just one panel returns. Both must return before recovery. Unknown hardware suspends switching. Layout validation tries the original geometry for the dongles and then 1920 x 1080 and 1280 x 720. The original mode and placement are requested on return. Windows and the display driver determine the available modes. Configuration changes are temporary and verified after application.

A monitor can stay connected to Windows while powered off. In that case use **Use standby dongles** and **Restore physical monitors** or a compatible BrightControl tray version that signals both panels. The same-session events are `Local\Donnowhoo.DualMonitor.PairOff.v1` and `Local\Donnowhoo.DualMonitor.PairOn.v1` (auto reset) and `Local\Donnowhoo.DualMonitor.PhysicalReady.v1` (manual reset). No DDC power polling is performed.

**Ctrl+Alt+Shift+Home** requests physical recovery on the host if the local shortcut registered. **Ctrl+Alt+Shift+F1/F2** in single-screen Moonlight changes the captured display for that session. These keys do not switch the active desktop between physical and standby monitors. Physical changes affect all connections sharing the Windows desktop.
