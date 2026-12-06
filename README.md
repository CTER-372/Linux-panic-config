# Linux-panic-config

给 Linux 内核崩溃（panic）加一块"蓝屏"：内核在 panic 时直接接管当前的文本虚拟终端，
整屏画成 Windows XP/Win7 风格的老式蓝屏，显示标题、panic 信息、错误代码、内核日志尾部和系统版本。

用户态此时已经不可信，所以全部绘制都在**内核态**完成；画完之后内核照常停机（halt），屏幕一直留在那里等人工处理。

## 直接运行

仓库现在包含实际交付物：

- `linux_panic.c`、`linux_panic.h`：主模块完整源码和接口头文件。
- `linux_panic_guard.c`：防误卸载保护模块源码。
- `Makefile`：构建和打包入口。
- `linux-panic`：可执行命令，负责构建、加载、保护、看门狗、预览和卸载。
- `prebuilt/linux_panic-6.8.0-151-generic-x86_64.ko`：已编译的主模块。
- `prebuilt/linux_panic_guard-6.8.0-151-generic-x86_64.ko`：已编译的保护模块。
- `systemd/linux-panic-watchdog.service`：开机加载与异常重载服务。
- `dist/linux-panic-1.1.0-x86_64.tar.gz`：包含源码、二进制、工具和文档的完整发布包。
- `dist/SHA256SUMS`：发布包的 SHA-256 校验文件。
- `LICENSE`：完整的 MIT 许可证文本。

```sh
chmod +x linux-panic

# 查看当前内核以及是否有匹配的预编译模块
./linux-panic status

# 在本机或虚拟机的文本控制台执行：自动选择/构建 .ko、加载并安全预览
sudo ./linux-panic test
```

`test` 使用假日志画蓝屏，默认 3 秒后恢复原屏幕，**不会真的让系统 panic**。预览结束后模块仍保持加载，真正 panic 时会继续生效。

也可以分步操作：

```sh
./linux-panic build                 # 为当前内核生成 linux_panic.ko
sudo ./linux-panic load             # 加载模块
sudo ./linux-panic test             # 安全预览
sudo ./linux-panic unload           # 卸载模块
```

注意：`.ko` 不是能直接 `./linux_panic.ko` 运行的普通应用，它是通过 `insmod` 加载进内核的程序；`linux-panic` 已经把这一步封装好。

## 预编译 .ko 与版本匹配

当前提供的二进制：

| 文件 | 目标内核 `uname -r` | 架构 | GCC |
| --- | --- | --- | --- |
| `prebuilt/linux_panic-6.8.0-151-generic-x86_64.ko` | `6.8.0-151-generic` | x86_64 | 13.3.0 |
| `prebuilt/linux_panic_guard-6.8.0-151-generic-x86_64.ko` | `6.8.0-151-generic` | x86_64 | 13.3.0 |

主模块 SHA-256：`b6a9575a6df6e18158cb8ee1cb0c3fa493b0dfb89b10e7b2d3d029db38a15ddf`

保护模块 SHA-256：`1749109c3534199093d8fc13b7025b05952994fbd647186edae13a8fec869448`

内核模块**必须匹配目标机器的内核版本、架构和 vermagic**，不存在一个能直接装进所有 Linux 内核的通用 `.ko`。可用以下命令检查：

```sh
uname -r
modinfo -F vermagic prebuilt/linux_panic-6.8.0-151-generic-x86_64.ko
```

如果版本不一致，`linux-panic` 会改用本机构建。Debian/Ubuntu 可先安装构建依赖：

```sh
sudo apt update
sudo apt install -y build-essential kmod linux-headers-$(uname -r)
./linux-panic build
```

预编译模块未签名；启用 Secure Boot 且禁止未签名模块的机器需要先签名，或在测试虚拟机中关闭 Secure Boot。

## 防误卸载与看门狗

`.ko` 是内核代码，不是带 PID 的用户态进程，普通用户不能直接 `kill` 它。项目提供两层保护：

1. `linux_panic_guard.ko` 通过真实的内核符号依赖锁定主模块。保护模块加载后，直接 `rmmod linux_panic` 会被内核拒绝。
2. systemd 看门狗每隔 5 秒检查主模块和保护模块，发现缺失就重新加载；看门狗自身退出时由 systemd 自动重启。

手动启用或解除防误卸载：

```sh
sudo ./linux-panic protect
./linux-panic status

# 有看门狗时先执行 systemctl stop linux-panic-watchdog.service
sudo ./linux-panic unprotect
sudo ./linux-panic unload
```

