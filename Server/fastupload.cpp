#include "fastupload.h"
#include "uploadcheckpoint.h"
#include <QLockFile>
#include <QDateTime>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <unistd.h>
#endif

namespace {
QMutex publicationMutex;
QJsonObject error(const QString& message) {
    return {{"status", "error"}, {"message", message}};
}
QString digest(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd()) {
        QByteArray bytes = file.read(1024 * 1024);
        if (bytes.isEmpty() && file.error() != QFile::NoError) return {};
        hash.addData(bytes);
    }
    return QString::fromLatin1(hash.result().toHex());
}
QString objectPath(const FastUploadSession& task) {
    QString userKey = QString::fromLatin1(QCryptographicHash::hash(
        task.owner.toUtf8(), QCryptographicHash::Sha256).toHex());
    return QDir(task.root + ".transfer-store").absoluteFilePath(
        userKey + "/objects/" + task.hash);
}
bool verifiedObject(const QString& path, qint64 size, const QString& hash) {
    QFile marker(path + ".json");
    if (!marker.open(QIODevice::ReadOnly)) return false;
    QJsonObject record = QJsonDocument::fromJson(marker.readAll()).object();
    return record["sha256"].toString() == hash &&
        record["size"].toString() == QString::number(size) &&
        QFileInfo(path).isFile() && QFileInfo(path).size() == size && digest(path) == hash;
}
bool hardLink(const QString& source, const QString& destination) {
#ifdef Q_OS_WIN
    return CreateHardLinkW(reinterpret_cast<LPCWSTR>(destination.utf16()),
                           reinterpret_cast<LPCWSTR>(source.utf16()), nullptr) != 0;
#else
    return ::link(QFile::encodeName(source).constData(),
                  QFile::encodeName(destination).constData()) == 0;
#endif
}
bool saveMarker(const QString& path, const FastUploadSession& task) {
    QSaveFile file(path + ".json");
    if (!file.open(QIODevice::WriteOnly)) return false;
    QByteArray bytes = QJsonDocument(QJsonObject{{"version", 1}, {"sha256", task.hash},
        {"size", QString::number(task.size)}, {"owner", task.owner}}).toJson();
    return file.write(bytes) == bytes.size() && file.commit();
}
QJsonObject publishLink(const QString& object, FastUploadSession& task, bool instant) {
    if (!FastUpload::allowedPath(task.root, task.owner, QFileInfo(task.target).absolutePath(), true))
        return error(QStringLiteral("目标目录已改变或不属于当前用户"));
    if (QFileInfo::exists(task.target)) {
        if (QFileInfo(task.target).isSymLink() || !QFileInfo(task.target).isFile() ||
            QFileInfo(task.target).size() != task.size || digest(task.target) != task.hash)
            return error(QStringLiteral("同名文件内容不同，拒绝覆盖"));
    } else if (!hardLink(object, task.target)) {
        return error(QStringLiteral("无法建立文件硬链接；请确认目录权限及同卷 NTFS/硬链接支持"));
    }
    task.completed = true;
    UploadCheckpoint::remove(task); // 发布已成功，清理失败不撤销用户文件；下次Prepare可再清理。
    task.temporary.clear();
    return {{"status", "complete"}, {"instant", instant}, {"sha256", task.hash},
            {"size", QString::number(task.size)}, {"id", task.id}};
}
}

FastUploadSession::~FastUploadSession() {
    // 保留已确认任务；QLockFile随最后一个句柄释放，后续Prepare重新取得写入权。
}

bool FastUpload::allowedPath(const QString& root, const QString& owner,
                             const QString& path, bool directory) {
    if (owner.isEmpty() || owner == "." || owner == ".." || owner.contains('/') || owner.contains('\\')) return false;
    const QString rootCanonical = QFileInfo(root).canonicalFilePath();
    const QString userPath = QDir(root).absoluteFilePath(owner);
    if (rootCanonical.isEmpty() || QFileInfo(userPath).isSymLink()) return false;
    const QString userCanonical = QFileInfo(userPath).canonicalFilePath();
    if (userCanonical.isEmpty() || !userCanonical.startsWith(rootCanonical + '/')) return false;
    QFileInfo info(path);
    QString canonical = info.canonicalFilePath();
    if (info.isSymLink() || canonical.isEmpty()) return false;
    if (directory && !info.isDir()) return false;
    return canonical == userCanonical || canonical.startsWith(userCanonical + '/');
}


