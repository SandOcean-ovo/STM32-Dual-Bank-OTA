# STM32 UDS CAN OTA Bootloader

这是一个基于 STM32F103 的 A/B 双分区 OTA Bootloader 项目。当前主路径已经迁移到 **UDS over CAN + 简化 ISO-TP**：Bootloader 负责诊断会话、安全解锁、Flash 擦写、CRC 校验和 A/B 回滚；APP 只负责业务运行和自检确认。

UART 路径仍保留用于早期验证和调试，但不再作为主要刷写链路。

## 当前能力

- A/B 双 Slot 固件升级：Slot A / Slot B 互为 active 和 inactive。
- UDS 服务：`0x10`、`0x11`、`0x27`、`0x31`、`0x34`、`0x36`、`0x37`。
- CAN 传输：标准帧 request `0x7E0`，response `0x7E8`，默认 500 kbps。
- 简化 ISO-TP：支持 Single Frame、First Frame、Consecutive Frame、固定 CTS Flow Control。
- Metadata 双页冗余：primary / secondary 轮换写入，带 sequence 和 record CRC。
- A/B 状态机：`IDLE`、`PENDING`、`TESTRUN`、`CONFIRMED`。
- APP 自检确认：TESTRUN 阶段 APP 通过独立 CAN 帧请求上位机 ACK，确认成功后写 `CONFIRMED`。
- 故障注入：支持未解锁下载、越界下载、传输中断、错误 block、错误 CRC、未确认回滚等 case。

## Flash 布局

| 区域 | 地址 | 大小 | 说明 |
|---|---:|---:|---|
| Bootloader | `0x08000000` | `0x4000` | 16 KB，启动入口和 UDS 刷写逻辑 |
| APP Slot A | `0x08004000` | `0xD800` | APP_A |
| APP Slot B | `0x08011800` | `0xD800` | APP_B |
| Metadata primary | `0x0801F000` | `0x400` | metadata 主记录 |
| Metadata secondary | `0x0801F400` | `0x400` | metadata 备份记录 |

公共地址和协议常量定义在 [common/boot_shared.h](common/boot_shared.h)。

## 启动状态机

```text
正常启动:
  IDLE / CONFIRMED
    -> Bootloader 按 active_slot 跳转 APP

升级成功路径:
  UDS 写入 inactive slot
    -> CRC 通过，metadata 写 PENDING
    -> Bootloader 校验 candidate 并写 TESTRUN
    -> APP 自检通过并收到 CAN ACK
    -> APP 写 CONFIRMED，candidate 成为新的 active

回滚路径:
  TESTRUN 下 APP 未确认或复位
    -> Bootloader 增加 boot_attempts 并重试 candidate
    -> 达到 max_boot_attempts 后回滚到原 active slot
```

默认最大试运行次数为 `METADATA_MAX_BOOT_ATTEMPTS = 2`。

## CAN 协议

### UDS over ISO-TP

| 方向 | CAN ID | 用途 |
|---|---:|---|
| Host -> Bootloader | `0x7E0` | UDS 请求 |
| Bootloader -> Host | `0x7E8` | UDS 响应 |

当前 ISO-TP 是演示用简化实现：

- UDS payload 最大 `64` 字节。
- `TransferData` 每块固件 payload 最大 `62` 字节。
- Flow Control 固定返回 `30 00 00`。
- 尚未完整实现 ISO 15765-2 的 N_Bs/N_Cr、BS/STmin、Wait/Overflow 等严格细节。

### APP 自检握手

APP 自检使用独立 CAN ID，避免和 UDS 通道冲突。

| CAN ID | 方向 | byte0-2 | byte3 | byte4 | 含义 |
|---|---|---|---|---|---|
| `0x7EB` | APP -> Host | `APP` | `B` | slot | APP 启动广播 |
| `0x7EB` | APP -> Host | `APP` | `R` | slot | TESTRUN 自检请求 |
| `0x7EC` | Host -> APP | `APP` | `K` | slot | 上位机 ACK |
| `0x7EB` | APP -> Host | `APP` | `D` | slot | APP 写 CONFIRMED 成功 |
| `0x7EB` | APP -> Host | `APP` | `F` | slot | APP 写 CONFIRMED 失败 |

## 目录结构

```text
APP/          APP 工程，包含运行态逻辑、CAN 自检确认、IWDG 喂狗
bootloader/   Bootloader 工程，包含 UDS 服务、transport、metadata、跳转和回滚
common/       Bootloader 和 APP 共用的地址、协议、metadata 定义
tool/         Python 上位机工具，当前主工具是 uds_can.py
doc/          阶段计划、验证记录和 ISO-TP 说明
```

