#include "widget.h"
#include "ui_widget.h"
#include "dbmanager.h"
#include "mbmaster.h"

#include <QSerialPortInfo>
#include <QCoreApplication>
#include <QDateTime>
#include <QFileDialog>
#include <QFile>
#include <QTextStream>
#include <QMessageBox>
#include <QVBoxLayout>
#include <QChartView>
#include <QLineSeries>
#include <QValueAxis>
#include <QLegend>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QPushButton>
#include <QHeaderView>
#include <QColor>
#include <QFont>
#include <QSignalBlocker>
#include <QModbusDevice>
#include <QTimer>

Widget::Widget(QWidget *parent)
    : QWidget(parent)
    , ui(new Ui::Widget)
    , m_db(nullptr)
    , m_mb(new MbMaster(this))
    , m_levelChart(new QChart)
    , m_levelAxisX(new QValueAxis)
    , m_levelAxisY(new QValueAxis)
    , m_sampleCount(0)
{
    ui->setupUi(this);

    for (int i = 0; i < 8; ++i) {
        m_lastMask[i] = 0;
        m_hasMask[i] = false;
        m_lastStoreMs[i] = 0;
    }

    /* ---------- 日志表头 ---------- */
    ui->tableWidget_log->setColumnCount(3);
    ui->tableWidget_log->setHorizontalHeaderLabels(QStringList() << "时间" << "级别" << "事件内容");
    ui->tableWidget_log->setColumnWidth(0, 122);
    ui->tableWidget_log->setColumnWidth(1, 46);
    ui->tableWidget_log->horizontalHeader()->setStretchLastSection(true);
    ui->tableWidget_log->verticalHeader()->setVisible(false);
    ui->tableWidget_log->setWordWrap(true);

    /* ---------- SQLite 本地持久化(液位+姿态采样 & 报警日志) ---------- */
    /* 数据库与可执行程序同目录, 便于随程序整体拷贝/查看 */
    const QString dbPath = QCoreApplication::applicationDirPath() + "/monitor.db";
    m_db = new DbManager(dbPath);
    QString dbErr;
    if (m_db->open(&dbErr))
        appendLog("信息", "本地数据库已就绪: " + m_db->dbPath());
    else
        appendLog("信息", "数据库未启用(" + dbErr + "), 不影响监控");

    connect(m_mb, &MbMaster::slaveData, this, &Widget::onSlaveData);
    connect(m_mb, &MbMaster::connStateChanged, this, &Widget::onConnStateChanged);

    scanPorts();
    applyConnMode(ui->comboBox_mode->currentIndex());

    /* ---------- 液位实时曲线: 1~8 号从机各一条 ---------- */
    const QList<QColor> palette = {
        Qt::red, QColor(255,140,0), Qt::green, Qt::blue,
        Qt::cyan, Qt::magenta, QColor(180,160,0), Qt::gray
    };

    m_levelAxisX->setTitleText("采样点");
    m_levelAxisX->setRange(0, 60);
    m_levelAxisX->setLabelFormat("%d");
    m_levelAxisY->setTitleText("液位 mm");
    m_levelAxisY->setRange(0, 200);
    m_levelChart->addAxis(m_levelAxisX, Qt::AlignBottom);
    m_levelChart->addAxis(m_levelAxisY, Qt::AlignLeft);

    for (int i = 0; i < 8; ++i) {
        auto *ls = new QLineSeries;
        ls->setName(QString("%1号").arg(i + 1));
        ls->setColor(palette[i]);
        m_levelChart->addSeries(ls);
        ls->attachAxis(m_levelAxisX);
        ls->attachAxis(m_levelAxisY);
        m_levelSeries.append(ls);
    }

    m_levelChart->legend()->setVisible(true);
    m_levelChart->legend()->setAlignment(Qt::AlignBottom);
    m_levelChart->legend()->setFont(QFont(font().family(), 7));
    m_levelChart->setMargins(QMargins(6, 6, 6, 6));

    auto *levelView = new QChartView(m_levelChart);
    levelView->setRenderHint(QPainter::Antialiasing);
    auto *levelLayout = new QVBoxLayout(ui->levelChartHost);
    levelLayout->setContentsMargins(0, 0, 0, 0);
    levelLayout->addWidget(levelView);

    /* 1~8 号从机多点列表(含每行独立喷淋开关) */
    initSlaveTable();
}

Widget::~Widget()
{
    m_mb->closePort();
    if (m_db) { m_db->close(); delete m_db; }
    delete ui;
}

