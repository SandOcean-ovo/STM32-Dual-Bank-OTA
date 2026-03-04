# STM32 Dual-Bank OTA Bootloader

这是一个基于 STM32 微控制器的双区 (Slot A / Slot B) OTA (Over-The-Air) 升级解决方案。该项目分为两个主要部分：`bootloader` 工程和 `APP` 工程。

## 系统架构

系统采用双区升级架构，包含以下核心特性：

*   **Bootloader (安全校验与跳转)**：
    *   读取固件元数据判断当前升级状态。
    *   支持三种状态机：`STATE_IDLE` (空闲)、`STATE_PENDING` (待验证)、`STATE_CONFIRMED` (已确认)。
    *   在跳转前计算新固件的 CRC32 值，如果校验失败则自动回退到旧版本 (防变砖机制)。
*   **APP (业务逻辑与固件接收)**：
    *   采用位置无关的设计理念，通过运行时读取 PC 指针动态确定当前运行的槽位 (Slot A 或 Slot B)。
    *   根据当前运行的槽位动态设置中断向量表偏移 (`SCB->VTOR`)。
    *   使用 UART空闲中断 + DMA 的方式接收新固件，以 1KB 块大小直接擦写并写入另一个非活动的 Flash 槽位。
    *   接收完 CRC32 后更新 Metadata 并触发系统软复位 (`NVIC_SystemReset()`)，交由 Bootloader 进行最终校验与切换。

## Flash 内存分布设计

*   **Bootloader**: 位于 `0x08000000` (芯片启动地址)。
*   **Slot A (APP_A)**: 位于 `0x08004000`。
*   **Slot B (APP_B)**: 位于 `0x08011800`。
*   **Metadata**: 存放在预留的 Flash 扇区 (详见 `metadata.h` 中的 `METADATA_ADDR`)，用于记录活跃的分区和升级状态。

## 目录结构

*   `APP/`: 应用程序源代码 (包含 UART OTA 接收逻辑和动态中断向量重定向)。
*   `bootloader/`: Bootloader 源代码 (包含 Metadata 解析、CRC校验和跳转逻辑)。
*   `tool/`: python脚本源代码，用于串口发送数据以及随机错误测试。运行前请安装`pyserial`包，具体配置过程这里不再赘述。

## 使用说明

1.  **编译项目**：
    *   使用 Keil MDK-ARM 打开 `bootloader/MDK-ARM/Bootloader.uvprojx` 编译 Bootloader。
    *   使用 Keil MDK-ARM 打开 `APP/MDK-ARM/APP.uvprojx` 编译应用程序。
2.  **烧录固件**：
    *   首先通过 SWD/JTAG 烧录编译好的 Bootloader。
    *   将第一次编译好的 APP 固件烧录到 Slot A (`0x08004000`) 所在的地址。
3.  **触发 OTA 升级**：
    *   系统启动后，APP 的 UART 会处于 DMA 接收状态。
    *   通过python脚本将新的固件文件 (`.bin`) 发送给 STM32，发送完成后附带 4 字节的预期 CRC32 校验码。
    *   系统会自动将固件写入非活动区、更新元数据并复位，由 Bootloader 完成最终的接管与切换。

## 许可证 (License)

本项目采用 MIT License 开源。
