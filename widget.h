#ifndef WIDGET_H
#define WIDGET_H

#include <QWidget>
#include <QList>

class QLineSeries;
class QChart;
class QValueAxis;
class DbManager;
class MbMaster;

QT_BEGIN_NAMESPACE
namespace Ui { class Widget; }
QT_END_NAMESPACE

class Widget : public QWidget
{
    Q_OBJECT

public:
    explicit Widget(QWidget *parent = nullptr);
    ~Widget() override;

private slots:
    void on_pushButton_connect_clicked();
    void on_pushButton_spray_clicked();
    void on_pushButton_reset_clicked();
    void on_pushButton_setThresh_clicked();
    void on_pushButton_export_clicked();
    void on_comboBox_mode_currentIndexChanged(int index);
    void onConnStateChanged(int state, const QString &err);

private:
    Ui::Widget *ui;

    DbManager *m_db;
    MbMaster  *m_mb;

    /* 液位实时曲线: 1~8 号从机各一条 */
    QList<QLineSeries*> m_levelSeries;
    QChart      *m_levelChart;
    QValueAxis  *m_levelAxisX;
    QValueAxis  *m_levelAxisY;
    int          m_sampleCount;

    /* 每个从机上一次状态位/入库时间, 用于变化点入库与日志去抖 */
    int          m_lastMask[8];
    bool         m_hasMask[8];
    qint64       m_lastStoreMs[8];

    void scanPorts();
    void applyConnMode(int mode);
    void setConnStatus(const QString &text, const QString &color);
    void onSlaveData(int addr, float level, float pitch, float roll, float yaw,
                     int statusMask);
    void initSlaveTable();
    void updateSlaveRow(int addr, float level, float pitch, float roll, float yaw,
                        int statusMask);
    void appendLog(const QString &level, const QString &msg);
};

#endif // WIDGET_H
