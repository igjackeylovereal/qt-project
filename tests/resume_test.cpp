#include "fastupload.h"
#include "uploadcheckpoint.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>
#include <QDateTime>
#include <cstdlib>

int passes = 0;
void check(bool ok, const char* name) {
    QTextStream out(stdout); out << (ok ? "PASS " : "FAIL ") << name << '\n'; out.flush();
    if (!ok) std::exit(1);
    ++passes;
}
QByteArray payload() { QByteArray bytes(1048613, 'r'); bytes[0] = 'a'; bytes[524288] = 'b'; return bytes; }
QJsonObject req(const QString& name, const QByteArray& data) {
    return {{"version", 2}, {"name", name}, {"directory", "."}, {"size", QString::number(data.size())},
        {"sha256", QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex())}};
}
using Session = std::shared_ptr<FastUploadSession>;
QByteArray read(const QString& path) { QFile file(path); file.open(QIODevice::ReadOnly); return file.readAll(); }
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    auto args = app.arguments();
    QByteArray bytes = payload();
    if (args.size() == 3 && args[1] == "--crash-worker") {
        Session childTask;
        auto r = FastUpload::prepare(args[2], "alice", req("crash.bin", bytes), childTask);
        if (r["status"] != "upload") return 20;
        if (FastUpload::chunk(childTask, childTask->id, 0, bytes.left(262144))["status"] != "ack" ||
            FastUpload::chunk(childTask, childTask->id, 262144, bytes.mid(262144,262144))["status"] != "ack") return 21;
        QTextStream out(stdout); out << "CHECKPOINT_READY\n"; out.flush();
        for (;;) QThread::sleep(1); // 父进程kill，确保析构/解锁不执行。
    }
    QTemporaryDir temporary;
    QString root = temporary.path() + "/filesys";
    QDir().mkpath(root + "/alice"); QDir().mkpath(root + "/bob");
    Session task;
    auto r = FastUpload::prepare(root, "alice", req("resume.bin", bytes), task);
    check(r["status"] == "upload" && r["offset"] == "0", "new persistent task");
    const QString id = task->id, part = task->temporary, checkpoint = task->checkpoint;
    check(FastUpload::chunk(task, id, 0, bytes.left(262144))["status"] == "ack", "chunk acknowledged after checkpoint");
    check(UploadCheckpoint::read(checkpoint)["offset"] == "262144", "confirmed offset exists on disk");
    check(FastUpload::chunk(task, id, 0, bytes.left(262144))["offset"] == "262144" && QFileInfo(part).size() == 262144, "lost ACK retry is idempotent");
    check(FastUpload::chunk(task, id, 0, QByteArray(262144, 'z'))["status"] == "error", "different duplicate content rejected");
    check(FastUpload::chunk(task, id, 262143, "xx")["status"] == "error", "partial overlap rejected");
    check(FastUpload::chunk(task, id, -1, "x")["status"] == "error", "negative offset rejected");
    Session competing;
    QFile agedLock(QFileInfo(checkpoint).absolutePath() + '/' + id + ".lock");
    agedLock.open(QIODevice::ReadWrite);
    agedLock.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime);
    agedLock.close();
    check(FastUpload::prepare(root, "alice", req("resume.bin", bytes), competing)["status"] == "error", "one active writer enforced");
    check(task->lease && QFileInfo::exists(part), "long running writer lease never stolen by age");
    check(FastUpload::cancel(root, "alice", id, {})["status"] == "error", "another connection cannot cancel active writer");
    task.reset();
    check(QFileInfo::exists(part) && QFileInfo::exists(checkpoint), "disconnect retains part and checkpoint");
    QFile tail(part); tail.open(QIODevice::Append); tail.write("unacknowledged-tail"); tail.close();
    r = FastUpload::prepare(root, "alice", req("resume.bin", bytes), task);
    check(r["id"] == id && r["offset"] == "262144" && QFileInfo(part).size() == 262144, "resume reuses task and truncates unacknowledged tail");
    for (qint64 pos=task->received; pos<bytes.size(); pos+=262144)
        check(FastUpload::chunk(task, id, pos, bytes.mid(pos,262144))["status"] == "ack", "resume remaining chunk");
    check(FastUpload::finish(task, id)["status"] == "complete" && read(root + "/alice/resume.bin") == bytes, "resumed content verified and published");
    check(!QFileInfo::exists(checkpoint) && !QFileInfo::exists(part), "completed task files cleaned");
    task.reset();
    check(FastUpload::prepare(root, "alice", req("resume.bin", bytes), task)["instant"].toBool(), "lost finish reply recovers through instant branch");
    task.reset();
    QByteArray different = bytes + "new";
    FastUpload::prepare(root, "alice", req("short.bin", different), task);
    FastUpload::chunk(task, task->id, 0, different.left(100));
    QString shortId = task->id, shortPart = task->temporary;
    task.reset();
    QFile shortened(shortPart); shortened.open(QIODevice::ReadWrite); shortened.resize(10); shortened.close();
    check(FastUpload::prepare(root, "alice", req("short.bin", different), task)["status"] == "error", "shorter than confirmed prefix fails closed");
    check(FastUpload::cancel(root, "alice", shortId, {})["status"] == "cancelled", "corrupt task can be explicitly cancelled");
    check(FastUpload::cancel(root, "alice", shortId, {})["status"] == "cancelled", "repeated cancel idempotent");
    Session own;
    FastUpload::prepare(root, "alice", req("cancel.bin", different), own);
    FastUpload::chunk(own, own->id, 0, different.left(17));
    QString ownId = own->id, ownPart = own->temporary;
    check(FastUpload::cancel(root, "bob", ownId, {})["status"] == "cancelled" && QFileInfo::exists(ownPart), "cross account cancel cannot touch another namespace");
    check(FastUpload::cancel(root, "alice", ownId, own)["status"] == "cancelled" && !QFileInfo::exists(ownPart), "cancel deletes only own incomplete data");
    check(FastUpload::chunk(own, ownId, 17, "x")["status"] == "error", "cancelled old handle cannot write");
    own.reset();
    // 让QSaveFile的目标路径成为目录，确定性模拟检查点提交失败。
    FastUpload::prepare(root, "alice", req("savefail.bin", different), task);
    QString failedId = task->id, failedRecord = task->checkpoint;
    QFile::remove(failedRecord); QDir().mkdir(failedRecord);
    check(FastUpload::chunk(task, task->id, 0, different.left(10))["status"] == "error" && task->received == 0, "checkpoint failure never advances confirmed offset");
    task.reset(); QDir().rmdir(failedRecord);
    FastUpload::cancel(root, "alice", failedId, {});
    // 任务过期只清理非活动检查点，不清理对象或其他用户文件。
    FastUpload::prepare(root, "alice", req("expire.bin", different), task);
    QString expiryRecord = task->checkpoint, expiryPart = task->temporary;
    QFile expiry(expiryRecord); expiry.open(QIODevice::ReadWrite);
    expiry.setFileTime(QDateTime::currentDateTime().addDays(-8), QFileDevice::FileModificationTime); expiry.close();
    FastUpload::cleanupExpired(root,"alice");
    check(QFileInfo::exists(expiryPart), "expiry skips active locked task");
    task.reset(); FastUpload::cleanupExpired(root,"alice");
    check(!QFileInfo::exists(expiryPart) && !QFileInfo::exists(expiryRecord), "expiry cleans inactive task only");
    QProcess child;
    QString priorityRoot = temporary.path() + "/priority-filesys";
    QDir().mkpath(priorityRoot + "/alice");
    child.start(app.applicationFilePath(), {"--crash-worker", priorityRoot});
    check(child.waitForStarted(5000) && child.waitForReadyRead(10000) && child.readAllStandardOutput().contains("CHECKPOINT_READY"), "separate process persisted two chunks");
    child.kill(); child.waitForFinished(5000);
    Session other;
    FastUpload::prepare(priorityRoot,"alice",req("other.bin",bytes),other);
    for (qint64 pos=0;pos<bytes.size();pos+=262144) FastUpload::chunk(other,other->id,pos,bytes.mid(pos,262144));
    FastUpload::finish(other,other->id); other.reset();
    r = FastUpload::prepare(priorityRoot,"alice",req("crash.bin",bytes),task);
    // 同账号另一任务已完成内容，恢复时应优先秒传。
    check(r["status"] == "complete", "finished object takes precedence after interrupted task");
    task.reset();
    QString crashRoot = temporary.path() + "/restart-filesys";
    QDir().mkpath(crashRoot + "/alice");
    child.start(app.applicationFilePath(), {"--crash-worker", crashRoot});
    check(child.waitForStarted(5000) && child.waitForReadyRead(10000) && child.readAllStandardOutput().contains("CHECKPOINT_READY"), "restart worker ready without completed object");
    child.kill(); child.waitForFinished(5000);
    r = FastUpload::prepare(crashRoot,"alice",req("crash.bin",bytes),task);
    check(r["status"] == "upload" && r["offset"] == "524288", "killed process lock recovered and checkpoint resumed");
    for (qint64 pos=task->received;pos<bytes.size();pos+=262144) FastUpload::chunk(task,task->id,pos,bytes.mid(pos,262144));
    check(FastUpload::finish(task,task->id)["status"] == "complete" && read(crashRoot+"/alice/crash.bin") == bytes, "process restart resumed file integrity");
    QTextStream(stdout) << "TOTAL " << passes << " resume checks passed\n";
}
