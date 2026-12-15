# Windows Update servicing

Open **More → Windows Update servicing** on a supported Windows edition with UWF installed. The dialog shows the state Windows reports for the current session and the next startup separately. Use **Refresh** to re-read both states. Changes require administrator privileges and an available UWF backend.

- **Enable servicing…** arranges servicing for the next startup and leaves the decision to restart for later.
- **Cancel servicing…** disables servicing for the next startup. A session that is already servicing can continue until restart.
- **Enable and restart…** schedules servicing, verifies the refreshed next-session state, then opens the existing **Safe restart** workflow. Save your work and apply or discard application drafts first. If you dismiss the restart confirmation, servicing remains scheduled and can be canceled in this dialog.

Windows temporarily suspends UWF protection during the native servicing cycle, applies updates, and restores protection when servicing finishes. The cycle can clear overlay data and restart more than once. Save or persist work you need before restarting. See [Microsoft's UWF servicing guidance](https://learn.microsoft.com/en-us/windows/configuration/unified-write-filter/service-uwf-protected-devices).

For an end-to-end check, use a disposable Windows Enterprise, Education, or IoT Enterprise VM with UWF enabled, a protected system volume, and Windows Update available. Compare both GUI states with `uwfmgr servicing get-config`. Schedule servicing, cancel it, and verify the restored next-session filter setting. Schedule it again and confirm safe restart. After Windows finishes servicing, verify that the current and next servicing flags are off and the filter and protected volume are active again.

## 中文

在已安装 UWF 的受支持 Windows 版本中，打开**更多 → Windows 更新维护模式**。窗口分别显示 Windows 报告的当前会话状态和下次启动状态。点击**刷新**可重新读取两项状态。更改需要管理员权限及可用的 UWF 后端。

- **启用维护模式…** 安排下次启动进入维护模式，可稍后重启。
- **取消维护模式…** 停用下次启动的维护模式。如果当前已处于维护模式，本次会话可能会持续到重启。
- **启用并重启…** 安排维护并重新读取下次启动状态，经核实后打开现有的**安全重启**流程。请先保存工作，并应用或放弃应用内的待处理更改。取消重启确认后，维护仍处于已安排状态，可在此窗口取消。

Windows 会在原生维护流程中临时暂停 UWF 保护、安装更新，并在维护完成后恢复保护。维护可能清空覆盖层并多次重启。请在重启前保存或持久化需要保留的数据。参阅 [Microsoft UWF 维护指南](https://learn.microsoft.com/zh-cn/windows/configuration/unified-write-filter/service-uwf-protected-devices)。

端到端测试请使用隔离的 Windows Enterprise、Education 或 IoT Enterprise 虚拟机，并确保 UWF 已启用、系统卷受保护且 Windows Update 可用。用 `uwfmgr servicing get-config` 对照界面的两项状态。安排维护后取消，核实下次启动的筛选器设置已恢复。再次安排维护并确认安全重启。Windows 完成维护后，核实当前和下次启动的维护模式均已关闭，筛选器和系统卷保护均已恢复。