从发布包根目录安装看门狗：

```sh
sudo install -d /opt/linux-panic
sudo cp -a . /opt/linux-panic/
sudo install -m 0644 systemd/linux-panic-watchdog.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now linux-panic-watchdog.service
systemctl status linux-panic-watchdog.service
```

需要主动卸载时：

```sh
sudo systemctl stop linux-panic-watchdog.service
sudo /opt/linux-panic/linux-panic unprotect
sudo /opt/linux-panic/linux-panic unload
```

这些机制防止**漏加载、重启后失效和误卸载**，不构成对 root 的安全边界。root 仍能停止看门狗并依次卸载保护模块和主模块；项目不会隐藏模块、挂钩系统调用或阻止调试。

## 完整发布包

如果只需要下载一个文件，使用仓库 `dist/` 目录中的 `linux-panic-1.1.0-x86_64.tar.gz`。压缩包内包含：

- 主模块、保护模块源码和接口头文件，以及 Makefile 和 `.gitignore`
- 已编译的主模块 `.ko` 和保护模块 `.ko`
- 可执行的 `linux-panic` 工具和 systemd 看门狗服务
- 本 README 和完整 MIT 许可证
- 可重新生成发布包的 `tools/package.sh`

下载后校验并解压：

```sh
cd dist
sha256sum -c SHA256SUMS
tar -xzf linux-panic-1.1.0-x86_64.tar.gz
cd linux-panic-1.1.0-x86_64

./linux-panic status
sudo ./linux-panic test
```

重新生成发布包：

```sh
make package

# 也可显式指定版本号、架构或输出目录
VERSION=1.1.0 ARCH=x86_64 OUTPUT_DIR=/tmp/release make package
```

发布包只包含用户直接使用的最终 `.ko`，不包含 `.o`、`.mod.o`、`.cmd` 等编译中间文件；这些文件会在本机执行 `make` 时自动生成。

## 效果

```
                       Your System Has Stopped

      A fatal kernel error was detected and the system has been stopped
                            to prevent damage.

>>> FATAL ERROR
    Kernel panic - not syncing: VFS: Unable to mount root fs
    error code: Oops: 0000 [#1] SMP

>>> KERNEL LOG (last 32 lines)
    [    0.000000] Linux version 5.10.0 ...
    ...

>>> SYSTEM
kernel : 5.10.0 x86_64
host   : myhost
uptime : 0 days 00:03:12

   Do not power off. A technician must inspect the log above ...
```

## 原理

- 通过 `atomic_notifier_chain_register(&panic_notifier_list, ...)` 注册 panic 回调；
  该回调在 `kmsg_dump(KMSG_DUMP_PANIC)` **之前**执行，因此在回调里主动用
  `kmsg_dump_rewind()` / `kmsg_dump_get_line()` 迭代 printk 环形缓冲区，抓取日志尾部。
- 通过 `fg_console` / `vc_cons[]` 取得当前前台文本终端，直接写 `vc->vc_screenbuf`
  对应的 `vc_origin` 显存（`char | (attr << 8)`），最后调用导出的
  `update_region()` 刷新到屏幕。
- 颜色使用内核 VT 的 4 位色号：`0` 黑、`1` 红、`2` 品红、`3` 青、`4` 绿、`5` 蓝、`6` 黄、`7` 白。
  默认 `fg_color=7`（白）、`bg_color=5`（蓝）。

## 支持的内核版本

代码针对 **4.6 – 6.x** 做了版本适配，并用真实内核源码在 **4.19 / 5.10 / 6.8** 三个版本上编译验证
（覆盖两条光标 API 分支和两条 kmsg 迭代器分支）：

- 光标位置：`vc->vc_x/vc_y`（≤ 5.9）、`vc->state.x/y`（≥ 5.10）
- 日志迭代器：5.13 起把状态从 `struct kmsg_dumper` 换成 `struct kmsg_dump_iter`
- `update_region`、`panic_notifier_list`、`fg_console`、`vc_cons` 在 4.6 / 4.19 / 5.10 / 6.6 均已导出

## 构建

需要目标内核的头文件或源码树（`CONFIG_MODULES=y`、`CONFIG_VT=y`）：

```sh
# 针对当前运行的内核
make

# 针对指定内核源码树（先在源码树里执行 make modules_prepare）
make KDIR=/path/to/linux-5.10
```

产物：`linux_panic.ko`

## 加载 / 卸载

