# Linux-panic-config

内核态「蓝屏死机」模块：内核 panic 时全屏蓝屏（Windows XP / Win7 老式 BSOD 风格），
显示错误信息、内核日志尾部、系统版本等，然后停在画面前等待人工处理（halt）。

## 文件

- `linux_panic.c` — 模块源码
- `Makefile` — 内核模块构建脚本

## 构建

```sh
make                     # 针对当前运行内核
make KDIR=/path/to/linux # 针对指定内核源码树（需先执行 make modules_prepare）
```

## 加载与测试

```sh
insmod linux_panic.ko            # 加载（4.6 上建议用 insmod，见“限制”）

# 安全测试模式：画一次蓝屏（假数据），test_delay 毫秒后自动恢复原屏幕
echo 1 > /sys/module/linux_panic/parameters/test
```

## 模块参数

| 参数 | 默认值 | 说明 |
|---|---|---|
| `title` | `Your System Has Stopped` | 蓝屏顶部大标题 |
| `message` | *(内置说明文案)* | 标题下方的解释文字 |
| `fg_color` | `7` (白) | 前景色，4 位内核调色板（见下） |
| `bg_color` | `5` (蓝) | 背景色 |
| `log_lines` | `32` | 显示的内核日志行数（0–64） |
| `show_log` | `1` | 是否显示日志段 |
| `show_system` | `1` | 是否显示系统信息段 |
| `test_delay` | `3000` | 测试模式：蓝屏保持毫秒数 |
| `test_restore` | `1` | 测试模式：是否恢复原屏幕 |
| `test` | `0` | 写 1 触发一次安全测试渲染 |

颜色表（内核 4-bit 索引，**不是** VGA 标准序）：
`0 黑 / 1 红 / 2 紫红 / 3 青 / 4 绿 / 5 蓝 / 6 黄 / 7 白`。
单色控制台（`vc_can_do_color` 为假）时自动回退为反显。

加载时传参示例：

```sh
insmod linux_panic.ko title="SYSTEM FAILURE" fg_color=7 bg_color=5 log_lines=40
```

## 真实触发蓝屏

模块加载后，任何 `panic()` 路径都会先画蓝屏再走内核默认行为
（`panic_on_oops` 等）。触发方式示例（会真的让机器停住）：

```sh
# 任意 panic
echo 1 > /proc/sys/kernel/panic_on_oops   # 可选：oops 也转 panic
echo c > /proc/sysrq-trigger              # 触发 panic
```

画屏后内核执行 `panic_timeout` / `halt`：CPU 停住，屏幕保持蓝屏。

## 限制

- **文本 vc**：只在文本虚拟终端（tty1、ttyS0 等）上画屏。若 fbcon
  接管了显示，文本 vc 不是可见表面，`update_region()` 的可见性检查会
  自动跳过绘制（优雅降级，不影响 panic 流程）。
- **4.6 符号导出**：`fg_console` 在 4.6 上未导出 —— `insmod` 可正常
  绑定，但 `modprobe`（做导出符号检查时）可能拒绝；4.19+ 已导出。
- **编译验证**：已按 4.6 / 4.19 / 5.10 / 6.6 的 API 查证编写，
  版本分界：5.10（光标 `state.x/y` vs `vc_x/vc_y`）、
  5.13（kmsg 迭代器 `kmsg_dump_iter` vs `kmsg_dumper`）。