QJsonObject FastUpload::prepare(const QString& root, const QString& owner,
                                const QJsonObject& request,
                                std::shared_ptr<FastUploadSession>& session) {
    if (session && !session->completed) return error(QStringLiteral("当前连接已有上传任务，请先暂停或取消"));
    QString name = request["name"].toString();
    QString hash = request["sha256"].toString();
    QString relative = request["directory"].toString();
    if (QDir::isAbsolutePath(relative) || relative.contains('\\')) return error(QStringLiteral("上传目录必须是用户目录内的相对路径"));
    QString directory = QDir(QDir(root).absoluteFilePath(owner)).absoluteFilePath(relative);
    bool sizeOk = false;
    qint64 size = request["size"].toString().toLongLong(&sizeOk);
    if (request["version"].toInt() != 2 || !sizeOk || size < 0 || size > (qint64(1) << 40) ||
        !QRegularExpression("^[0-9a-f]{64}$").match(hash).hasMatch() || name.isEmpty() ||
        name.toUtf8().size() > 31 || name.endsWith('.') || name.endsWith(' ') ||
        name == "." || name == ".." || name.contains(QRegularExpression("[\\\\/:*?\"<>|\\x00-\\x1f]")))
        return error(QStringLiteral("无效参数或旧上传协议；两端需同时升级到version=2，文件名最多31字节UTF-8"));
    if (!allowedPath(root, owner, directory, true)) return error(QStringLiteral("请先登录且只能上传到自己的目录"));
    cleanupExpired(root, owner);
    auto task = std::make_shared<FastUploadSession>();
    task->owner = owner;
    task->root = QDir(root).absolutePath();
    task->target = QDir(QFileInfo(directory).canonicalFilePath()).absoluteFilePath(name);
    task->hash = hash;
    task->size = size;
    task->id = UploadCheckpoint::taskId(*task);
    {
        QMutexLocker lock(&publicationMutex);
        if (QFileInfo::exists(task->target) &&
            (QFileInfo(task->target).isSymLink() || !QFileInfo(task->target).isFile() ||
             QFileInfo(task->target).size() != size || digest(task->target) != hash))
            return error(QStringLiteral("同名文件内容不同，拒绝覆盖"));
        const QString object = objectPath(*task);
        if (QFileInfo(object).isFile() && !QFileInfo::exists(object + ".json") &&
            QFileInfo(object).size() == size && digest(object) == hash) {
            if (!saveMarker(object, *task)) return error(QStringLiteral("恢复内容元数据失败"));
        }
        if (verifiedObject(object, size, hash)) {
            // 已完成内容优先于未完成任务：暂停期间其他任务可能已上传同样内容。
            QJsonObject response = publishLink(object, *task, true);
            if (task->completed) {
                cancel(root, owner, task->id, {}); // 能取得锁时清理该目标遗留的检查点。
                session = task;
            }
            return response;
        }
    }
    QString reason = UploadCheckpoint::open(*task);
    if (!reason.isEmpty()) return error(reason);
    session = task;
    return {{"status", "upload"}, {"id", task->id}, {"offset", QString::number(task->received)},
            {"resumed", task->received > 0}, {"chunkSize", 262144}};
}

QJsonObject FastUpload::chunk(const std::shared_ptr<FastUploadSession>& task,
                              const QString& id, qint64 offset, const QByteArray& bytes) {
    if (!task || task->completed || task->cancelled || task->id != id || !task->lease || !task->lease->isLocked())
        return error(QStringLiteral("上传任务无效或没有写入权"));
    if (offset < 0 || bytes.isEmpty() || bytes.size() > 262144 || offset > task->size || bytes.size() > task->size - offset)
        return error(QStringLiteral("分片长度或偏移无效"));
    QFile file(task->temporary);
    if (!file.open(QIODevice::ReadWrite)) return error(QStringLiteral("无法打开临时文件"));
    // ACK丢失后重发：只接受完整落在已确认前缀内、且内容完全相同的重复片。
    if (offset < task->received) {
        if (bytes.size() > task->received - offset || !file.seek(offset) || file.read(bytes.size()) != bytes)
            return error(QStringLiteral("重复片内容不一致或跨越确认边界"));
        return {{"status", "ack"}, {"id", id}, {"offset", QString::number(task->received)}};
    }
    if (offset != task->received) return error(QStringLiteral("偏移不连续，请重新Prepare同步进度"));
    if (file.size() < task->received || !file.resize(task->received) || !file.seek(offset) ||
        file.write(bytes) != bytes.size() || !file.flush()) return error(QStringLiteral("写入临时文件失败"));
    const qint64 previous = task->received;
    task->received += bytes.size();
    // 先写数据，再原子推进检查点；失败不ACK，恢复时截掉未确认尾部。
    if (!UploadCheckpoint::save(*task)) {
        task->received = previous;
        return error(QStringLiteral("保存检查点失败；本片未确认，请重新连接后恢复"));
    }
    return {{"status", "ack"}, {"id", id}, {"offset", QString::number(task->received)}};
}

