#include "dbmanager.h"

#include <QSqlQuery>
#include <QSqlError>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>

DbManager::DbManager(const QString &dbPath)
    : m_path(dbPath)
{
}

DbManager::~DbManager()
{
    close();
}

bool DbManager::open(QString *errMsg)
{
    if (QSqlDatabase::contains("monitor_conn"))
        m_db = QSqlDatabase::database("monitor_conn");
    else
        m_db = QSqlDatabase::addDatabase("QSQLITE", "monitor_conn");

    if (!m_db.isValid()) {
        if (errMsg) *errMsg = "缺少 QSQLITE 驱动(交叉编译请确认 sqldrivers 插件)";
        return false;
    }

    QDir().mkpath(QFileInfo(m_path).absolutePath());
    m_db.setDatabaseName(m_path);

    if (!m_db.open()) {
        if (errMsg) *errMsg = m_db.lastError().text();
        return false;
    }

    /* WAL: 读写不互锁, 掉电更安全 */
    QSqlQuery q(m_db);
    q.exec("PRAGMA journal_mode=WAL;");
    q.exec("PRAGMA synchronous=NORMAL;");

    return createTables();
}

void DbManager::close()
{
    if (m_db.isOpen())
        m_db.close();
    if (QSqlDatabase::contains("monitor_conn")) {
        m_db = QSqlDatabase();
        QSqlDatabase::removeDatabase("monitor_conn");
    }
}

bool DbManager::isOpen() const
{
    return m_db.isOpen();
}

QString DbManager::dbPath() const
{
    return m_path;
}

bool DbManager::createTables()
{
    QSqlQuery q(m_db);

    /* 液位 + 姿态采样历史 */
    const bool t1 = q.exec(
        "CREATE TABLE IF NOT EXISTS sensor_history ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  ts TEXT NOT NULL,"
        "  addr INTEGER NOT NULL,"
        "  level REAL NOT NULL,"
        "  pitch REAL NOT NULL,"
        "  roll REAL NOT NULL,"
        "  yaw REAL NOT NULL,"
        "  warn INTEGER NOT NULL,"
        "  alm INTEGER NOT NULL,"
        "  spray INTEGER NOT NULL,"
        "  alarm INTEGER NOT NULL,"
        "  man INTEGER NOT NULL"
        ");");

    /* 报警事件日志 */
    const bool t2 = q.exec(
        "CREATE TABLE IF NOT EXISTS alarm_log ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  ts TEXT NOT NULL,"
        "  level TEXT NOT NULL,"
        "  msg TEXT NOT NULL"
        ");");

    return t1 && t2;
}

bool DbManager::insertSample(int addr, float level, float pitch, float roll, float yaw,
                             int warn, int alm, int spray, int alarm, int man)
{
    if (!m_db.isOpen()) return false;

    QSqlQuery q(m_db);
    q.prepare(
        "INSERT INTO sensor_history(ts, addr, level, pitch, roll, yaw,"
        " warn, alm, spray, alarm, man)"
        " VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);");
    q.addBindValue(QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss.zzz"));
    q.addBindValue(addr);
    /* 按传感器精度取整: 液位0.1mm, 倾角0.01°, 航向0.1°, 避免 float 转 double 的尾数噪声 */
    q.addBindValue(double(qRound(level * 10.0)) / 10.0);
    q.addBindValue(double(qRound(pitch * 100.0)) / 100.0);
    q.addBindValue(double(qRound(roll * 100.0)) / 100.0);
    q.addBindValue(double(qRound(yaw * 10.0)) / 10.0);
    q.addBindValue(warn);
    q.addBindValue(alm);
    q.addBindValue(spray);
    q.addBindValue(alarm);
    q.addBindValue(man);
    return q.exec();
}

bool DbManager::insertAlarm(const QString &level, const QString &msg)
{
    if (!m_db.isOpen()) return false;

    QSqlQuery q(m_db);
    q.prepare("INSERT INTO alarm_log(ts, level, msg) VALUES(?, ?, ?);");
    q.addBindValue(QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss"));
    q.addBindValue(level);
    q.addBindValue(msg);
    return q.exec();
}
