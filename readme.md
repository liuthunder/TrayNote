# TrayNote（托盘我的笔记）

TrayNote 是一个 Windows 托盘小工具，只有一个作用：一键打开我的笔记。程序启动后只显示一个托盘图标，不会弹出主窗口。

## 演示

![使用演示](media/demo.gif)

## 功能

- 单击托盘图标：用记事本打开笔记文件。
- 右键单击托盘图标：弹出菜单。
  - 打开我的笔记
  - 开机自启动（勾选/取消）
  - 退出

## 打开的目标

固定为下面这一条命令做的事情：

```text
C:\Windows\notepad.exe "D:\syn\LWF\记事本.txt"
```

## 关键行为：已打开就不再执行

如果笔记文件**已经在记事本里打开**，单击托盘图标不做任何事——不会新开窗口、不会激活已有窗口、也不会产生新进程。

判断方式是按记事本的窗口标题匹配。记事本窗口标题形如 `记事本.txt - 记事本`（英文界面上是 `记事本.txt - Notepad`），未保存修改时会带 `*` 前缀。程序枚举所有可见的记事本窗口，标题里出现目标文件名就认为已打开。

这个行为和参考项目 TrayExplorer 不同：TrayExplorer 每点一次都新开一个资源管理器窗口，TrayNote 则是"开过就别再开"。

## 单实例

程序只允许运行一个实例。重复双击 exe 时，后启动的进程会立刻自行退出，不影响已经运行的那个。

注意：单实例限制只针对程序自身，不影响打开记事本。

## 运行方式

如果你已经有编译好的 exe：

1. 运行 `dist\TrayNote.exe`（或 `build\Release\TrayNote.exe`）。
2. 程序会常驻系统托盘，不显示主窗口。
3. 左键单击托盘图标打开笔记；右键单击显示菜单。
4. 退出请使用右键菜单中的"退出"。

## 自行编译

需要 Visual Studio 2026（含 C++ 桌面开发工作负载）和 CMake：

```powershell
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release
.\build\Release\TrayNote.exe
```

> 如果编译时报 `MSB6001` 并提示 `HTTPS_PROXY` 关键字重复，是因为环境里同时存在 `HTTPS_PROXY` 和 `https_proxy` 两个变量。先清掉小写版本再编译即可：
>
> ```powershell
> Remove-Item Env:https_proxy, Env:http_proxy, Env:all_proxy, Env:no_proxy -ErrorAction SilentlyContinue
> ```

也可以使用 VS 自带的 CMake：

```powershell
& "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" -S . -B build -G "Visual Studio 18 2026" -A x64
& "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build --config Release
```

构建完成后，CMake 会自动把 exe 复制到 `dist\TrayNote.exe`。

## 回归测试

```powershell
powershell -ExecutionPolicy Bypass -File .\test\automation_regression.ps1
```

测试会自动验证托盘图标注册、单实例、首次点击打开笔记、**再次点击不重复打开**、关闭记事本后能重新打开、开机自启动切换以及退出功能。

> 测试脚本含中文注释，必须保存为带 BOM 的 UTF-8。否则 Windows PowerShell 5.1 会按系统代码页（GBK）解析，中文注释被拆成乱码，引发语法错误。

## 开机自启动

勾选右键菜单中的"开机自启动"后，程序会写入当前用户的注册表启动项：

```text
HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run
值名称：TrayNote
```

取消勾选会删除该启动项。不需要管理员权限。

## 开发文档

实现细节和设计取舍见 [docs/设计文档.md](docs/设计文档.md)。