QJsonObject FastUpload::finish(const std::shared_ptr<FastUploadSession>& task, const QString& id) {
    if (!task || task->id != id || task->cancelled) return error(QStringLiteral("上传任务无效"));
    if (task->completed) return {{"status", "complete"}, {"instant", false}, {"id", id}};
    if (!task->lease || !task->lease->isLocked() || task->received != task->size || QFileInfo(task->temporary).size() != task->size)
        return error(QStringLiteral("文件尚未传输完整或无写入权"));
    if (digest(task->temporary) != task->hash) return error(QStringLiteral("SHA-256校验失败，请取消损坏任务后重新上传"));
    QMutexLocker lock(&publicationMutex);
    const QString object = objectPath(*task);
    if (!QDir().mkpath(QFileInfo(object).absolutePath())) return error(QStringLiteral("无法创建内容目录"));
    if (QFileInfo(object).isFile() && !QFileInfo::exists(object + ".json") &&
        QFileInfo(object).size() == task->size && digest(object) == task->hash) {
        if (!saveMarker(object, *task)) return error(QStringLiteral("恢复内容元数据失败"));
    }
    if (QFileInfo::exists(object) && !verifiedObject(object, task->size, task->hash))
        return error(QStringLiteral("内容存储存在损坏对象，请管理员检查"));
    if (!QFileInfo::exists(object)) {
        if (!QFile::rename(task->temporary, object)) return error(QStringLiteral("内容发布失败"));
        // 保留temporary路径在检查点中；进程中断后Prepare会优先检查完整对象。
        if (!saveMarker(object, *task)) return error(QStringLiteral("内容已保存但标记提交失败，请重新Prepare恢复"));
    }
    return publishLink(object, *task, false);
}

QJsonObject FastUpload::cancel(const QString& root, const QString& owner, const QString& id,
                              const std::shared_ptr<FastUploadSession>& session) {
    if (owner.isEmpty() || !QRegularExpression("^[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}$").match(id).hasMatch())
        return error(QStringLiteral("取消任务参数无效"));
    FastUploadSession stale;
    stale.owner = owner; stale.root = QDir(root).absolutePath(); stale.id = id;
    QString dir = UploadCheckpoint::directory(stale.root, owner);
    stale.checkpoint = QDir(dir).filePath(id + ".json");
    stale.temporary = QDir(dir).filePath(id + ".part");
    if (session && session->id == id && session->owner == owner && session->lease && session->lease->isLocked()) {
        session->cancelled = true;
    } else if (QFileInfo::exists(stale.checkpoint) || QFileInfo::exists(stale.temporary)) {
        stale.lease = std::make_shared<QLockFile>(QDir(dir).filePath(id + ".lock"));
        stale.lease->setStaleLockTime(0);
        if (!stale.lease->tryLock(0)) return error(QStringLiteral("任务正在其他连接执行，不能取消"));
    } else return {{"status", "cancelled"}, {"id", id}}; // 重复取消幂等。
    if (!UploadCheckpoint::remove(stale)) return error(QStringLiteral("清理任务文件失败，请重试取消"));
    return {{"status", "cancelled"}, {"id", id}};
}

void FastUpload::cleanupExpired(const QString& root, const QString& owner) {
    QDir dir(UploadCheckpoint::directory(QDir(root).absolutePath(), owner));
    const auto records = dir.entryInfoList({"*.json"}, QDir::Files | QDir::NoSymLinks);
    int inspected = 0;
    for (const QFileInfo& info : records) {
        if (++inspected > 1000) break; // 避免一次Prepare无界扫描。
        if (info.lastModified().secsTo(QDateTime::currentDateTime()) > 7 * 24 * 3600)
            cancel(root, owner, info.completeBaseName(), {}); // 活动任务持锁，取消会失败并保留。
    }
}