## 构建

使用 Keil MDK-ARM：

```powershell
C:\Keil_v5\UV4\uVision.com -b D:\STM32\Test\Bootloader\bootloader\MDK-ARM\Bootloader.uvprojx -t Bootloader
C:\Keil_v5\UV4\uVision.com -b D:\STM32\Test\Bootloader\APP\MDK-ARM\APP.uvprojx -t APP_slot_A
C:\Keil_v5\UV4\uVision.com -b D:\STM32\Test\Bootloader\APP\MDK-ARM\APP.uvprojx -t APP_slot_B
```

注意：当前 `APP_slot_A` 和 `APP_slot_B` 仍共用 Keil 输出目录 `APP\`。切换 target 前请先执行 Clean Targets，再 Build，否则 Keil 可能复用旧 `.o`，导致 APP_B 里仍带 `SLOT_A_BUILD` 的逻辑。长期建议把两个 target 的 object/output 目录拆开。

## 首次烧录

1. 通过 SWD/JTAG 烧录 Bootloader 到 `0x08000000`。
2. 烧录一个初始 APP 到 Slot A，即 `0x08004000`。
3. 确保 metadata 无有效记录时，Bootloader 会初始化为 active slot A。

## Python 工具

安装依赖：

```powershell
python -m pip install python-can
```

默认 CAN 参数：

- interface: `pcan`
- channel: `PCAN_USBBUS1`
- bitrate: `500000`

如果你的 USB-CAN 设备不同，通过 `--interface`、`--channel`、`--bitrate` 覆盖。

## 常用命令

Smoke test：

```powershell
python -B tool\uds_can.py smoke
```

查看 Bootloader metadata：

```powershell
python -B tool\uds_can.py boot-info
```

刷写 inactive slot 并完成 CAN 自确认：

```powershell
python -B tool\uds_can.py program-inactive APP\MDK-ARM\APP_A.bin --confirm
python -B tool\uds_can.py program-inactive APP\MDK-ARM\APP_B.bin --confirm
```

脚本会读取 `boot-info` 判断 inactive slot；如果 bin 的向量表和目标 slot 不匹配，会拒绝刷写。

只刷写并复位，不给 APP 自检 ACK：

```powershell
python -B tool\uds_can.py program-inactive APP\MDK-ARM\APP_B.bin --reset
```

调试 ISO-TP 原始 CAN 帧：

```powershell
python -B tool\uds_can.py boot-info --frame-log
```

## 故障注入

```powershell
python -B tool\uds_can.py fault security-denied APP\MDK-ARM\APP_A.bin
python -B tool\uds_can.py fault out-of-range APP\MDK-ARM\APP_A.bin
python -B tool\uds_can.py fault incomplete-transfer APP\MDK-ARM\APP_A.bin
python -B tool\uds_can.py fault wrong-block APP\MDK-ARM\APP_A.bin
python -B tool\uds_can.py fault bad-crc APP\MDK-ARM\APP_A.bin
python -B tool\uds_can.py fault no-confirm APP\MDK-ARM\APP_A.bin
```

各 case 预期：

| case | 预期 |
|---|---|
| `security-denied` | 未发送 key 时请求下载，返回 `7F 34 33` |
| `out-of-range` | 下载大小超过 slot，返回 `7F 34 31` |
| `incomplete-transfer` | 首个 `TransferData` 成功后中止，不写 `PENDING` |
| `wrong-block` | block sequence 错误，返回 `7F 36 73` |
| `bad-crc` | CRC 不匹配，返回 `7F 37 72` |
| `no-confirm` | APP 不收到 ACK，复位后 Bootloader 重试并最终回滚 |

`no-confirm` 默认监听 80 秒，用于覆盖两次 TESTRUN 超时和复位余量。

## 已知约束

- SecurityAccess 使用固定 seed `0x12345678` 和演示 key 算法，只适合开发验证。
- ISO-TP 是简化版本，满足当前刷写链路，不等价于完整量产协议栈。
- Bootloader 分区只有 16 KB，调试打印需要控制体积，避免引入完整 `printf` 链接依赖。
- APP A/B target 当前共用 Keil 输出目录，切换 target 前必须清理构建产物。
- 回滚原因目前未写入 metadata，云端只能从 BOOT 帧观察到已经回到旧 slot。

## 参考文档

- [四周计划](OTA.md)
- [Week 2 验证记录](doc/uds_bootloader_week2_validation.md)
- [Week 4 总结](doc/uds_bootloader_week4_summary.md)
- [Week 4 ISO-TP 说明](doc/uds_bootloader_week4_isotp.md)

## License

MIT License