/* ==================== 连接控制 ==================== */
void Widget::on_comboBox_mode_currentIndexChanged(int index)
{
    applyConnMode(index);
}

void Widget::applyConnMode(int mode)
{
    ui->groupSerial->setVisible(mode == 0);
    ui->groupTcp->setVisible(mode != 0);
}

void Widget::setConnStatus(const QString &text, const QString &color)
{
    ui->label_connStatus->setText(text);
    ui->label_connStatus->setStyleSheet(color.isEmpty() ? "" : QString("color: %1; font-weight:bold;").arg(color));
}

void Widget::scanPorts()
{
    ui->comboBox_port->clear();
    const auto ports = QSerialPortInfo::availablePorts();
    for (const auto &p : ports)
        ui->comboBox_port->addItem(p.portName());
    if (ui->comboBox_port->count() == 0)
        ui->comboBox_port->addItem("未发现串口");
}

void Widget::on_pushButton_connect_clicked()
{
    if (m_mb->isOpen() || m_mb->isConnecting()) {
        m_mb->closePort();
        ui->pushButton_connect->setText("连接");
        setConnStatus("未连接", "");
        return;
    }

    const int mode = ui->comboBox_mode->currentIndex();
    bool ok = false;
    if (mode == 0) {
        const QString name = ui->comboBox_port->currentText();
        if (name.isEmpty() || name == "未发现串口") {
            QMessageBox::warning(this, "错误", "未发现可用串口");
            return;
        }
        setConnStatus("串口连接中...", "orange");
        ok = m_mb->openSerial(name, ui->comboBox_baud->currentText().toInt());
    } else {
        const QString host = ui->lineEdit_ip->text().trimmed();
        if (host.isEmpty()) {
            QMessageBox::warning(this, "错误", "请填写从机模拟器 IP");
            return;
        }
        const quint16 port = quint16(ui->spinBox_tcpPort->value());
        setConnStatus("TCP 连接中...", "orange");
        appendLog("信息", QString("尝试连接 Modbus TCP %1:%2").arg(host).arg(port));
        ok = m_mb->openTcp(host, port);
    }

    if (ok) {
        ui->pushButton_connect->setText("断开");
    } else {
        ui->pushButton_connect->setText("连接");
        setConnStatus("连接失败", "red");
        QMessageBox::warning(this, "错误", "连接失败, 请检查连接参数");
    }
}

void Widget::onConnStateChanged(int state, const QString &err)
{
    const auto st = QModbusDevice::State(state);
    const bool tcp = ui->comboBox_mode->currentIndex() == 1;

    if (st == QModbusDevice::ConnectedState) {
        ui->pushButton_connect->setText("断开");
        setConnStatus(tcp ? "Modbus TCP 已连接" : "RS485 已连接", "green");
        appendLog("信息", tcp ? "Modbus TCP 链路已建立, 开始轮询 1~8 号从机"
                              : "串口链路已建立, 开始轮询 1~8 号从机");
    } else if (st == QModbusDevice::UnconnectedState) {
        ui->pushButton_connect->setText("连接");
        if (err.isEmpty())
            setConnStatus("未连接", "");
        else
            setConnStatus("未连接: " + err, "red");
    }
}

/* ==================== 指令下发(Modbus) ==================== */
/* 全部从机手动喷淋(coil0) */
void Widget::on_pushButton_spray_clicked()
{
    if (!m_mb->isOpen()) { QMessageBox::warning(this, "错误", "链路未连接"); return; }
    const bool turningOn = ui->pushButton_spray->text().contains("关");
    for (int addr = 1; addr <= 8; addr++)
        m_mb->writeCoil(addr, 0, turningOn);
    ui->pushButton_spray->setText(turningOn ? "全部喷淋: 开" : "全部喷淋: 关");
    appendLog("信息", QString("全部从机手动喷淋: %1").arg(turningOn ? "开" : "关"));
}

void Widget::on_pushButton_reset_clicked()
{
    if (!m_mb->isOpen()) { QMessageBox::warning(this, "错误", "链路未连接"); return; }
    /* coil1 报警复位: 先置 1 触发复位, 300ms 后回 0, 形成复位脉冲 */
    for (int addr = 1; addr <= 8; addr++)
        m_mb->writeCoil(addr, 1, true);
    QTimer::singleShot(300, this, [this]() {
        if (!m_mb->isOpen())
            return;
        for (int addr = 1; addr <= 8; addr++)
            m_mb->writeCoil(addr, 1, false);
    });
    appendLog("复位", "全部从机报警复位指令已下发");
}