```sh
sudo insmod linux_panic.ko
sudo rmmod linux_panic
```

加载成功后 `dmesg` 会打印 `linux_panic: armed (...)`。

## 模块参数

| 参数 | 默认值 | 说明 |
| --- | --- | --- |
| `title` | `Your System Has Stopped` | 顶部大标题 |
| `message` | 一段说明文字 | 标题下方的说明 |
| `fg_color` | `7`（白） | 前景色，0–7 见上文色号 |
| `bg_color` | `5`（蓝） | 背景色，0–7 |
| `log_lines` | `32` | 显示的内核日志行数（0–64） |
| `show_log` | `1` | 是否显示日志段 |
| `show_system` | `1` | 是否显示系统信息段 |
| `test_delay` | `3000` | 测试模式下停留毫秒数 |
| `test_restore` | `1` | 测试模式结束后是否恢复原屏幕 |

加载时指定：

```sh
sudo insmod linux_panic.ko title="SYSTEM CRASH" bg_color=5 fg_color=7 log_lines=40
```

运行时可改（下一次绘制生效）：

```sh
echo "SYSTEM CRASH" | sudo tee /sys/module/linux_panic/parameters/title
```

## 安全测试（不会真的 panic）

```sh
sudo insmod linux_panic.ko
echo 1 | sudo tee /sys/module/linux_panic/parameters/test
```

会用假数据整屏画一次蓝屏，`test_delay` 毫秒后自动恢复原来的屏幕内容。
想让它一直留着看效果：`test_restore=0`。

## 真实触发蓝屏

仅用于测试机，请先保存工作：

```sh
# SysRq 立即 panic（最直接）
echo c | sudo tee /proc/sysrq-trigger

# 或者让 oops 直接 panic
sudo sysctl -w kernel.panic_on_oops=1
```

内核 panic 后，蓝屏会一直停留（`panic` 默认不重启），需要人工复位/断电。

## 限制

- 只对**文本虚拟控制台**生效。如果崩溃时是 X/Wayland 通过 DRM/fbcon 独占显示，
  文本控制台不可见，`update_region()` 的可见性检查会跳过绘制（不会破坏图形画面），
  此时蓝屏只能在切回文本终端或串口控制台时看到。
- 崩溃时如果控制台被其它 CPU 持锁并已停机，模块不会去抢锁，直接写显存刷新；
  这属于 panic 场景下的常规做法，但有极小概率与残留控制台输出交错。
- 屏幕底部预留 2 行，用于容纳 panic 主流程在通知链之后打印的
  `---[ end Kernel panic ... ]---`。
- `4.6` 上 `ignore_console_lock_warning` 尚不存在，未做 WARN 静默（其它版本已处理）。

## 文件

- `linux_panic.c` — 主模块源码（panic 通知、日志抓取、vc 绘制、测试模式）
- `linux_panic.h` — 主模块与保护模块共享的接口声明
- `linux_panic_guard.c` — 防误卸载保护模块源码
- `linux_panic.ko`、`linux_panic_guard.ko` — 本机构建产物（被 `.gitignore` 排除）
- `linux-panic` — 可执行的一键构建、加载、保护、看门狗、预览和卸载工具
- `prebuilt/linux_panic-6.8.0-151-generic-x86_64.ko` — 已编译的主模块
- `prebuilt/linux_panic_guard-6.8.0-151-generic-x86_64.ko` — 已编译的保护模块
- `systemd/linux-panic-watchdog.service` — 开机加载与异常重载服务
- `Makefile` — 外部模块构建和发布包入口
- `tools/package.sh` — 可重复生成完整发布包的工具
- `dist/linux-panic-1.1.0-x86_64.tar.gz` — 完整发布包
- `dist/SHA256SUMS` — 发布包校验文件
- `README.md` — 项目介绍、安装、配置、测试和限制说明
- `LICENSE` — MIT 完整许可证文本

## 许可证

本项目仓库源码、用户态工具、脚本、文档和发布包默认采用 **MIT License**，完整条款见 `LICENSE`。

需要特别说明：`linux_panic.c`、`linux_panic_guard.c` 和编译生成的 `.ko` 是 Linux 内核模块，并依赖内核导出符号。为了让模块正常构建和加载，源码中仍保留 `MODULE_LICENSE("GPL")` 作为**内核模块元数据**；这不是项目作者选择的仓库分发协议，而是 Linux 内核接口访问的技术要求。分发或修改内核模块时，仍应自行评估与 Linux 内核 GPL 相关的许可证兼容义务。
