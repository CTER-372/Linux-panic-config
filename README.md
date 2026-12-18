# linux-panic

给 Linux 内核 panic 做一个“蓝屏”。全屏、蓝底白字、显示最后的内核日志和系统信息，然后停在那等人工处理，不自动重启。

当前版本：**2.0.0**。这一版只保留一条路径：**kexec 崩溃内核**。

## 为什么用崩溃内核

Linux 在图形界面下 panic 时，屏幕通常停在桌面的最后一帧。原因是：

- 合成器（用户态）持有 DRM master 和扫描缓冲区；
- panic 上下文不能睡眠、不能等锁、不能做 atomic modeset；
- 大多数显卡驱动没有实现内核的 DRM panic 接口。

崩溃内核绕开了整个问题：主内核 panic 后，`panic()` 自动调用 `crash_kexec()`，跳进一个只做一件事的小内核。它重新初始化显示，用固件 framebuffer、VGA 文本或 `simpledrm` 画蓝屏，完全不依赖桌面、合成器和当前显卡驱动。

这条路径还有一个对发行版很重要的优点：**不需要内核模块，也不需要用户态服务**。

- 不受 Secure Boot 未签名模块限制；
- 不用 MOK 注册，不用 DKMS；
- 没有模块版本兼容问题；
- panic 路径上只有内核自己的代码。

## 工作原理

```
正常内核 panic
      │
      ▼
panic() 调用 crash_kexec()
      │
      ▼
预加载的崩溃内核启动（kexec -p）
      │
      ▼
/init 画蓝屏：simpledrm / 固件 framebuffer / VGA 文本
      │  最后 8 行内核日志（pstore，如果可用）
      │  内核版本、主机名
      ▼
屏幕保持，系统停机（RB_HALT_SYSTEM）
```

完整的 panic 转储仍在 `/proc/vmcore`，重启后可以用 `crash(8)` 或 `makedumpfile(8)` 提取。

## 要求

- 内核启用 `CONFIG_KEXEC` 和 `CONFIG_CRASH_DUMP`；
- 内核命令行预留 `crashkernel=512M`；
- 运行时需要 `kexec-tools`、`kmod`、`cpio`、`zstd`（deb 会自动安装）；
- 从源码构建 initramfs 时另需 `gcc`、`libc6-dev`；deb 内置预编译的 `/init`，普通安装不需要编译器；
- 建议至少 1 GB 内存（预留 512 MB 给崩溃内核）。

检查：

```sh
zcat /proc/config.gz | grep -E 'CONFIG_(KEXEC|CRASH_DUMP)=y'   # 或 /boot/config-$(uname -r)
cat /proc/cmdline
```

## 安装

Debian / Ubuntu：

```sh
sudo apt install ./linux-panic_2.0.0_amd64.deb   # 按你的架构替换 amd64
```

从源码运行：

```sh
sudo ./linux-panic build
```

`linux-panic-crash` 是兼容别名，等价于 `linux-panic`。

## 快速开始（Debian / Ubuntu）

```sh
sudo linux-panic setup     # 写入 crashkernel=512M 并 update-grub
sudo reboot
sudo linux-panic enable    # 构建 initramfs、预加载、启用开机预加载
linux-panic status
```

`status` 里这些都为就绪状态时，panic 会自动进入蓝屏：

- `CONFIG_KEXEC: yes`
- `CONFIG_CRASH_DUMP: yes`
- `crashkernel=: crashkernel=512M`
- `kexec: /usr/sbin/kexec`
- `initramfs: ... (N bytes)`
- `preloaded: yes`

`setup` 会先备份 `/etc/default/grub` 到 `/etc/default/grub.linux-panic.bak`，并在修改前打印 diff。只支持使用 `/etc/default/grub` 的系统；Fedora 等使用 BLS 的发行版需要手动加 `crashkernel=`。

## 签名校验

发布产物由远端签名服务 `https://cter-code.traesite.cn` 生成 detached CMS 签名，
位于 `dist/signatures/`。每个 `.sig` 文件内嵌完整证书链（叶子 + 中间 CA + Root），
默认用 `openssl cms -verify -noverify` 做完整性校验，无需本地 CA 文件。
`MANIFEST` 列出全部签名文件与对应原文件。

安装包和源码包本身也包含签名：构建时先给 `/usr/bin/linux-panic`、崩溃内核 `/init`、构建脚本等文件生成同名 `.sig`，再把它们一起打包；叶子签名证书放在 `usr/lib/linux-panic/`（deb）或 `signatures/`（源码包）里。校验包内文件：

```sh
dpkg-deb -x linux-panic_2.0.0_amd64.deb /tmp/linux-panic-pkg
openssl cms -verify -binary -inform DER \
  -in /tmp/linux-panic-pkg/usr/bin/linux-panic.sig \
  -content /tmp/linux-panic-pkg/usr/bin/linux-panic \
  -noverify -out /dev/null
```

