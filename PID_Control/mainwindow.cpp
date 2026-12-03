#include "mainwindow.h"
#include "ui_mainwindow.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileDialog>
#include <QMessageBox>
#include <QSignalBlocker>

namespace {

// 通信协议与寄存器地址定义（依据《热线控制器通信协议》）
namespace Protocol {
constexpr qint32 kBaudRate = 921600;
constexpr int kPollIntervalMs = 100;

constexpr uint8_t kFrameHead1 = 0x5A;
constexpr uint8_t kFrameHead2 = 0xA5;
constexpr uint8_t kCmdWrite = 0x82;
constexpr uint8_t kCmdRead = 0x83;

constexpr uint16_t kRegBase = 0x1000;
constexpr uint8_t kReadRegCount = 0x1D; // 连续读取 0x1000 ~ 0x101C 共 29 个寄存器

constexpr uint16_t kRegTargetTemp = 0x1008;      // 设定温度 3 恒温目标值（℃ * 10，int16）
constexpr uint16_t kRegActualTemp = 0x1015;      // 实际温度 3（℃ * 10，int16）
constexpr uint16_t kRegActualVolt = 0x1016;      // 实际输出电压（mV，uint16）
constexpr uint16_t kRegActualCurr = 0x1017;      // 实际输出电流（mA，uint16）
constexpr uint16_t kRegActualPower = 0x1018;     // 实际输出功率（0.1 W，uint16）
constexpr uint16_t kRegCurrentP = 0x1019;        // 当前生效 P 参数（* 100，uint16）
constexpr uint16_t kRegCurrentI = 0x101A;        // 当前生效 I 参数（* 100，uint16）
constexpr uint16_t kRegCurrentD = 0x101B;        // 当前生效 D 参数（* 100，uint16）
constexpr uint16_t kRegAlarmStatus = 0x101C;     // 报警状态字（0=正常，1=超温，2=过流，3=过压，4=过载）
constexpr uint16_t kRegHotwireControl = 0x101D;  // 热线启停控制寄存器（1=开启，0=关闭）
// 预留扩展寄存器地址：外壳加热控制接口，待下位机协议正式定义后启用对齐
constexpr uint16_t kRegShellControl = 0x101E;

constexpr int kDataPayloadOffset = 7;            // 读应答帧中首个寄存器数据起始字节索引
constexpr int kMinDataLen = 4;                   // 最小合法数据域长度（CMD + Addr2 + Count）
constexpr int kMinFrameLen = 3 + kMinDataLen + 1;
constexpr int kReadResponseFrameLen = 66;        // 读取 0x1D 个寄存器对应的完整应答帧长
constexpr int kMaxRxBufferSize = 4096;           // 串口接收缓存上限，防止异常断帧导致内存膨胀

constexpr uint16_t kAlarmNormal = 0;
constexpr uint16_t kAlarmOverTemp = 1;
constexpr uint16_t kAlarmOverCurrent = 2;
constexpr uint16_t kAlarmOverVoltage = 3;
constexpr uint16_t kAlarmOverload = 4;
} // namespace Protocol

// 界面与绘图性能保护常量
constexpr int kPlotGraphCount = 4;
constexpr double kPlotWindowSeconds = 10.0;
constexpr double kMaxPlotHistorySeconds = 3600.0; // 实时波形最多保留最近 1 小时数据点
constexpr int kMaxLogLines = 500;                 // 日志框最大保留行数，防止长时间运行内存溢出
constexpr uint32_t kRxLogIntervalFrames = 10;     // 接收日志节流周期（首帧及每 10 帧输出一次）

// 计算指定寄存器在读应答帧（基地址 0x1000）中的字节偏移
constexpr int registerByteOffset(uint16_t regAddr)
{
    return Protocol::kDataPayloadOffset + static_cast<int>(regAddr - Protocol::kRegBase) * 2;
}

uint16_t readUInt16BE(const QByteArray &frame, int offset)
{
    const auto high = static_cast<uint8_t>(frame.at(offset));
    const auto low = static_cast<uint8_t>(frame.at(offset + 1));
    return static_cast<uint16_t>((high << 8) | low);
}

int16_t readInt16BE(const QByteArray &frame, int offset)
{
    return static_cast<int16_t>(readUInt16BE(frame, offset));
}

void appendUInt16BE(QByteArray &frame, uint16_t value)
{
    frame.append(static_cast<char>((value >> 8) & 0xFF));
    frame.append(static_cast<char>(value & 0xFF));
}

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
{
    ui->setupUi(this);

    // 限制日志框最大块数，避免工业上位机长时间运行产生卡顿或内存膨胀
    ui->textBrowser->document()->setMaximumBlockCount(kMaxLogLines);

    // 1. 初始化实时波形图表
    setupPlot();

    // 2. 初始化设定温度输入框范围与精度（协议格式：℃ * 10，int16）
    ui->spin_temp->setDecimals(1);
    ui->spin_temp->setRange(-3276.8, 3276.7);
    ui->spin_temp->setSingleStep(0.1);

    // 3. 初始化串口对象并扫描当前可用端口
    serialPort = new QSerialPort(this);
    const auto availablePorts = QSerialPortInfo::availablePorts();
    for (const QSerialPortInfo &info : availablePorts) {
        ui->comboPort->addItem(info.portName());
    }

    // 4. 初始化 100 ms 周期数据读取定时器（串口连接成功后启动）
    dataTimer = new QTimer(this);

    // 5. 统一显式绑定信号与槽
    initConnections();
}

MainWindow::~MainWindow()
{
    if (dataTimer != nullptr && dataTimer->isActive()) {
        dataTimer->stop();
    }
    if (isCollecting) {
        finalizeExcelCollection(false);
    }
    if (serialPort != nullptr && serialPort->isOpen()) {
        serialPort->close();
    }
    delete ui;
}

void MainWindow::initConnections()
{
    connect(serialPort, &QSerialPort::readyRead, this, &MainWindow::receiveSerialData);
    connect(serialPort, &QSerialPort::errorOccurred, this, &MainWindow::handleSerialError);
    connect(dataTimer, &QTimer::timeout, this, &MainWindow::updateData);

    connect(ui->btnConnect, &QPushButton::clicked, this, &MainWindow::handleConnectClicked);
    connect(ui->spin_temp, &QDoubleSpinBox::editingFinished, this, &MainWindow::handleTempEditingFinished);
    connect(ui->btn_hotwire, &QPushButton::clicked, this, &MainWindow::handleHotwireClicked);
    connect(ui->btn_shell, &QPushButton::clicked, this, &MainWindow::handleShellClicked);
    connect(ui->btn_collect, &QPushButton::clicked, this, &MainWindow::handleCollectClicked);
    connect(ui->btn_browse, &QPushButton::clicked, this, &MainWindow::handleBrowseClicked);
    connect(ui->btn_clear, &QPushButton::clicked, this, &MainWindow::handleClearClicked);
    connect(ui->btn_playback, &QPushButton::clicked, this, &MainWindow::handlePlaybackClicked);
}

void MainWindow::appendLog(const QString &message)
{
    const QString timestamp = QDateTime::currentDateTime().toString("HH:mm:ss.zzz");
    ui->textBrowser->append(QString("[%1] %2").arg(timestamp, message));
}

void MainWindow::setupPlot()
{
    // 添加 4 条监测曲线（索引：0=功率，1=电流，2=电压，3=温度）
    ui->widget->addGraph();
    ui->widget->graph(0)->setPen(QPen(Qt::red));
    ui->widget->graph(0)->setName("热线功率");

    ui->widget->addGraph();
    ui->widget->graph(1)->setPen(QPen(Qt::blue));
    ui->widget->graph(1)->setName("热线电流");

    ui->widget->addGraph();
    ui->widget->graph(2)->setPen(QPen(Qt::green));
    ui->widget->graph(2)->setName("热线电压");

    ui->widget->addGraph();
    ui->widget->graph(3)->setPen(QPen(QColor(255, 165, 0)));
    ui->widget->graph(3)->setName("热线温度");

    // 设置 X 轴为时间格式
    QSharedPointer<QCPAxisTickerDateTime> dateTimeTicker(new QCPAxisTickerDateTime);
    dateTimeTicker->setDateTimeFormat("hh:mm:ss");
    ui->widget->xAxis->setTicker(dateTimeTicker);
    ui->widget->xAxis->setLabel("时间");
    ui->widget->yAxis->setLabel("数值");

    // 设置初始坐标范围并开启拖拽与缩放交互
    ui->widget->xAxis->setRange(0, kPlotWindowSeconds);
    ui->widget->yAxis->setRange(0, 100);
    ui->widget->setInteractions(QCP::iRangeDrag | QCP::iRangeZoom);
    ui->widget->legend->setVisible(true);

    // 限制 X 轴缩放跨度（最小 0.1 秒，最大 30 天），防止极端缩放引发坐标轴异常
    connect(ui->widget->xAxis, QOverload<const QCPRange &>::of(&QCPAxis::rangeChanged),
            this, [this](const QCPRange &newRange) {
        constexpr double minSpan = 0.1;
        constexpr double maxSpan = 86400.0 * 30;
        const double currentSpan = newRange.size();
        if (currentSpan < minSpan || currentSpan > maxSpan) {
            const double targetSpan = qBound(minSpan, currentSpan, maxSpan);
            const double center = newRange.center();
            QSignalBlocker blocker(ui->widget->xAxis);
            ui->widget->xAxis->setRange(center - targetSpan / 2.0, center + targetSpan / 2.0);
        }
    });
}

void MainWindow::resetControlButtonStates()
{
    isHotwireOn = false;
    ui->btn_hotwire->setText("热线启动/关闭");
    ui->btn_hotwire->setStyleSheet("");

    isShellOn = false;
    ui->btn_shell->setText("外壳加热开/关");
    ui->btn_shell->setStyleSheet("");
}

void MainWindow::handleConnectClicked()
{
    if (serialPort->isOpen()) {
        dataTimer->stop();
        if (isCollecting) {
            finalizeExcelCollection(true);
        }
        serialPort->close();
        readBuffer.clear();
        hwParamValid = false;
        lastAlarmStatus = -1;
        rxFrameCounter = 0;
        resetControlButtonStates();

        ui->btnConnect->setText("连接设备");
        ui->comboPort->setEnabled(true);
        appendLog("串口连接已断开。");
        return;
    }

    // 若启动时无可用端口，尝试重新扫描一次串口列表
    if (ui->comboPort->count() == 0) {
        const auto availablePorts = QSerialPortInfo::availablePorts();
        for (const QSerialPortInfo &info : availablePorts) {
            ui->comboPort->addItem(info.portName());
        }
    }

    const QString portName = ui->comboPort->currentText().trimmed();
    if (portName.isEmpty()) {
        QMessageBox::warning(this, "提示", "未检测到可用串口，请检查设备连接后重试。");
        return;
    }

    serialPort->setPortName(portName);
    serialPort->setBaudRate(Protocol::kBaudRate);
    serialPort->setDataBits(QSerialPort::Data8);
    serialPort->setParity(QSerialPort::NoParity);
    serialPort->setStopBits(QSerialPort::OneStop);
    serialPort->setFlowControl(QSerialPort::NoFlowControl);

    if (serialPort->open(QIODevice::ReadWrite)) {
        readBuffer.clear();
        hwParamValid = false;
        lastAlarmStatus = -1;
        rxFrameCounter = 0;

        ui->btnConnect->setText("断开连接");
        ui->comboPort->setEnabled(false);
        dataTimer->start(Protocol::kPollIntervalMs);
        appendLog(QString("串口 %1 已连接（%2 bps）。").arg(portName).arg(Protocol::kBaudRate));
    } else {
        QMessageBox::warning(this, "错误",
                             QString("无法打开串口 %1：%2").arg(portName, serialPort->errorString()));
    }
}

void MainWindow::handleSerialError(QSerialPort::SerialPortError error)
{
    if (error == QSerialPort::NoError) {
        return;
    }
    if (error == QSerialPort::ResourceError && serialPort->isOpen()) {
        dataTimer->stop();
        if (isCollecting) {
            finalizeExcelCollection(true);
        }
        serialPort->close();
        readBuffer.clear();
        hwParamValid = false;
        lastAlarmStatus = -1;
        resetControlButtonStates();

        ui->btnConnect->setText("连接设备");
        ui->comboPort->setEnabled(true);
        appendLog("串口连接意外中断（设备可能已拔出）。");
        QMessageBox::critical(this, "通信异常", "串口设备连接意外中断，请检查线缆与供电。");
    }
}

void MainWindow::updateData()
{
    if (serialPort->isOpen()) {
        sendReadCommand(Protocol::kRegBase, Protocol::kReadRegCount);
    }
}

void MainWindow::sendReadCommand(uint16_t address, uint8_t wordCount)
{
    if (!serialPort->isOpen()) {
        return;
    }

    QByteArray frame;
    frame.reserve(8);
    frame.append(static_cast<char>(Protocol::kFrameHead1));
    frame.append(static_cast<char>(Protocol::kFrameHead2));
    frame.append(static_cast<char>(0x04)); // 数据长度：命令字(1) + 地址(2) + 读取字数(1)
    frame.append(static_cast<char>(Protocol::kCmdRead));
    appendUInt16BE(frame, address);
    frame.append(static_cast<char>(wordCount));
    frame.append(static_cast<char>(calculateADD8(frame)));

    serialPort->write(frame);
}

bool MainWindow::sendWriteCommand(uint16_t address, uint16_t value)
{
    if (!serialPort->isOpen()) {
        QMessageBox::warning(this, "未连接", "请先连接设备串口后再执行参数写入或控制操作。");
        return false;
    }

    QByteArray frame;
    frame.reserve(10);
    frame.append(static_cast<char>(Protocol::kFrameHead1));
    frame.append(static_cast<char>(Protocol::kFrameHead2));
    frame.append(static_cast<char>(0x06)); // 数据长度：命令字(1) + 地址(2) + 写入字数(1) + 数据(2)
    frame.append(static_cast<char>(Protocol::kCmdWrite));
    appendUInt16BE(frame, address);
    frame.append(static_cast<char>(0x01)); // 单次写入 1 个寄存器字
    appendUInt16BE(frame, value);
    frame.append(static_cast<char>(calculateADD8(frame)));

    const qint64 written = serialPort->write(frame);
    if (written != frame.size()) {
        appendLog(QString("[TX-Write 失败] %1").arg(serialPort->errorString()));
        return false;
    }

    appendLog("[TX-Write] " + QString::fromLatin1(frame.toHex(' ').toUpper()));
    return true;
}

uint8_t MainWindow::calculateADD8(const QByteArray &data)
{
    uint8_t sum = 0;
    // 协议校验规则：从“数据长度”字节（索引 2）累加至校验位前一字节，取低 8 位减 1
    for (int i = 2; i < data.size(); ++i) {
        sum = static_cast<uint8_t>(sum + static_cast<uint8_t>(data.at(i)));
    }
    return static_cast<uint8_t>(sum - 1);
}

void MainWindow::receiveSerialData()
{
    readBuffer.append(serialPort->readAll());

    // 接收缓存超限保护：丢弃最旧字节，避免干扰报文或断帧长期滞留导致内存溢出
    if (readBuffer.size() > Protocol::kMaxRxBufferSize) {
        readBuffer.remove(0, readBuffer.size() - Protocol::kMaxRxBufferSize);
        qWarning() << "串口接收缓存超出上限，已截断旧数据";
    }

    static const QByteArray kFrameHeader = []() {
        QByteArray header;
        header.append(static_cast<char>(Protocol::kFrameHead1));
        header.append(static_cast<char>(Protocol::kFrameHead2));
        return header;
    }();

    while (readBuffer.size() >= Protocol::kMinFrameLen) {
        const int headerIndex = readBuffer.indexOf(kFrameHeader);
        if (headerIndex < 0) {
            // 若末尾字节为 0x5A，可能属于下一帧被拆包的帧头首字节，保留该字节等待续传
            if (!readBuffer.isEmpty() && static_cast<uint8_t>(readBuffer.back()) == Protocol::kFrameHead1) {
                readBuffer.remove(0, readBuffer.size() - 1);
            } else {
                readBuffer.clear();
            }
            break;
        }

        if (headerIndex > 0) {
            readBuffer.remove(0, headerIndex);
        }

        if (readBuffer.size() < Protocol::kMinFrameLen) {
            break;
        }

        const uint8_t dataLen = static_cast<uint8_t>(readBuffer.at(2));
        if (dataLen < Protocol::kMinDataLen) {
            // 长度字段非法，判定为假帧头并跳过 2 字节重新同步
            readBuffer.remove(0, 2);
            continue;
        }

        const int frameLen = 3 + static_cast<int>(dataLen) + 1;
        if (frameLen > Protocol::kMaxRxBufferSize) {
            readBuffer.remove(0, 2);
            continue;
        }

        if (readBuffer.size() < frameLen) {
            break;
        }

        const QByteArray payloadForChecksum = readBuffer.left(frameLen - 1);
        const uint8_t calcSum = calculateADD8(payloadForChecksum);
        const uint8_t recvSum = static_cast<uint8_t>(readBuffer.at(frameLen - 1));

        if (calcSum != recvSum) {
            qWarning() << "串口帧 ADD8 校验失败，计算:" << Qt::hex << calcSum << "接收:" << recvSum;
            appendLog(QString("[RX 校验失败] 计算=0x%1 接收=0x%2")
                          .arg(calcSum, 2, 16, QChar('0'))
                          .arg(recvSum, 2, 16, QChar('0'))
                          .toUpper());
            // 仅跳过当前 2 字节帧头，避免错误丢弃紧随其后的正常数据帧
            readBuffer.remove(0, 2);
            continue;
        }

        const QByteArray validFrame = readBuffer.left(frameLen);
        readBuffer.remove(0, frameLen);

        ++rxFrameCounter;
        if (rxFrameCounter == 1 || (rxFrameCounter % kRxLogIntervalFrames) == 0) {
            appendLog(QString("[RX #%1] %2")
                          .arg(rxFrameCounter)
                          .arg(QString::fromLatin1(validFrame.toHex(' ').toUpper())));
        }

        parseReadResponse(validFrame);
    }
}

void MainWindow::parseReadResponse(const QByteArray &frame)
{
    if (frame.size() < Protocol::kMinFrameLen) {
        return;
    }

    const uint8_t cmd = static_cast<uint8_t>(frame.at(3));
    if (cmd != Protocol::kCmdRead) {
        return;
    }

    const uint16_t addr = readUInt16BE(frame, 4);
    const uint8_t count = static_cast<uint8_t>(frame.at(6));
    if (addr != Protocol::kRegBase || count < Protocol::kReadRegCount
        || frame.size() < Protocol::kReadResponseFrameLen) {
        return;
    }

    // 1. 同步设定温度与当前生效 PID 参数（只读回显）
    const int16_t setTempRaw = readInt16BE(frame, registerByteOffset(Protocol::kRegTargetTemp));
    hwSetTempRaw = setTempRaw;
    hwParamValid = true;

    if (!ui->spin_temp->hasFocus()) {
        QSignalBlocker blocker(ui->spin_temp);
        ui->spin_temp->setValue(setTempRaw / 10.0);
    }

    const uint16_t curPRaw = readUInt16BE(frame, registerByteOffset(Protocol::kRegCurrentP));
    const uint16_t curIRaw = readUInt16BE(frame, registerByteOffset(Protocol::kRegCurrentI));
    const uint16_t curDRaw = readUInt16BE(frame, registerByteOffset(Protocol::kRegCurrentD));
    ui->lcd_cur_p->display(QString::number(curPRaw / 100.0, 'f', 2));
    ui->lcd_cur_i->display(QString::number(curIRaw / 100.0, 'f', 2));
    ui->lcd_cur_d->display(QString::number(curDRaw / 100.0, 'f', 2));

    // 2. 解析实时物理量
    const int16_t tempRaw = readInt16BE(frame, registerByteOffset(Protocol::kRegActualTemp));
    const double actualTemp = tempRaw / 10.0;

    const uint16_t voltRaw = readUInt16BE(frame, registerByteOffset(Protocol::kRegActualVolt));
    const double actualVolt = voltRaw / 1000.0;

    const uint16_t currRaw = readUInt16BE(frame, registerByteOffset(Protocol::kRegActualCurr));
    const double actualCurr = currRaw / 1000.0;

    const uint16_t pwrRaw = readUInt16BE(frame, registerByteOffset(Protocol::kRegActualPower));
    const double actualPwr = pwrRaw / 10.0;

    ui->lcd_hot_temp->display(actualTemp);
    ui->lcd_hot_voltage->display(actualVolt);
    ui->lcd_hot_current->display(actualCurr);
    ui->lcd_hot_power->display(actualPwr);

    // 3. 刷新实时波形并淘汰过期历史数据，保持内存稳定
    const double key = QDateTime::currentMSecsSinceEpoch() / 1000.0;
    ui->widget->graph(0)->addData(key, actualPwr);
    ui->widget->graph(1)->addData(key, actualCurr);
    ui->widget->graph(2)->addData(key, actualVolt);
    ui->widget->graph(3)->addData(key, actualTemp);

    const double pruneBefore = key - kMaxPlotHistorySeconds;
    for (int i = 0; i < kPlotGraphCount; ++i) {
        ui->widget->graph(i)->data()->removeBefore(pruneBefore);
    }

    ui->widget->xAxis->setRange(key, kPlotWindowSeconds, Qt::AlignRight);
    ui->widget->replot();

    // 4. 写入 Excel 采集缓存
    if (isCollecting && excelDoc != nullptr) {
        const QDateTime now = QDateTime::currentDateTime();
        excelDoc->write(excelRow, 1, now.toString("yyyy-MM-dd"));
        excelDoc->write(excelRow, 2, now.toString("HH:mm:ss.zzz"));
        excelDoc->write(excelRow, 3, actualPwr);
        excelDoc->write(excelRow, 4, actualCurr);
        excelDoc->write(excelRow, 5, actualVolt);
        excelDoc->write(excelRow, 6, actualTemp);
        ++excelRow;
    }

    // 5. 更新设备运行与报警状态指示灯
    const uint16_t alarmStatus = readUInt16BE(frame, registerByteOffset(Protocol::kRegAlarmStatus));
    updateAlarmIndicators(alarmStatus);
}

void MainWindow::updateAlarmIndicators(uint16_t alarmStatus)
{
    if (static_cast<int>(alarmStatus) == lastAlarmStatus) {
        return;
    }
    lastAlarmStatus = static_cast<int>(alarmStatus);

    static const QString kNormalStyle = "background-color: lightgray; color: black; border-radius: 5px; padding: 2px;";
    static const QString kAlarmStyle = "background-color: red; color: white; border-radius: 5px; padding: 2px;";
    static const QString kRunningStyle = "background-color: lightgreen; color: black; border-radius: 5px; padding: 2px;";

    ui->label_alarm_temp->setStyleSheet(alarmStatus == Protocol::kAlarmOverTemp ? kAlarmStyle : kNormalStyle);
    ui->label_alarm_current->setStyleSheet(alarmStatus == Protocol::kAlarmOverCurrent ? kAlarmStyle : kNormalStyle);
    ui->label_status->setStyleSheet(alarmStatus == Protocol::kAlarmNormal ? kRunningStyle : kNormalStyle);

    if (alarmStatus == Protocol::kAlarmOverVoltage) {
        appendLog("[报警] 检测到设备过压报警状态（状态码 3）。");
    } else if (alarmStatus == Protocol::kAlarmOverload) {
        appendLog("[报警] 检测到设备过载报警状态（状态码 4）。");
    }
}

void MainWindow::handleTempEditingFinished()
{
    if (!serialPort->isOpen()) {
        ui->spin_temp->clearFocus();
        return;
    }

    // 协议要求：温度值 * 10（int16，四舍五入避免浮点精度误差）
    const auto val = static_cast<int16_t>(qRound(ui->spin_temp->value() * 10.0));
    if (hwParamValid && val != hwSetTempRaw) {
        sendWriteCommand(Protocol::kRegTargetTemp, static_cast<uint16_t>(val));
    }
    ui->spin_temp->clearFocus();
}

void MainWindow::handleHotwireClicked()
{
    const bool nextState = !isHotwireOn;
    const uint16_t commandVal = nextState ? 0x0001 : 0x0000;
    if (!sendWriteCommand(Protocol::kRegHotwireControl, commandVal)) {
        return;
    }

    isHotwireOn = nextState;
    if (isHotwireOn) {
        ui->btn_hotwire->setText("热线已开启");
        ui->btn_hotwire->setStyleSheet("background-color: #ffcccc; color: red; font-weight: bold;");
    } else {
        ui->btn_hotwire->setText("热线启动/关闭");
        ui->btn_hotwire->setStyleSheet("");
    }
}

void MainWindow::handleShellClicked()
{
    const bool nextState = !isShellOn;
    const uint16_t commandVal = nextState ? 0x0001 : 0x0000;
    if (!sendWriteCommand(Protocol::kRegShellControl, commandVal)) {
        return;
    }

    isShellOn = nextState;
    if (isShellOn) {
        ui->btn_shell->setText("外壳加热已开启");
        ui->btn_shell->setStyleSheet("background-color: #ffcccc; color: red; font-weight: bold;");
    } else {
        ui->btn_shell->setText("外壳加热开/关");
        ui->btn_shell->setStyleSheet("");
    }
}

bool MainWindow::finalizeExcelCollection(bool logToUi)
{
    isCollecting = false;
    ui->btn_collect->setText("数据采集开/关");
    ui->btn_collect->setStyleSheet("");

    if (excelDoc == nullptr) {
        return true;
    }

    const bool saved = excelDoc->saveAs(currentFileName);
    delete excelDoc;
    excelDoc = nullptr;

    if (logToUi) {
        if (saved) {
            appendLog("<<< 采集停止，文件已保存: " + currentFileName);
        } else {
            appendLog("<<< 采集停止，但保存文件失败: " + currentFileName);
            QMessageBox::warning(this, "保存失败", "Excel 文件写入失败，请检查目标目录权限或文件占用状态。");
        }
    }
    return saved;
}

void MainWindow::handleCollectClicked()
{
    if (!isCollecting) {
        isCollecting = true;
        ui->btn_collect->setText("停止采集");
        ui->btn_collect->setStyleSheet("background-color: lightgreen; font-weight: bold;");

        if (excelDoc != nullptr) {
            delete excelDoc;
            excelDoc = nullptr;
        }
        excelDoc = new QXlsx::Document(this);
        excelRow = 2;

        // 写入表头字段
        excelDoc->write("A1", "日期");
        excelDoc->write("B1", "时间");
        excelDoc->write("C1", "热线功率(W)");
        excelDoc->write("D1", "热线电流(A)");
        excelDoc->write("E1", "热线电压(V)");
        excelDoc->write("F1", "热线温度(℃)");

        QString savePath = ui->lineEdit_path->text().trimmed();
        if (savePath.isEmpty() || savePath == "路径显示" || !QDir(savePath).exists()) {
            savePath = QDir::currentPath();
            ui->lineEdit_path->setText(savePath);
        }

        const QString timeStr = QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
        currentFileName = QDir(savePath).filePath(timeStr + "_Data.xlsx");
        appendLog(">>> 开始采集数据，目标文件: " + currentFileName);
    } else {
        finalizeExcelCollection(true);
    }
}

void MainWindow::handleBrowseClicked()
{
    QString initialDir = ui->lineEdit_path->text().trimmed();
    if (initialDir.isEmpty() || initialDir == "路径显示" || !QDir(initialDir).exists()) {
        initialDir = QDir::currentPath();
    }

    const QString dir = QFileDialog::getExistingDirectory(this, "选择数据保存路径", initialDir);
    if (!dir.isEmpty()) {
        ui->lineEdit_path->setText(dir);
    }
}

void MainWindow::handleClearClicked()
{
    for (int i = 0; i < kPlotGraphCount; ++i) {
        ui->widget->graph(i)->data()->clear();
    }
    ui->widget->replot();

    ui->lcd_hot_temp->display(0);
    ui->lcd_hot_power->display(0);
    ui->lcd_hot_current->display(0);
    ui->lcd_hot_voltage->display(0);
    ui->lcd_cur_p->display(0);
    ui->lcd_cur_i->display(0);
    ui->lcd_cur_d->display(0);

    ui->textBrowser->clear();
    appendLog(">>> 数据与图表清除完毕。");
}

void MainWindow::handlePlaybackClicked()
{
    if (serialPort->isOpen()) {
        QMessageBox::information(this, "提示", "请先断开串口设备连接，再进行历史数据回放。");
        return;
    }

    QString initialDir = ui->lineEdit_path->text().trimmed();
    if (initialDir.isEmpty() || initialDir == "路径显示" || !QDir(initialDir).exists()) {
        initialDir = QDir::currentPath();
    }

    const QString fileName = QFileDialog::getOpenFileName(this, "选择回放数据", initialDir, "Excel 文件 (*.xlsx)");
    if (fileName.isEmpty()) {
        return;
    }

    handleClearClicked();
    appendLog(">>> 正在加载回放数据，请稍候...");

    QXlsx::Document xlsx(fileName);
    if (!xlsx.load()) {
        appendLog("<<< 读取文件失败！请检查文件是否损坏或被其他程序占用。");
        return;
    }

    const QXlsx::CellRange dim = xlsx.dimension();
    if (!dim.isValid() || dim.lastRow() < 2) {
        appendLog("<<< Excel 文件中不包含可回放的数据行。");
        return;
    }

    const int maxRow = dim.lastRow();
    int loadedCount = 0;

    for (int row = 2; row <= maxRow; ++row) {
        const QString dateStr = xlsx.read(row, 1).toString().trimmed();
        const QString timeStr = xlsx.read(row, 2).toString().trimmed();
        const QString dateTimeStr = dateStr + " " + timeStr;

        // 兼容带 1~3 位毫秒及无毫秒的时间戳格式
        QDateTime dateTime = QDateTime::fromString(dateTimeStr, "yyyy-MM-dd HH:mm:ss.z");
        if (!dateTime.isValid()) {
            dateTime = QDateTime::fromString(dateTimeStr, "yyyy-MM-dd HH:mm:ss");
        }

        if (dateTime.isValid()) {
            const double key = dateTime.toMSecsSinceEpoch() / 1000.0;
            const double pwr = xlsx.read(row, 3).toDouble();
            const double curr = xlsx.read(row, 4).toDouble();
            const double volt = xlsx.read(row, 5).toDouble();
            const double temp = xlsx.read(row, 6).toDouble();

            ui->widget->graph(0)->addData(key, pwr);
            ui->widget->graph(1)->addData(key, curr);
            ui->widget->graph(2)->addData(key, volt);
            ui->widget->graph(3)->addData(key, temp);
            ++loadedCount;
        }
    }

    if (loadedCount > 0) {
        ui->widget->rescaleAxes();
        ui->widget->replot();
        appendLog(QString("<<< 回放数据加载完成，共载入 %1 条采样点。").arg(loadedCount));
    } else {
        ui->widget->replot();
        appendLog("<<< 未读取到有效回放数据，请检查文件内容格式。");
    }
}