void Widget::on_pushButton_setThresh_clicked()
{
    if (!m_mb->isOpen()) { QMessageBox::warning(this, "错误", "链路未连接"); return; }
    for (int addr = 1; addr <= 8; addr++) {
        m_mb->writeRegister(addr, 100, (uint16_t)ui->spinBox_warn->value());
        m_mb->writeRegister(addr, 101, (uint16_t)ui->spinBox_alm->value());
    }
    appendLog("信息", QString("阈值已下发至 1~8 号从机: 预警%1mm / 报警%2mm")
              .arg(ui->spinBox_warn->value()).arg(ui->spinBox_alm->value()));
}

/* ==================== 从机数据上报 ==================== */
void Widget::onSlaveData(int addr, float level, float pitch, float roll, float yaw,
                         int mask)
{
    if (addr < 1 || addr > 8) return;

    const int warn    = (mask >> 0) & 1;
    const int alm     = (mask >> 1) & 1;
    const int spray   = (mask >> 2) & 1;
    const int sounder = (mask >> 3) & 1;
    const int man     = (mask >> 4) & 1;

    updateSlaveRow(addr, level, pitch, roll, yaw, mask);

    /* 曲线滚动: 仅追加到当前从机自己那条, 各线独立保持60点窗口 */
    m_sampleCount++;
    auto *levelSeries = m_levelSeries[addr - 1];
    levelSeries->append(m_sampleCount, level);
    while (levelSeries->count() > 60)
        levelSeries->removePoints(0, 1);

    m_levelAxisX->setRange(qMax(0, m_sampleCount - 60), m_sampleCount);

    /* 每个从机独立判断状态变化: 变化点立即入库, 平时每 5s 采样一条 */
    const int idx = addr - 1;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool changed = !m_hasMask[idx] || mask != m_lastMask[idx];
    if (m_db->isOpen() && (changed || nowMs - m_lastStoreMs[idx] >= 5000)) {
        m_db->insertSample(addr, level, pitch, roll, yaw, warn, alm, spray, sounder, man);
        m_lastStoreMs[idx] = nowMs;
    }

    /* 跳变日志(按从机去抖) */
    if (m_hasMask[idx]) {
        const int prev = m_lastMask[idx];
        const int pWarn = (prev >> 0) & 1, pAlm = (prev >> 1) & 1;
        const int pMan = (prev >> 4) & 1;

        if (alm && !pAlm)
            appendLog("报警", QString("[从机%1] 液位 %2 mm 达到报警阈值, 硬联锁启动")
                      .arg(addr).arg(level, 0, 'f', 1));
        if (!alm && pAlm)
            appendLog("复位", QString("[从机%1] 报警已复位, 喷淋与声光解除").arg(addr));
        if (warn && !pWarn)
            appendLog("预警", QString("[从机%1] 液位 %2 mm 达到预警阈值")
                      .arg(addr).arg(level, 0, 'f', 1));
        if (!warn && pWarn)
            appendLog("恢复", QString("[从机%1] 液位回落至预警阈值以下").arg(addr));
        if (man && !pMan)
            appendLog("信息", QString("[从机%1] 手动喷淋已开启").arg(addr));
        if (!man && pMan)
            appendLog("信息", QString("[从机%1] 手动喷淋已关闭").arg(addr));
    }

    m_lastMask[idx] = mask;
    m_hasMask[idx] = true;
}