签名走远端 API，服务端持有私钥。构建时通过环境变量传入 Bearer 令牌：

| 令牌变量 | 签名标签 | 适用范围 |
|---|---|---|
| `SIGN_TOKEN_U` | `userspace` | 普通用户态程序（本项目默认用这个） |
| `SIGN_TOKEN_K` | `kernel_module` | 内核模块 Ring0 准入 |
| `SIGN_TOKEN_PD` | `privileged_domain` | 伪 Ring1 特权域 |
| `SIGN_TOKEN_RD` | `restricted_domain` | 伪 Ring2 受限域 |
| `SIGN_TOKEN_SE` | `system_extension` | 特权扩展（EDR/监控） |
| `SIGN_TOKEN_VZ` | `virtualization` | 虚拟化层（仅自用） |

```sh
SIGN_TOKEN_U=<token> packaging/build-deb.sh
SIGN_TOKEN_U=<token> tools/package.sh
SIGN_TOKEN_U=<token> tools/sign.sh
```

没有 `SIGN_TOKEN_U` 时仍可构建，但会明确警告：包内文件未签名。

校验全部产物：

```sh
./tools/verify-signatures.sh
```

单独校验一个文件：

```sh
openssl cms -verify -binary -inform DER \
  -in dist/signatures/linux-panic_2.0.0_amd64.deb.sig \
  -content dist/linux-panic_2.0.0_amd64.deb \
  -noverify -out /dev/null
```

令牌不进入仓库，只通过环境变量传入；签名服务内嵌完整证书链到每个 `.sig` 文件。

## 命令

| 命令 | 作用 |
|---|---|
| `linux-panic status` | 显示就绪情况（默认） |
| `linux-panic setup` | Debian/Ubuntu：写入 `crashkernel=`，需要重启 |
| `linux-panic unsetup` | 移除本工具写入的 `crashkernel=` |
| `linux-panic build` | 构建崩溃内核 initramfs |
| `linux-panic load` | 预加载崩溃内核 |
| `linux-panic enable` | 构建、预加载、启用开机预加载 |
| `linux-panic disable` | 停止开机预加载并卸载 |
| `linux-panic unload` | 仅卸载已预加载的崩溃内核 |
| `linux-panic version` | 显示版本 |

## 测试

先给虚拟机打快照，或确认可以强制断电。在具备 SysRq 的机器上：

```sh
echo 1 | sudo tee /proc/sys/kernel/sysrq
echo c | sudo tee /proc/sysrq-trigger
```

如果内核没有 `CONFIG_MAGIC_SYSRQ`，可以在虚拟机里用 `kexec -e` 之外的方式触发真实 panic，或直接在测试机上制造一次可控崩溃。

预期：屏幕在约 1～2 秒内变成蓝屏，显示最后的内核日志和系统信息，然后停住。没有自动重启。

## 限制

- **启动延迟**：崩溃内核需要重新启动，约 1～2 秒，不是 Windows 那种瞬时切换。
- **多显卡**：崩溃内核使用固件 framebuffer。如果显示器接在非固件主显卡上，可能看不到画面。这是硬件与固件决定的，无法完全消除。
- **早期 panic**：崩溃内核还没加载时发生的 panic（例如启动早期）不会被接管。
- **Secure Boot**：kexec 加载的是发行版签名的内核；如果发行版启用了严格的 kexec 签名策略，未签名内核会被拒绝。检查 `CONFIG_KEXEC_SIG_FORCE`。
- **日志**：崩溃内核自身拿不到 panic 字符串，只能从 pstore（`ramoops`/`efi`）读取最后几行。没有 pstore 时会提示日志不可用，完整转储仍在 `/proc/vmcore`。
- **原生驱动回退**：initramfs 默认不打包显卡固件。`simpledrm`/VGA 路径不需要固件；如果只能回退到真实 GPU 驱动，个别显卡可能因缺少固件而失败。
- **磁盘**：panic 时不再写盘，蓝屏内容只来自内存和 pstore。

## 卸载

```sh
sudo linux-panic disable
sudo linux-panic unsetup   # 移除本工具写入的 crashkernel=
sudo apt remove linux-panic
```

`unsetup` 只会移除带标记的、由本工具写入的 `crashkernel=`，不会覆盖你后来对 GRUB 的其他修改。备份文件保留在 `/etc/default/grub.linux-panic.bak`。

## 目录

```
linux-panic                     主命令
linux-panic-crash               兼容别名
crash/crash_init.c              崩溃内核的 /init（蓝屏渲染）
crash/build-initramfs.sh        构建极简 initramfs
systemd/linux-panic-crashkexec.service
packaging/                      Debian 打包
```

## 许可

GPL-2.0-only。见 [LICENSE](LICENSE)。
