# M8 可选检查 · Windows 沙盒离线启动

用途是在没有宿主机开发工具搜索路径的临时 Windows 环境中，检查便携包能否完成文件校验、窗口自测和离线演示。沙盒禁用网络，不测试 SSH、采集器远程部署或实体网卡。独立干净机联调仍按[兼容性与限制](compatibility.md)执行。

## 生成配置

需要一台已具备 Windows 沙盒的主机来运行配置。仅生成 XML 时无需安装沙盒。脚本不会启动沙盒、启用系统组件或更改 PowerShell 执行策略。配置格式与各选项见 [Microsoft 的 Windows 沙盒说明](https://learn.microsoft.com/en-us/windows/security/application-security/application-isolation/windows-sandbox/windows-sandbox-configure-using-wsb-file)。

1. 先核对交付 ZIP 的来源及 SHA256，完整解压到一个新的独立目录。目录中只放这一份包，不要加入密钥、个人资料、业务数据、符号链接或目录联接。
2. 在源码仓库根目录打开 PowerShell，把示例路径改为包含 `EmbWave.exe`、`SHA256SUMS` 和 `verify-portable.ps1` 的包根目录。

```powershell
$wsb = .\packaging\test-sandbox.ps1 -Directory 'C:\验收\EmbWave'
$wsb
Get-Content -LiteralPath $wsb -Encoding UTF8
```

3. 生成器先用仓库中的 `packaging/verify-portable.ps1 -NoLaunch` 核对清单、摘要及未列入清单的文件，再在宿主机临时目录生成一个随机命名的 `.wsb` 文件，并输出其完整路径。检查 XML 只有一项映射，来源是本次解压目录，目标是沙盒内的 `C:\EmbWave`，只读值为 `true`。配置还禁用了网络、剪贴板、打印机、麦克风和摄像头重定向。生成配置不会执行包内代码，清单也无法自行证明来源可信。

## 在沙盒中验收

1. 在宿主机文件资源管理器中双击生成的 `.wsb`。沙盒登录后会自动运行系统自带的 Windows PowerShell，以 `-NoProfile -NoExit -File C:\EmbWave\verify-portable.ps1` 校验映射的便携包。查看保留的窗口，先核对 `Verified all … listed files.`，再确认 `Windows platform, overview, processes, dashboard and offline documents passed.`。若策略阻止脚本运行，记录为**脚本未执行**，无需放宽策略。没有看到明确成功结果时不要勾选通过。
2. 在**沙盒内**按 **Win+E**，在地址栏输入 `C:\EmbWave`。双击 `EmbWave.exe`，核对能进入模拟数据页面。按 **Ctrl+1 / Ctrl+2 / Ctrl+3** 切换页面，试用深浅主题、进程筛选和仪表盘布局保存。打开帮助菜单中的使用指南和兼容性说明，核对中文可读。
3. 退出 EmbWave，保留当前沙盒会话，再次启动应用，检查主题与布局。选择 **帮助 → 打开配置目录**，核对配置写入沙盒用户目录。包映射应始终保持只读。
4. 在宿主机另行记录 Windows 版本、包版本及摘要、脚本结果、界面检查结果和未测项。关闭沙盒后，这次会话的配置和验证输出随之丢弃。清理本次临时 `.wsb` 文件即可，文件中含宿主机本地路径，请勿随包分发。

**证据范围。** 生成或解析 XML 只能验证配置结构。实际运行时需分别记录沙盒启动、校验脚本、离线界面三项结果。没有沙盒的环境记录为未测。
