#ifndef MBMASTER_H
#define MBMASTER_H

#include <QObject>
#include <QTimer>
#include <QModbusDevice>

class QModbusClient;

/*
 * Modbus 主机(串口 RTU / Modbus TCP 双链路, 共用同一套寄存器模型)
 * 轮询 1~8 号从机 0x03 保持寄存器:
 *   reg0 液位×10  reg1 状态位  reg2 倾角X×100  reg3 倾角Y×100  reg4 航向×10
 * 0x05 写线圈; 0x06 写单寄存器
 */
class MbMaster : public QObject
{
    Q_OBJECT
public:
    explicit MbMaster(QObject *parent = nullptr);
    ~MbMaster() override;

    bool openSerial(const QString &name, int baud);
    bool openTcp(const QString &host, quint16 port);
    void closePort();
    bool isOpen() const;       /* 链路已连接 */
    bool isConnecting() const; /* 正在建链 */

    void writeCoil(int slave, int coil, bool on);
    void writeRegister(int slave, int reg, uint16_t value);

signals:
    /* addr, 液位mm, 倾角X°, 倾角Y°, 航向°, 状态位 bit0 WARN bit1 ALM bit2 SPRAY bit3 SOUNDER bit4 MAN */
    void slaveData(int addr, float level, float pitch, float roll, float yaw,
                   int statusMask);
    void connStateChanged(int state, const QString &err);

private slots:
    void onPollTick();
    void onStateChanged(QModbusDevice::State state);
    void onErrorOccurred(QModbusDevice::Error error);

private:
    bool startClient();

    QModbusClient *m_client;
    QTimer       *m_pollTimer;
    int           m_nextAddr;
    bool          m_busy;
};

#endif // MBMASTER_H
