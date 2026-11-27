#include "fastupload.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QTextStream>
#include <QtConcurrent>
#include <cstdlib>

int passes = 0;
void check(bool ok, const char* name) {
    QTextStream out(stdout);
    out << (ok ? "PASS " : "FAIL ") << name << '\n'; out.flush();
    if (!ok) std::exit(1);
    ++passes;
}
QString sha(const QByteArray& bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}
QJsonObject req(const QString& name, const QByteArray& bytes, const QString& dir = ".") {
    return {{"version", 2}, {"name", name}, {"size", QString::number(bytes.size())},
        {"sha256", sha(bytes)}, {"directory", dir}};
}
QByteArray read(const QString& path) { QFile f(path); f.open(QIODevice::ReadOnly); return f.readAll(); }
QJsonObject put(const QString& root, const QString& owner, const QString& name, const QByteArray& data) {
    std::shared_ptr<FastUploadSession> task;
    auto response = FastUpload::prepare(root, owner, req(name, data), task);
    if (response["status"] != "upload") return response;
    for (int n = 0; n < data.size(); n += 262144) {
        auto r = FastUpload::chunk(task, task->id, n, data.mid(n, 262144));
        if (r["status"] != "ack") return r;
    }
    return FastUpload::finish(task, task->id);
}
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    auto args = app.arguments();
    if (args.size() == 4 && args[1] == "--probe") {
        std::shared_ptr<FastUploadSession> task;
        auto result = FastUpload::prepare(args[2], "alice", req("restart.txt", QByteArray::fromBase64(args[3].toLatin1())), task);
        return result["status"] == "complete" && result["instant"].toBool() ? 0 : 2;
    }
    QTemporaryDir temporary;
    check(temporary.isValid(), "temporary sandbox");
    QString root = temporary.path() + "/filesys";
    QDir().mkpath(root + "/alice/sub"); QDir().mkpath(root + "/bob");
    QByteArray data(700123, 'x'); data[0] = 'a'; data[700122] = 'z';
    auto first = put(root, "alice", "first.bin", data);
    check(first["status"] == "complete" && !first["instant"].toBool() && read(root + "/alice/first.bin") == data, "first upload and full integrity");
    std::shared_ptr<FastUploadSession> task;
    auto fast = FastUpload::prepare(root, "alice", req(QString::fromUtf8("中文.bin"), data), task);
    check(fast["status"] == "complete" && fast["instant"].toBool() && read(root + QString::fromUtf8("/alice/中文.bin")) == data, "same content other name instant with zero chunks");
    auto again = FastUpload::prepare(root, "alice", req(QString::fromUtf8("中文.bin"), data), task);
    check(again["status"] == "complete" && again["instant"].toBool(), "repeated prepare idempotent");
    auto conflict = FastUpload::prepare(root, "alice", req("first.bin", QByteArray("different")), task);
    check(conflict["status"] == "error" && read(root + "/alice/first.bin") == data, "same name different content never overwritten");
    task.reset();
    auto otherUser = FastUpload::prepare(root, "bob", req("other.bin", data), task);
    check(otherUser["status"] == "upload", "cross account does not hit object");
    task.reset();
    auto anonymous = FastUpload::prepare(root, "", req("none.bin", data), task);
    check(anonymous["status"] == "error", "unauthenticated rejected");
    auto traversal = FastUpload::prepare(root, "alice", req("escape.bin", data, "../bob"), task);
    check(traversal["status"] == "error", "cross owner traversal rejected");
    check(FastUpload::prepare(root, "alice", req("../bad", data), task)["status"] == "error", "filename traversal rejected");
    check(FastUpload::prepare(root, "alice", req("colon:bad", data), task)["status"] == "error", "alternate stream filename rejected");
    auto empty = put(root, "alice", "empty.txt", {});
    check(empty["status"] == "complete" && QFileInfo(root + "/alice/empty.txt").size() == 0, "empty file explicit finish");
    task.reset();
    check(FastUpload::prepare(root, "alice", req("empty2.txt", {}), task)["instant"].toBool(), "empty file instant");
    task.reset();
    QByteArray invalidData("original");
    FastUpload::prepare(root, "alice", req("bad.bin", invalidData), task);
    check(FastUpload::chunk(task, task->id, 3, "x")["status"] == "error", "invalid offset rejected");
    check(FastUpload::chunk(task, "wrong-id", 0, invalidData)["status"] == "error", "wrong task ID rejected");
    check(FastUpload::chunk(task, task->id, 0, "corrupt!")["status"] == "ack", "accept bounded data before finish");
    check(FastUpload::finish(task, task->id)["status"] == "error" && !QFileInfo::exists(root + "/alice/bad.bin"), "hash mismatch never published");
    QString abandoned = task->temporary;
    task.reset();
    check(QFileInfo::exists(abandoned), "disconnect preserves resumable part");
    FastUpload::prepare(root, "alice", req("partial.bin", invalidData), task);
    FastUpload::chunk(task, task->id, 0, "ori");
    check(FastUpload::finish(task, task->id)["status"] == "error", "premature finish rejected");
    task.reset();
    QByteArray parallel(350001, 'p');
    auto a = QtConcurrent::run([=] { return put(root, "alice", "parallel1.bin", parallel); });
    auto b = QtConcurrent::run([=] { return put(root, "alice", "parallel2.bin", parallel); });
    check(a.result()["status"] == "complete" && b.result()["status"] == "complete" && read(root + "/alice/parallel1.bin") == parallel && read(root + "/alice/parallel2.bin") == parallel, "concurrent same content publication");
    check(QFile::rename(root + "/alice/first.bin", root + "/alice/renamed.bin") && QFile::remove(root + "/alice/renamed.bin") && read(root + QString::fromUtf8("/alice/中文.bin")) == data, "rename delete keeps other hardlink alive");
    QProcess child;
    QByteArray small("persistent");
    check(put(root, "alice", "persist.txt", small)["status"] == "complete", "persistent object setup");
    child.start(app.applicationFilePath(), {"--probe", root, QString::fromLatin1(small.toBase64())});
    check(child.waitForFinished(30000) && child.exitCode() == 0, "new process uses persisted object metadata");
    QString userKey = QString::fromLatin1(QCryptographicHash::hash(QByteArray("alice"), QCryptographicHash::Sha256).toHex());
    QString marker = root + ".transfer-store/" + userKey + "/objects/" + sha(small) + ".json";
    QFile::remove(marker); // 模拟内容已发布但标记未提交时进程退出。
    task.reset();
    check(FastUpload::prepare(root, "alice", req("recovered.txt", small), task)["instant"].toBool() && QFileInfo::exists(marker), "recover object marker only after full rehash");
    QByteArray large(32 * 1024 * 1024 + 17, 'L');
    check(put(root, "alice", "large.bin", large)["status"] == "complete" && QFileInfo(root + "/alice/large.bin").size() == large.size(), "32 MiB multi chunk upload");
    // 硬链接共享内容，不允许外部程序原地修改；检测到损坏时不能误报秒传。
    QFile damage(root + QString::fromUtf8("/alice/中文.bin")); damage.open(QIODevice::WriteOnly); damage.write("tampered"); damage.close();
    task.reset();
    check(FastUpload::prepare(root, "alice", req("after.bin", data), task)["status"] == "upload", "tampered object cannot instant hit");
    task.reset();
    QDir objects(root + ".transfer-store");
    QTextStream(stdout) << "TOTAL " << passes << " checks passed\n";
    return 0;
}
