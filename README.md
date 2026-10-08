# 热线水含量测量装置上位机 (Hot-Wire Water Content Measurement Host)

本项目是一款为“热线水含量测量装置”量身定制的工业级上位机控制软件。基于 Qt 6 与 C++ 开发，实现了与底层硬件设备的高频稳定通信、传感器数据的实时图形化监测、PID 控制参数的动态整定以及实验数据的无损持久化管理。

## ✨ 核心特性

*   📊 **实时数据可视化**：毫秒级读取系统与热线的功率、电流、电压、温度数据，基于 `QCustomPlot` 引擎渲染多通道平滑动态折线图，支持坐标轴自适应缩放与拖拽。
*   🎛️ **双向闭环控制**：提供直观的控制面板，支持 P、I、D 参数及目标恒温值的精准下发，具备热线启停的独立控制接口。
*   🚨 **硬件运行监控**：实时解析单片机上传的运行状态字，提供过流、过温等异常报警的视觉指示灯响应。
*   💾 **自动化数据落盘**：集成 `QXlsx` 库，支持一键将高频采集的数据流导出为结构化的 `.xlsx` 报表，精确绑定毫秒级时间戳，并支持自定义保存路径。
*   ⏪ **历史数据回放**：支持读取本地 Excel 历史文件，逆向解析并重绘历史波形曲线，便于实验数据的后期复盘与分析。
*   🖥️ **响应式 UI 布局**：采用 Qt 栅格与弹性布局 (Grid & Box Layout)，界面模块化分离，完美适配各种分辨率屏幕的自适应拉伸。

## 🛠️ 技术栈

*   **编程语言**: C++17
*   **GUI 框架**: Qt 6 (Widgets, SerialPort, PrintSupport)
*   **构建系统**: CMake
*   **通信接口**: 基于串口的定制化 Modbus RTU 协议
*   **第三方核心库**: 
    *   **QCustomPlot**: 高性能 2D 图表渲染引擎
    *   **QXlsx**: 读写 Excel 文件的原生 Qt 扩展库

## 🔌 硬件通信规范

*   **物理层**: 串口 / USB转TTL
*   **波特率**: `921600` bps
*   **数据帧结构**: `帧头(5A A5) + 长度 + 指令码(82写/83读) + 地址 + 数据 + 偏移 ADD8 校验`
*   **读取策略**: 基于基地址 `0x1000` 的全局快照式批量连续读取，单次解析 29 个寄存器，彻底解决多通道数据的时序同步与黏包问题。

## 📸 界面预览
<img width="1203" height="947" alt="637ffa2d9dda34cae4a7b3aa81c75bb2" src="https://github.com/user-attachments/assets/13248400-c617-4434-ba3d-4e3091e5e1b9" />

## 🚀 快速运行

 克隆本项目到本地：
   ```bash
   git clone [https://github.com/kel694516-droid/HotlineDeviceHostComputerSystem.git](https://github.com/kel694516-droid/HotlineDeviceHostComputerSystem.git)
