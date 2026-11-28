# Lemon Computer Emulator：Altair 8800

## 安装

1. 将本次 **ipodvideo** 构建的 `lemon_computer_emu.rock` 放到播放器的 `/.rockbox/rocks/apps/`（可替换原有同名插件）。该二进制只适用于匹配的 ipodvideo 固件/API；不要用于 ipodcolor 或 ipod6g。
2. 将 `roms/altair8800/4kbas32.bin` 和 `NOTICE` 放到播放器的 `/lemon_computer_emu/roms/altair8800/`。
3. 在插件里选择 `ALTAIR 8800`。默认加载内置 chasing-lights 8080 程序并运行，不依赖外部 ROM。

不改动 Apple 1、Apple II、TRS-80 的原有 ROM、程序、存档及日志路径。旧机型仍使用原有的 `/.rockbox/fonts/10-Fixed.fnt`；Altair 和启动菜单使用内置固定字体。

## 操作

- **左/右**：切换 PANEL（面板）、SWITCHES（开关）、TERMINAL（终端）。
- **PLAY**：运行/停止。HLT 后需通过 EXAM 更改 PC，或 RESET。
- **MENU**：机器选项；最后一项返回四机菜单。
- **PANEL 的 SELECT**：停止并执行一条指令。
- **SWITCHES 的滚轮**：选中位或下方操作；SELECT 切换位/执行操作。
- **TERMINAL 的 SELECT**：用 Rockbox 键盘输入一行，确认后附加回车送入串口；空行发送 ENTER。默认把小写 ASCII 转为大写，可在 MENU 切换。
- **TERMINAL 的滚轮**：查看历史。终端内部有 72 列、64 行；MENU 的 `Terminal: pan right` 在小屏上查看右侧列，滚至最右后再次操作回到左侧。

前面板显示真实指令地址、字节、PC、A、SP 和 OUT FF 的输出锁存器。IN/OUT 指示最近一次 I/O 的方向，**不是逐总线周期的电气波形**。WAIT 表示操作员停止状态；HLT 表示 CPU 执行了 HLT。

### 开关与内存

- 16 位开关按 A15 至 A0 排列。
- `IN FF` 读取 A15..A8 作为 sense switches；低 8 位作为 DEPOSIT 数据。
- `EXAM`：用开关字设置检查地址和 PC。
- `EX+`：地址加一，再检查并设置 PC。
- `DEP`：把开关低字节写入当前检查地址。
- `DEP+`：检查地址先加一，再写入低字节。
- `STEP`：执行一条指令。
- `RESET`：PC/寄存器及 I/O 状态复位，保留 RAM、安装 RAM 大小和开关字。
- `SW=0`、`SW=FFFF`：快速设定全部开关。
- 加载文件或演示会替换 RAM。二进制以原始字节加载；浏览文件后输入 1–4 位十六进制装入地址，初始 PC 就是该地址，保持停止，按 PLAY 开始运行。

### 演示程序与用户用例

- 在 Altair 中按 MENU → `演示程序`。滚轮或左右键选择；列表明确标出“内置演示”与“用户文件”。中键装入并运行当前用例，PLAY 打开原理、预期观察和逐地址的手动面板步骤；说明页用滚轮翻阅，中键或菜单返回。
- 插件启动时扫描 `/lemon_computer_emu/demo/altair/altair8800/`；打开演示列表时会再扫描一次。插件不会创建目录、复制或改写用户文件。将仓库示例 `demo/altair/altair8800/led-2a.a8d` 手动复制到播放器该目录即可验证。
- 文件是 UTF-8/ASCII 兼容的纯文本，但当前版本的字段值限定为可打印 ASCII；第一行必须是 `A8DEMO 1`。空行与 `#` 注释可忽略，未知字段、重复字段及非法行会使该文件被跳过。
- 必填字段：`name=`（最多 39 字节）、`principle=`（最多 31 字节）、`start=`（1–4 位十六进制起始地址）、`bytes=`（1–32 个两位十六进制字节，以空格分隔）、`switches=`（最终 16 位开关字）、`expect=`（最多 39 字节的预期观察说明）。
- 面板步骤必须依次为：`step=SWITCHES START`、`step=EXAMINE`、首字节 `step=DEPOSIT`、剩余每个字节各一条 `step=DEPOSIT NEXT`、`step=SWITCHES START`、`step=EXAMINE`、`step=SWITCHES FINAL`、`step=RUN`。模拟器按这些步骤调用真实 EXAM/DEP/DEP+ 路径；每个 DEP 前自动将低 8 位设为对应程序字节。第二次 EXAM 将 PC 复位到起始地址，最终 switches 可供 `IN FF` 读取。
- 为安全和内存有界：只接受目录内文件名字符 `[A-Za-z0-9_.-]` 且扩展名 `.a8d` 的文件；单文件最多 2048 字节，最多载入 24 个有效用例；程序不得越过 64 KiB RAM 末端。目录缺失或坏文件不会中断内置演示；空列表提示目录/格式问题。`expect=` 作为说明展示，不会被当作通过/失败断言。

