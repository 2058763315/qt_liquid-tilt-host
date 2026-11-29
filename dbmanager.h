#ifndef DBMANAGER_H
#define DBMANAGER_H

#include <QString>
#include <QtSql/QSqlDatabase>

/*
 * SQLite 本地持久化管理:
 *  - sensor_history : 液位 + 姿态(X/Y/航向) 采样, 变化点立即写, 平时每 5s 写一条
 *  - alarm_log      : 报警/预警/复位等事件日志(与界面表格同步)
 * 数据库文件落在可写目录, 断电不丢; 驱动缺失时 open() 失败, 界面照常运行。
 */
class DbManager
{
public:
    explicit DbManager(const QString &dbPath);
    ~DbManager();

    bool open(QString *errMsg = nullptr);
    void close();
    bool isOpen() const;
    QString dbPath() const;

    /* 记录一条液位+姿态采样(含5个状态标志位) */
    bool insertSample(int addr, float level, float pitch, float roll, float yaw,
                      int warn, int alm, int spray, int alarm, int man);

    /* 记录一条报警/事件日志 */
    bool insertAlarm(const QString &level, const QString &msg);

private:
    bool createTables();

    QSqlDatabase m_db;
    QString      m_path;
};

#endif // DBMANAGER_H