/* ==================== 多点列表 ==================== */
void Widget::initSlaveTable()
{
    QTableWidget *tbl = ui->tableWidget_slaves;
    tbl->setColumnCount(11);
    tbl->setHorizontalHeaderLabels(
        QStringList() << "地址" << "液位mm" << "倾角X°" << "倾角Y°" << "航向°"
                      << "状态" << "喷淋" << "声光" << "手动" << "通讯" << "独立喷淋");
    tbl->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    tbl->horizontalHeader()->setSectionResizeMode(10, QHeaderView::Fixed);
    tbl->setColumnWidth(10, 110);
    tbl->verticalHeader()->setVisible(false);
    tbl->verticalHeader()->setMinimumSectionSize(18);
    tbl->verticalHeader()->setDefaultSectionSize(26);
    tbl->setRowCount(8);
    tbl->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tbl->setSelectionMode(QAbstractItemView::NoSelection);
    tbl->setFocusPolicy(Qt::NoFocus);
    tbl->setAlternatingRowColors(true);

    for (int r = 0; r < 8; r++) {
        const int addr = r + 1;
        tbl->setItem(r, 0, new QTableWidgetItem(QString::number(addr)));
        for (int c = 1; c <= 8; c++)
            tbl->setItem(r, c, new QTableWidgetItem("--"));
        tbl->setItem(r, 9, new QTableWidgetItem("离线"));

        QPushButton *btn = new QPushButton("开喷淋");
        btn->setCheckable(true);
        const int a = addr;
        connect(btn, &QPushButton::toggled, this, [this, a, btn](bool on) {
            if (!m_mb->isOpen()) {
                const QSignalBlocker blocker(btn);
                btn->setChecked(!on);
                QMessageBox::warning(this, "错误", "链路未连接");
                return;
            }
            m_mb->writeCoil(a, 0, on);
            btn->setText(on ? "关喷淋" : "开喷淋");
            appendLog("信息", QString("[从机%1] 独立喷淋指令: %2")
                      .arg(a).arg(on ? "开" : "关"));
        });
        tbl->setCellWidget(r, 10, btn);
    }
}

void Widget::updateSlaveRow(int addr, float level, float pitch, float roll, float yaw,
                            int statusMask)
{
    if (addr < 1 || addr > 8) return;
    QTableWidget *tbl = ui->tableWidget_slaves;
    const int r = addr - 1;
    const int warn    = (statusMask >> 0) & 1;
    const int alm     = (statusMask >> 1) & 1;
    const int spray   = (statusMask >> 2) & 1;
    const int sounder = (statusMask >> 3) & 1;
    const int man     = (statusMask >> 4) & 1;

    tbl->item(r, 1)->setText(QString::number(level, 'f', 1));
    tbl->item(r, 2)->setText(QString::number(pitch, 'f', 2));
    tbl->item(r, 3)->setText(QString::number(roll, 'f', 2));
    tbl->item(r, 4)->setText(QString::number(yaw, 'f', 1));

    QTableWidgetItem *st = tbl->item(r, 5);
    if (alm)      { st->setText("报警锁存"); st->setForeground(Qt::red); }
    else if (warn){ st->setText("预警");     st->setForeground(QColor(255,140,0)); }
    else          { st->setText("正常");    st->setForeground(Qt::green); }

    tbl->item(r, 6)->setText(spray ? "开" : "关");
    tbl->item(r, 7)->setText(sounder ? "响" : "停");
    tbl->item(r, 8)->setText(man ? "开" : "关");
    tbl->item(r, 9)->setText("在线");

    /* 行内按钮跟随设备实际喷淋状态 */
    QPushButton *btn = qobject_cast<QPushButton *>(tbl->cellWidget(r, 10));
    if (btn && btn->isChecked() != bool(spray)) {
        const QSignalBlocker blocker(btn);
        btn->setChecked(spray);
        btn->setText(spray ? "关喷淋" : "开喷淋");
    }
}

/* ==================== 日志 ==================== */
void Widget::appendLog(const QString &level, const QString &msg)
{
    const int row = ui->tableWidget_log->rowCount();
    ui->tableWidget_log->insertRow(row);
    ui->tableWidget_log->setItem(row, 0, new QTableWidgetItem(QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss")));
    ui->tableWidget_log->setItem(row, 1, new QTableWidgetItem(level));
    ui->tableWidget_log->setItem(row, 2, new QTableWidgetItem(msg));
    ui->tableWidget_log->resizeRowToContents(row);
    ui->tableWidget_log->scrollToBottom();

    if (m_db->isOpen())
        m_db->insertAlarm(level, msg);
}

void Widget::on_pushButton_export_clicked()
{
    const QString path = QFileDialog::getSaveFileName(this, "导出报警日志",
                                                      "alarm_log.csv", "CSV 文件 (*.csv)");
    if (path.isEmpty()) return;

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QMessageBox::warning(this, "错误", "无法写入文件");
        return;
    }
    QTextStream out(&f);
    out << "时间,级别,事件内容\n";
    for (int r = 0; r < ui->tableWidget_log->rowCount(); r++) {
        out << ui->tableWidget_log->item(r, 0)->text() << ","
            << ui->tableWidget_log->item(r, 1)->text() << ","
            << ui->tableWidget_log->item(r, 2)->text() << "\n";
    }
    f.close();
    QMessageBox::information(this, "完成", "日志已导出: " + path);
}
