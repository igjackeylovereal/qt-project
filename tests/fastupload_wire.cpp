#include "mytcpsocket.h"
// 两个历史工程各持有一份同布局协议；在本测试翻译单元中只声明一次。
#define CLIENT_PROTOCOL_H_
#include "uploader.h"
#include <QCoreApplication>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QFile>
#include <QDir>
#include <QEventLoop>
#include <QTextStream>
#include <QTimer>

// 测试进程中注入已认证会话，不连接或修改真实账号数据库。
// 实际 socket、帧解析、异步服务端和客户端 Uploader 均来自生产源码。
class HarnessServer : public QTcpServer {
public:
    QString root;
    int partialReads = 0;
    QList<MyTcpSocket*> peers;
    void incomingConnection(qintptr descriptor) override {
        auto* peer = new MyTcpSocket(root);
        peer->setParent(this);
        peer->str_login_name_ = "alice";
        peer->setSocketDescriptor(descriptor);
        connect(peer, &QTcpSocket::readyRead, peer, [this, peer] {
            if (peer->bytesAvailable() < qint64(sizeof(Pdu))) ++partialReads;
            peer->RecvMsg();
        });
        peers.append(peer);
    }
};
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir temp;
    QString root = temp.path() + "/filesys";
    QDir().mkpath(root + "/alice/sub");
    HarnessServer server; server.root = root;
    if (!server.listen(QHostAddress::LocalHost, 0)) return 1;
    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, server.serverPort());
    if (!socket.waitForConnected(5000)) return 2;
    Uploader uploader;
    QObject::connect(&socket, &QTcpSocket::disconnected, &uploader, &Uploader::Disconnected);
    QByteArray buffer;
    QObject::connect(&socket, &QTcpSocket::readyRead, &app, [&] {
        buffer += socket.readAll();
        while (buffer.size() >= int(sizeof(Pdu))) {
            uint total; memcpy(&total, buffer.constData(), 4);
            if (total < sizeof(Pdu) || total > 1048576) std::abort();
            if (buffer.size() < int(total)) break;
            QByteArray frame = buffer.left(total); buffer.remove(0, total);
            uploader.HandleResponse(reinterpret_cast<Pdu*>(frame.data()));
        }
    });
    qint64 chunks = 0, payloadBytes = 0;
    QString mutateSource;
    QObject::connect(&uploader, &Uploader::UploadPdu, &app, [&](Pdu* pdu) {
        if (pdu->type == kFastUploadChunk) { ++chunks; payloadBytes += pdu->msg_len - 8; }
        // 故意将每个请求拆为两段写入，覆盖帧重组路径。
        QByteArray frame(reinterpret_cast<char*>(pdu), pdu->total_len);
        socket.write(frame.left(9)); socket.flush();
        QTimer::singleShot(5, &socket, [&socket, frame] { socket.write(frame.mid(9)); });
        if (pdu->type == kFastUploadChunk && !mutateSource.isEmpty()) {
            QFile changed(mutateSource); changed.open(QIODevice::Append); changed.write("changed"); changed.close();
            mutateSource.clear();
        }
        free(pdu);
    });
    QString failure;
    bool success = false, instant = false;
    QEventLoop loop;
    QObject::connect(&uploader, &Uploader::Completed, &loop, [&](bool value) { success = true; instant = value; loop.quit(); });
    QObject::connect(&uploader, &Uploader::ErrorMsg, &loop, [&](const QString& error) { failure = error; loop.quit(); });
    QTimer timer; timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&] { failure = "test timeout"; loop.quit(); });
    QByteArray contents(800007, 'n');
    QString source = temp.path() + "/source.bin";
    QFile file(source); file.open(QIODevice::WriteOnly); file.write(contents); file.close();
    auto run = [&](const QString& path, const QString& directory) {
        success = false; instant = false; failure.clear(); chunks = payloadBytes = 0;
        timer.start(20000); uploader.Start(path, directory); loop.exec(); timer.stop();
    };
    run(source, ".");
    if (!success || instant || payloadBytes != contents.size()) {
        QTextStream(stderr) << "FAIL wire first upload " << failure << '\n'; return 3;
    }
    QTextStream(stdout) << "PASS wire first upload bytes=" << payloadBytes << " chunks=" << chunks << '\n';
    run(source, "sub");
    if (!success || !instant || chunks != 0 || payloadBytes != 0) {
        QTextStream(stderr) << "FAIL wire instant " << failure << '\n'; return 4;
    }
    QTextStream(stdout) << "PASS wire instant upload bytes=0 chunks=0\n";
    // 同名不同内容的失败响应也必须能到达客户端。
    file.open(QIODevice::WriteOnly); file.write("different"); file.close();
    run(source, ".");
    if (success || failure.isEmpty()) return 5;
    QTextStream(stdout) << "PASS wire conflict reaches client\n";
    // 同一连接失败后可上传另一个文件。
    QString emptyPath = temp.path() + "/empty.txt";
    QFile empty(emptyPath); empty.open(QIODevice::WriteOnly); empty.close();
    run(emptyPath, ".");
    if (!success || instant || payloadBytes != 0) return 6;
    QTextStream(stdout) << "PASS wire empty file and connection reuse\n";
    QString mutablePath = temp.path() + "/mutable.bin";
    QFile mutableFile(mutablePath); mutableFile.open(QIODevice::WriteOnly);
    mutableFile.write(contents); mutableFile.write("unique"); mutableFile.close();
    mutateSource = mutablePath;
    run(mutablePath, ".");
    if (success || failure.isEmpty() || chunks == 0) return 8;
    QTextStream(stdout) << "PASS wire source mutation detected before publication\n";
    if (server.partialReads == 0) return 9;
    QTextStream(stdout) << "PASS wire observed partial headers reconstructed\n";
    QTcpSocket malformed;
    malformed.connectToHost(QHostAddress::LocalHost, server.serverPort());
    if (!malformed.waitForConnected(5000)) return 10;
    QEventLoop malformedLoop;
    QTimer malformedTimer; malformedTimer.setSingleShot(true);
    QObject::connect(&malformed, &QTcpSocket::disconnected, &malformedLoop, &QEventLoop::quit);
    QObject::connect(&malformedTimer, &QTimer::timeout, &malformedLoop, &QEventLoop::quit);
    malformed.write(QByteArray(sizeof(Pdu), '\0')); // total_len=0，必须拒绝，不能死循环。
    malformedTimer.start(3000); malformedLoop.exec();
    if (malformed.state() != QAbstractSocket::UnconnectedState) return 11;
    QTextStream(stdout) << "PASS wire malformed length connection rejected\n";
    socket.abort();
    for (auto* peer : server.peers) peer->abort();
    return 0;
}