示例文件内容如下（完整文件随源码提供）：

```text
A8DEMO 1
name=OUT latch 2A
principle=MVI loads A then OUT FF updates the output latch.
start=0000
bytes=3E 2A D3 FF 76
switches=0000
expect=OUT FF=2A then HLT
step=SWITCHES START
step=EXAMINE
step=DEPOSIT
step=DEPOSIT NEXT
step=DEPOSIT NEXT
step=DEPOSIT NEXT
step=DEPOSIT NEXT
step=SWITCHES START
step=EXAMINE
step=SWITCHES FINAL
step=RUN
```

手动复现该例：SW=0000→EXAM；依次拨低八位为 3E/2A/D3/FF/76，首字节按 DEP，其余按 DEP+；再 SW=0000→EXAM→PLAY。应看到 OUT FF=2A 后 HLT。

### 运行 4K BASIC

1. MENU → `Load 4K BASIC`。
2. 等待提示，每次按 SELECT 输入并确认一行：
   - `MEMORY SIZE?` → `16384`
   - `TERMINAL WIDTH?` → `32`
   - `WANT SIN?` → `Y`
3. 显示 `BASIC VERSION 3.2` / `[4K VERSION]` / `OK` 后输入 `PRINT 2+2`，应输出 `4`。
4. 可逐行输入程序，再输入 `RUN`。MENU → `Send Ctrl-C` 用于中断运行中的程序。

BASIC 模式安装 16 KiB RAM，避免它探测到 64 KiB 边界后回绕覆盖自身。普通二进制及演示模式可使用完整 64 KiB。默认提供 88-SIO 的 00/01 端口，并同时提供 88-2SIO 的 10/11 端口；发送器始终 ready，未连接的输入端口返回 FF。

## 共享内存与退出

四台机器只在单一前台循环内运行：

- CPU RAM：共享的 `le_ram`（64 KiB）。
- ROM 暂存 / Altair 输入 FIFO：共享的 `le_rom`（20 KiB，Altair 只用其中 256 字节）。
- 位图帧缓冲 / Altair 终端：共享的 `le_fb`（122,880 字节，终端只用 4,608 字节）。

当前机器停止、刷新自身日志并退出后，启动器将 RAM、ROM 暂存、帧缓冲和日志后备区清零，再交给下一台机器。无退出后运行的 Altair 线程、定时器或外设回调。

## 来源与许可

- 8080 核心：https://github.com/GunshipPenguin/lib8080 。MIT 原文与移植补丁清单见 `core/LICENSE.lib8080`。已移除宿主 stdio/exit/文件加载，修复地址回绕、中断、EI 延迟、CALL 栈重叠和 RET 周期问题。
- 参考模拟器与指定 ROM 目录：https://github.com/wixette/8800-simulator/tree/master/roms 。ROM 原样保留，版权不属于 MIT 核心或模拟器的 Apache 许可；原始说明见随附 `NOTICE`。
- `4kbas32.bin`：4096 字节；SHA1 `6e0d2347a30af5a8b9546a14ddd123e5b46646a4`。

## 验证范围

- 仅运行 `/home/xiemading/opt/build-all.sh ui ipodvideo` 做 Rockbox 构建；没有构建 ipodcolor 或 ipod6g。
- 8080：365 项专项及 ASan/UBSan 检查通过；8080PRE、TEST.COM、CPUTEST、完整 8080EXM 输出/CRC 全部匹配。
- Altair：真实 BASIC 在 88-SIO、88-2SIO 上启动，`PRINT 2+2` 得到 4，FOR/NEXT 程序得到 1、4、9；FIFO、内存操作、演示及终端控制字符测试通过。
- 主机验证了 220×176 和 320×240 每个尺寸的 31 个绘制状态，检查越界和文字重叠；图像是 **host render**，不代表 iPod 实机截图。
- 最终仍需在真实设备上检查滚轮手感、运行速度、文件浏览器和 USB 接入。没有宣称已经实机验证。
