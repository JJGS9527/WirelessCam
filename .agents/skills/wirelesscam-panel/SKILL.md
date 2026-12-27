---
name: wirelesscam-panel
description: 在当前项目的 Codex 右侧打开或恢复无线相机（WirelessCam）的交互式桌面工作区。适用于用户要求把无线相机驻留在侧栏、重新打开面板或查看演示。
---

# 打开无线相机侧栏

从本仓库根目录运行 `tools/open-codex-panel.ps1`。它会复用正在运行的面板，或启动本机桌面程序。默认离线，用户明确想看演示时可加 `-Demo`。联机按钮会提示用户启用麦克风和自动传输。

在同一次工具调用中捕获启动器返回的本机会话地址并交给 `open_in_codex`，将 `placement` 设为 `right`，目标用 `{type: "browser", url}`。地址的片段包含临时控制凭据，不写入对话、日志或仓库。只汇报打开结果。

```js
const result = await tools.exec_command({cmd:"& .\\tools\\open-codex-panel.ps1", yield_time_ms:30000})
let output = result.output
let pending = result
while (pending.session_id) {
  pending = await tools.write_stdin({session_id:pending.session_id, chars:"", yield_time_ms:30000})
  output += pending.output
}
const url = output.trim()
if (pending.exit_code !== 0 || !/^http:\/\/127\.0\.0\.1:\d+\/#[a-f0-9]{64}$/.test(url)) {
  text(output.replace(/#[0-9a-f]{64}/g,"#[已隐藏]"))
} else {
  const tab = await tools.mcp__codex_app__open_in_codex({placement:"right",target:{type:"browser",url}})
  let status = ""
  try { status = JSON.parse(tab.content.find(x => x.type === "text").text).status } catch {}
  text(tab.isError ? "侧栏打开失败" : status === "queued" ?
    "本机面板已就绪，回到当前会话时会在右侧打开" : "已请求在 Codex 右侧打开无线相机")
}
```

缺少可执行文件时先运行 `tools/build-pc.cmd RelWithDebInfo`。若独立桌面程序正占用同一工程，保留现场并提示用户关闭独立窗口。临时隐藏标签页可以保留工程，面板右上角的退出按钮会关闭本机进程。
