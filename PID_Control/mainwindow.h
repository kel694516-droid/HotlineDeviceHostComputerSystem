#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <cstdint>

#include <QMainWindow>
#include <QSerialPort>
#include <QSerialPortInfo>
#include <QTimer>

#include "xlsxdocument.h"

QT_BEGIN_NAMESPACE
namespace Ui {
class MainWindow;
}
QT_END_NAMESPACE

/**
 * @brief 热线控制器上位机主窗口类
 *
 * 负责串口通信（921600 bps）、二进制协议帧组装与 ADD8 校验解析、
 * 实时多通道波形绘制、目标温度下发、设备开关控制、Excel 采集与历史回放。
 */
class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

private:
    Ui::MainWindow *ui = nullptr;

    // === 串口与轮询定时器 ===
    QTimer *dataTimer = nullptr;        // 100 ms 周期读取定时器
    QSerialPort *serialPort = nullptr;  // 串口通信实例
    QByteArray readBuffer;              // 串口接收环形缓存

    // === 设备与采集运行状态 ===
    bool isHotwireOn = false;           // 热线电源开关状态
    bool isShellOn = false;             // 外壳加热开关状态（预留）
    bool isCollecting = false;          // Excel 数据采集状态
    int lastAlarmStatus = -1;           // 上一次报警状态码（-1 表示未初始化）
    uint32_t rxFrameCounter = 0;        // 有效应答帧计数，用于日志节流

    // === Excel 数据采集对象 ===
    QXlsx::Document *excelDoc = nullptr; // 当前采集中 Excel 文档指针
    int excelRow = 2;                    // 当前写入行号（第 1 行为表头）
    QString currentFileName;             // 当前采集文件保存路径

    // === 硬件同步参数缓存 ===
    int16_t hwSetTempRaw = 0;           // 最近一次硬件回读的设定温度原始值（℃ * 10）
    bool hwParamValid = false;          // 是否已成功同步过至少一帧硬件参数

    // === 内部辅助方法 ===
    void setupPlot();
    void initConnections();
    void appendLog(const QString &message);
    void updateAlarmIndicators(uint16_t alarmStatus);
    void resetControlButtonStates();
    bool finalizeExcelCollection(bool logToUi);

    void sendReadCommand(uint16_t address, uint8_t wordCount);
    bool sendWriteCommand(uint16_t address, uint16_t value);
    static uint8_t calculateADD8(const QByteArray &data);
    void parseReadResponse(const QByteArray &frame);

private slots:
    void updateData();
    void receiveSerialData();
    void handleSerialError(QSerialPort::SerialPortError error);
    void handleConnectClicked();
    void handleTempEditingFinished();
    void handleHotwireClicked();
    void handleShellClicked();
    void handleCollectClicked();
    void handleBrowseClicked();
    void handleClearClicked();
    void handlePlaybackClicked();
};

#endif // MAINWINDOW_H
