#include "uploadcheckpoint.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QSaveFile>
#include <QUuid>

namespace UploadCheckpoint {
QString directory(const QString& root, const QString& owner) {
    QString key = QString::fromLatin1(QCryptographicHash::hash(owner.toUtf8(), QCryptographicHash::Sha256).toHex());
    return QDir(root + ".transfer-store").absoluteFilePath(key + "/tasks");
}
QString taskId(const FastUploadSession& task) {
    // 稳定任务身份与随机 requestId 分离；同账号、内容、大小、目标重试找回同一任务。
    QByteArray identity = QJsonDocument(QJsonObject{{"owner", task.owner}, {"target", task.target},
        {"hash", task.hash}, {"size", QString::number(task.size)}}).toJson(QJsonDocument::Compact);
    QByteArray raw = QCryptographicHash::hash(identity, QCryptographicHash::Sha256).left(16);
    return QUuid::fromRfc4122(raw).toString(QUuid::WithoutBraces);
}
QJsonObject read(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 65536) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}
bool save(const FastUploadSession& task) {
    QJsonObject record{{"version", 2}, {"id", task.id}, {"owner", task.owner},
        {"target", task.target}, {"sha256", task.hash}, {"size", QString::number(task.size)},
        {"offset", QString::number(task.received)}, {"updated", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}};
    QSaveFile file(task.checkpoint);
    QByteArray bytes = QJsonDocument(record).toJson(QJsonDocument::Compact);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}
QString open(FastUploadSession& task) {
    const QString dir = directory(task.root, task.owner);
    if (!QDir().mkpath(dir)) return QStringLiteral("无法创建任务目录");
    task.id = taskId(task);
    task.checkpoint = QDir(dir).filePath(task.id + ".json");
    task.temporary = QDir(dir).filePath(task.id + ".part");
    task.lease = std::make_shared<QLockFile>(QDir(dir).filePath(task.id + ".lock"));
    task.lease->setStaleLockTime(0); // 上传可很久：不按锁年龄抢占，只恢复已终止进程的锁。
    if (!task.lease->tryLock(0)) return QStringLiteral("同一任务正由另一连接处理，请稍后重试");
    if (QFileInfo::exists(task.checkpoint)) {
        QJsonObject record = read(task.checkpoint);
        bool offsetOk = false;
        qint64 offset = record["offset"].toString().toLongLong(&offsetOk);
        if (record["version"].toInt() != 2 || record["id"] != task.id || record["owner"] != task.owner ||
            record["target"] != task.target || record["sha256"] != task.hash ||
            record["size"].toString() != QString::number(task.size) || !offsetOk || offset < 0 || offset > task.size)
            return QStringLiteral("任务检查点损坏或身份不匹配，请取消该任务后重试");
        QFile file(task.temporary);
        if (!file.open(QIODevice::ReadWrite) || file.size() < offset)
            return QStringLiteral("临时文件小于已确认偏移，不能保证恢复，请取消任务重传");
        // 文件已写、检查点未提交时产生的尾部没有ACK；恢复时以检查点为准截断。
        if (!file.resize(offset) || !file.flush()) return QStringLiteral("截断未确认数据失败");
        task.received = offset;
    } else {
        // 仅可能是创建part后、初始检查点提交前退出；没有已确认字节，可从0重新开始。
        QFile file(task.temporary);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || !file.flush() || !save(task))
            return QStringLiteral("创建上传检查点失败");
    }
    return {};
}
bool remove(FastUploadSession& task) {
    bool ok = true;
    if (!task.checkpoint.isEmpty() && QFileInfo::exists(task.checkpoint)) ok = QFile::remove(task.checkpoint);
    if (!task.temporary.isEmpty() && QFileInfo::exists(task.temporary)) ok = QFile::remove(task.temporary) && ok;
    return ok;
}
}
