#include "mbmaster.h"

#include <QModbusRtuSerialClient>
#include <QModbusTcpClient>
#include <QModbusDataUnit>
#include <QModbusReply>
#include <QSerialPort>
#include <QVariant>

MbMaster::MbMaster(QObject *parent)
    : QObject(parent)
    , m_client(nullptr)
    , m_pollTimer(new QTimer(this))
    , m_nextAddr(1)
    , m_busy(false)
{
    m_pollTimer->setInterval(150);
    connect(m_pollTimer, &QTimer::timeout, this, &MbMaster::onPollTick);
}

MbMaster::~MbMaster()
{
    closePort();
}

/* ---------- 串口 RTU 链路 ---------- */
bool MbMaster::openSerial(const QString &name, int baud)
{
    closePort();

    auto *client = new QModbusRtuSerialClient(this);
    client->setConnectionParameter(QModbusDevice::SerialPortNameParameter, QVariant(name));
    client->setConnectionParameter(QModbusDevice::SerialBaudRateParameter, QVariant(baud));
    client->setConnectionParameter(QModbusDevice::SerialDataBitsParameter,
                                   QVariant(int(QSerialPort::Data8)));
    client->setConnectionParameter(QModbusDevice::SerialParityParameter,
                                   QVariant::fromValue(QSerialPort::NoParity));
    client->setConnectionParameter(QModbusDevice::SerialStopBitsParameter,
                                   QVariant::fromValue(QSerialPort::OneStop));
    m_client = client;

    return startClient();
}

/* ---------- Modbus TCP 链路 ---------- */
bool MbMaster::openTcp(const QString &host, quint16 port)
{
    closePort();

    auto *client = new QModbusTcpClient(this);
    client->setConnectionParameter(QModbusDevice::NetworkAddressParameter, QVariant(host));
    client->setConnectionParameter(QModbusDevice::NetworkPortParameter, QVariant(int(port)));
    m_client = client;

    return startClient();
}

bool MbMaster::startClient()
{
    m_busy = false;
    m_nextAddr = 1;

    /* 单次应答超时 600ms, 不自动重试, 由轮询顺序自然跳过掉线从机 */
    m_client->setTimeout(600);
    m_client->setNumberOfRetries(0);

    connect(m_client, &QModbusClient::stateChanged, this, &MbMaster::onStateChanged);
    connect(m_client, &QModbusClient::errorOccurred, this, &MbMaster::onErrorOccurred);

    const bool ok = m_client->connectDevice();
    emit connStateChanged(int(m_client->state()), ok ? QString() : m_client->errorString());
    return ok;
}

void MbMaster::closePort()
{
    m_pollTimer->stop();
    m_busy = false;

    if (m_client) {
        m_client->disconnectDevice();
        m_client->deleteLater();
        m_client = nullptr;
    }
}

bool MbMaster::isOpen() const
{
    return m_client && m_client->state() == QModbusDevice::ConnectedState;
}

bool MbMaster::isConnecting() const
{
    return m_client && m_client->state() == QModbusDevice::ConnectingState;
}

void MbMaster::onStateChanged(QModbusDevice::State state)
{
    if (state == QModbusDevice::ConnectedState) {
        if (!m_pollTimer->isActive())
            m_pollTimer->start();
    } else {
        m_pollTimer->stop();
        m_busy = false;
    }
    emit connStateChanged(int(state), m_client ? m_client->errorString() : QString());
}

void MbMaster::onErrorOccurred(QModbusDevice::Error error)
{
    Q_UNUSED(error)
    emit connStateChanged(int(m_client ? m_client->state() : QModbusDevice::UnconnectedState),
                          m_client ? m_client->errorString() : QString());
}

/* 150ms 轮询: 依次向 1~8 号发 0x03 读保持寄存器(起始0, 数量6) */
void MbMaster::onPollTick()
{
    if (!m_client || m_busy || m_client->state() != QModbusDevice::ConnectedState)
        return;

    const int server = m_nextAddr;
    m_nextAddr = (m_nextAddr >= 8) ? 1 : m_nextAddr + 1;

    QModbusDataUnit read(QModbusDataUnit::HoldingRegisters, 0, 6);
    QModbusReply *reply = m_client->sendReadRequest(read, server);
    if (!reply)
        return;

    m_busy = true;
    connect(reply, &QModbusReply::finished, this, [this, reply]() {
        m_busy = false;
        if (reply->error() == QModbusDevice::NoError) {
            const QModbusDataUnit unit = reply->result();
            const quint16 level10 = unit.value(0);          /* reg0 液位×10 */
            const quint16 mask    = unit.value(1);          /* reg1 状态字 */
            const float pitch = float(qint16(unit.value(2))) / 100.0f;  /* reg2 倾角X */
            const float roll  = float(qint16(unit.value(3))) / 100.0f;  /* reg3 倾角Y */
            const float yaw   = float(unit.value(4)) / 10.0f;           /* reg4 航向 */
            emit slaveData(reply->serverAddress(), level10 / 10.0f,
                           pitch, roll, yaw, int(mask));
        }
        reply->deleteLater();
    });
}

/* 0x05 写线圈: coil0 手动喷淋, coil1 报警复位 */
void MbMaster::writeCoil(int slave, int coil, bool on)
{
    if (!isOpen())
        return;

    QModbusDataUnit unit(QModbusDataUnit::Coils, coil,
                         QList<quint16>{on ? quint16(1) : quint16(0)});
    QModbusReply *reply = m_client->sendWriteRequest(unit, slave);
    if (reply)
        connect(reply, &QModbusReply::finished, reply, &QModbusReply::deleteLater);
}

/* 0x06 写单寄存器: reg100 预警阈值, reg101 报警阈值 */
void MbMaster::writeRegister(int slave, int reg, uint16_t value)
{
    if (!isOpen())
        return;

    QModbusDataUnit unit(QModbusDataUnit::HoldingRegisters, reg, QList<quint16>{value});
    QModbusReply *reply = m_client->sendWriteRequest(unit, slave);
    if (reply)
        connect(reply, &QModbusReply::finished, reply, &QModbusReply::deleteLater);
}
