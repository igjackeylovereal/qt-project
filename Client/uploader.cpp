#include "uploader.h"
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDataStream>
#include <QUuid>
#include <QtConcurrent>
#include <QDir>
#include <QSaveFile>
#include <QStandardPaths>

Uploader::Uploader(QObject* parent) : QObject(parent) {
    timeout_.setSingleShot(true);
    connect(&timeout_, &QTimer::timeout, this, [this] {
        Fail(QStringLiteral("响应超时，已保留任务；请重新连接登录后恢复"));
        emit ResetConnection();
    });
}
void Uploader::SetContext(const QString& identity, const QString& cacheDirectory) {
    if (active_) return;
    QString cache = cacheDirectory.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/uploads"
        : cacheDirectory;
    QDir().mkpath(cache);
    journal_ = QDir(cache).filePath(QString::fromLatin1(
        QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex()) + ".json");
    path_.clear(); task_id_.clear();
}
QJsonObject Uploader::Pending() const {
    QFile file(journal_);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 65536) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}
bool Uploader::HasPending() const { return !journal_.isEmpty() && QFileInfo::exists(journal_); }
bool Uploader::AcquirePending() {
    if (journal_.isEmpty()) return true;
    journal_lease_.reset(new QLockFile(journal_ + ".lock"));
    journal_lease_->setStaleLockTime(0); // 不按年龄抢占活跃上传；退出进程的锁可恢复。
    return journal_lease_->tryLock(0);
}
bool Uploader::SavePending() {
    if (journal_.isEmpty()) return true; // 测试/嵌入调用可不启用客户端日志。
    QSaveFile file(journal_);
    QByteArray body = QJsonDocument(QJsonObject{{"version", 2}, {"path", path_},
        {"directory", directory_}, {"sha256", hash_}, {"size", QString::number(size_)},
        {"id", task_id_}}).toJson(QJsonDocument::Compact);
    return file.open(QIODevice::WriteOnly) && file.write(body) == body.size() && file.commit();
}
void Uploader::ForgetPending() { if (!journal_.isEmpty()) QFile::remove(journal_); }
void Uploader::Resume() {
    if (active_) return;
    QJsonObject record = Pending();
    if (HasPending() && record["version"].toInt() != 2) { Fail(QStringLiteral("本地任务记录损坏，请取消后重新选择文件")); return; }
    QString path = HasPending() ? record["path"].toString() : path_;
    QString directory = HasPending() ? record["directory"].toString() : directory_;
    if (path.isEmpty()) { Fail(QStringLiteral("没有待恢复任务")); return; }
    Start(path, directory);
}
void Uploader::Start(const QString& path, const QString& directory) {
    if (active_) return;
    if (!AcquirePending()) { Fail(QStringLiteral("另一客户端正在操作本账号上传记录")); return; }
    const QJsonObject old = Pending(); // const读取不能插入空字段，否则新任务会被误判为已有记录。
    if (HasPending() && (old["version"].toInt() != 2 ||
        old["path"].toString() != QFileInfo(path).absoluteFilePath() || old["directory"].toString() != directory)) {
        Fail(QStringLiteral("当前账号还有未完成任务，请先恢复或取消")); return;
    }
    path_ = QFileInfo(path).absoluteFilePath(); directory_ = directory;
    task_id_ = old["id"].toString(); control_.clear();
    request_id_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QFileInfo info(path_);
    if (!info.isFile()) { Fail(QStringLiteral("源文件不存在，请恢复原路径或取消任务")); return; }
    size_ = info.size(); modified_ = info.lastModified();
    confirmed_ = sent_end_ = 0; active_ = true; phase_ = "hash";
    emit Status(QStringLiteral("正在计算 SHA-256：%1").arg(info.fileName()), 0, size_);
    const qint64 expectedSize = size_;
    const QDateTime expectedModified = modified_;
    const QString generation = request_id_;
    const QString source = path_;
    auto* watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, generation, old] {
        const QString hash = watcher->result(); watcher->deleteLater();
        if (!active_ || generation != request_id_) return;
        if (hash.isEmpty()) { Fail(QStringLiteral("文件读取失败或计算摘要时文件发生变化")); return; }
        if (!old.isEmpty() && (old["sha256"].toString() != hash || old["size"].toString() != QString::number(size_))) {
            Fail(QStringLiteral("源文件内容已变化，不能续传；请先取消旧任务")); return;
        }
        hash_ = hash;
        if (!SavePending()) { Fail(QStringLiteral("保存本地任务失败，未发送上传请求")); return; }
        if (ControlBoundary()) return;
        phase_ = "prepare";
        QJsonObject request{{"version", 2}, {"requestId", request_id_},
            {"name", QFileInfo(path_).fileName()}, {"directory", directory_},
            {"sha256", hash_}, {"size", QString::number(size_)}};
        emit Status(QStringLiteral("正在查询秒传与续传进度…"), 0, size_);
        Send(kFastUploadPrepare, QJsonDocument(request).toJson(QJsonDocument::Compact));
    });
    watcher->setFuture(QtConcurrent::run([source, expectedSize, expectedModified] {
        QFile file(source);
        if (!file.open(QIODevice::ReadOnly)) return QString();
        QCryptographicHash hash(QCryptographicHash::Sha256);
        while (!file.atEnd()) {
            QByteArray bytes = file.read(1024 * 1024);
            if (bytes.isEmpty() && file.error() != QFile::NoError) return QString();
            hash.addData(bytes);
        }
        QFileInfo after(source);
        if (after.size() != expectedSize || after.lastModified() != expectedModified) return QString();
        return QString::fromLatin1(hash.result().toHex());
    }));
}
void Uploader::Pause() {
    if (!active_ || phase_ == "finish" || phase_ == "pause" || phase_ == "cancel") return;
    control_ = "pause"; // 等已发请求的响应/后台读取结果到达后停在边界。
    emit Status(phase_ == "hash" ? QStringLiteral("正在计算摘要，完成后暂停") : QStringLiteral("等待当前请求结束后暂停"), confirmed_, size_);
}
void Uploader::Cancel() {
    if (active_) {
        if (phase_ != "finish" && phase_ != "cancel") control_ = "cancel";
        return;
    }
    if (!AcquirePending()) { Fail(QStringLiteral("另一客户端正在操作本账号上传记录")); return; }
    const QJsonObject record = Pending();
    if (HasPending()) {
        path_ = record["path"].toString(); directory_ = record["directory"].toString();
        task_id_ = record["id"].toString();
    }
    active_ = true; control_ = "cancel";
    ControlBoundary();
}
bool Uploader::ControlBoundary() {
    if (control_.isEmpty()) return false;
    const bool cancel = control_ == "cancel";
    control_.clear();
    if (task_id_.isEmpty()) {
        active_ = false;
        if (cancel) { ForgetPending(); path_.clear(); }
        journal_lease_.reset();
        emit Status(cancel ? QStringLiteral("已取消本地任务 · 未取得任务ID的服务端记录按过期策略清理") : QStringLiteral("已暂停 · 可继续上传"), confirmed_, size_);
        return true;
    }
    phase_ = cancel ? "cancel" : "pause";
    Send(cancel ? kFastUploadCancel : kFastUploadRelease, {});
    return true;
}
void Uploader::Send(uint type, const QByteArray& body) {
    Pdu* pdu = MakePdu(body.size());
    pdu->type = type;
    if (task_id_.size() == 36) memcpy(pdu->data, task_id_.toLatin1().constData(), 36);
    if (!body.isEmpty()) memcpy(pdu->msg, body.constData(), body.size());
    timeout_.start(120000);
    emit UploadPdu(pdu);
}
void Uploader::HandleResponse(Pdu* pdu) {
    if (!active_) return;
    QJsonObject response = QJsonDocument::fromJson(QByteArray(pdu->msg, pdu->msg_len)).object();
    if (pdu->type == kFastUploadPrepareReply && response["requestId"].toString() != request_id_) return;
    if (pdu->type != kFastUploadPrepareReply && response["id"].toString() != task_id_) return;
    timeout_.stop();
    const QString status = response["status"].toString();
    if (status == "error") { Fail(response["message"].toString()); return; }
    if (phase_ == "pause" && status == "paused" && pdu->type == kFastUploadReleaseReply) {
        if (control_ == "cancel") { ControlBoundary(); return; }
        active_ = false;
        journal_lease_.reset();
        emit Status(QStringLiteral("已暂停 · 恢复时重新查询服务端进度"), confirmed_, size_);
        return;
    }
    if (phase_ == "cancel" && status == "cancelled" && pdu->type == kFastUploadCancelReply) {
        active_ = false; ForgetPending(); path_.clear(); task_id_.clear();
        journal_lease_.reset();
        emit Status(QStringLiteral("已取消 · 未完成任务已清理"), confirmed_, size_); return;
    }
    if (phase_ == "prepare" && pdu->type == kFastUploadPrepareReply && status == "upload") {
        task_id_ = response["id"].toString();
        bool ok = false;
        confirmed_ = response["offset"].toString().toLongLong(&ok);
        if (task_id_.size() != 36 || !ok || confirmed_ < 0 || confirmed_ > size_) {
            Fail(QStringLiteral("服务器任务ID或偏移无效")); return;
        }
        if (!SavePending()) { Fail(QStringLiteral("无法保存任务ID，请重新连接后重试")); emit ResetConnection(); return; }
        sent_end_ = confirmed_;
        emit Status(confirmed_ > 0 ? QStringLiteral("已恢复服务端确认进度，继续上传") : QStringLiteral("开始上传"), confirmed_, size_);
        if (ControlBoundary()) return;
        NextChunk(); return;
    }
    if (phase_ == "chunk" && pdu->type == kFastUploadChunkReply && status == "ack") {
        bool ok = false;
        qint64 offset = response["offset"].toString().toLongLong(&ok);
        if (!ok || offset != sent_end_ || offset > size_) { Fail(QStringLiteral("服务器确认偏移无效")); return; }
        confirmed_ = offset;
        emit Status(QStringLiteral("正在上传：%1").arg(QFileInfo(path_).fileName()), confirmed_, size_);
        if (ControlBoundary()) return;
        NextChunk(); return;
    }
    if (((phase_ == "prepare" && pdu->type == kFastUploadPrepareReply) ||
         (phase_ == "finish" && pdu->type == kFastUploadFinishReply)) && status == "complete") {
        active_ = false; confirmed_ = size_; ForgetPending(); path_.clear(); task_id_.clear();
        journal_lease_.reset();
        const bool instant = response["instant"].toBool();
        emit Status(instant ? QStringLiteral("秒传完成 · 未发送文件主体") : QStringLiteral("上传完成 · SHA-256校验通过"), size_, size_);
        emit Completed(instant); return;
    }
    Fail(QStringLiteral("上传响应与当前状态不匹配"));
}
void Uploader::NextChunk() {
    if (confirmed_ == size_) {
        phase_ = "finish";
        emit Status(QStringLiteral("服务器正在校验并发布文件…"), size_, size_);
        Send(kFastUploadFinish, {}); return;
    }
    phase_ = "read";
    const QString path = path_;
    const qint64 offset = confirmed_, size = size_;
    const QDateTime modified = modified_;
    const QString generation = request_id_;
    auto* watcher = new QFutureWatcher<QByteArray>(this);
    connect(watcher, &QFutureWatcher<QByteArray>::finished, this, [this, watcher, offset, generation] {
        QByteArray bytes = watcher->result(); watcher->deleteLater();
        if (!active_ || generation != request_id_) return;
        if (bytes.isEmpty()) { Fail(QStringLiteral("源文件读取失败或已变化；保留任务，请恢复文件或取消")); emit ResetConnection(); return; }
        if (ControlBoundary()) return;
        QByteArray body;
        QDataStream stream(&body, QIODevice::WriteOnly);
        stream.setByteOrder(QDataStream::BigEndian); stream << offset;
        body.append(bytes); sent_end_ = offset + bytes.size(); phase_ = "chunk";
        Send(kFastUploadChunk, body);
    });
    watcher->setFuture(QtConcurrent::run([path, offset, size, modified] {
        QFileInfo info(path); QFile file(path);
        if (info.size() != size || info.lastModified() != modified ||
            !file.open(QIODevice::ReadOnly) || !file.seek(offset)) return QByteArray();
        QByteArray bytes = file.read(qMin(qint64(262144), size - offset));
        if (file.error() != QFile::NoError) return QByteArray();
        return bytes;
    }));
}
void Uploader::Fail(const QString& message) {
    active_ = false; control_.clear(); timeout_.stop();
    journal_lease_.reset();
    emit Status(QStringLiteral("失败：%1").arg(message), confirmed_, size_);
    emit ErrorMsg(message);
}
void Uploader::Disconnected() {
    if (active_) Fail(QStringLiteral("连接已断开，任务已保留；重新登录后点击恢复上传"));
}
