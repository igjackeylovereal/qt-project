#include "mytcpsocket.h"
#define CLIENT_PROTOCOL_H_
#include "uploader.h"
#include <QCoreApplication>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QEventLoop>
#include <QTimer>
#include <QTextStream>
#include <QThread>
#include <QCryptographicHash>
#include <cstdlib>

int passes = 0;
QList<QProcess*> children;
void check(bool ok, const char* label) {
    QTextStream out(stdout); out << (ok ? "PASS " : "FAIL ") << label << '\n'; out.flush();
    if (!ok) {
        for (auto* child : children) if (child->state() != QProcess::NotRunning) { child->kill(); child->waitForFinished(5000); }
        std::exit(1);
    }
    ++passes;
}
QByteArray read(const QString& path) { QFile file(path); file.open(QIODevice::ReadOnly); return file.readAll(); }
bool write(const QString& path, const QByteArray& bytes) {
    QFile file(path); return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
// 仅测试夹具注入已认证身份；真实应用仍走原有数据库登录，不增加免登录生产入口。
class ResumeHarnessServer : public QTcpServer {
public:
    QString root;
    void incomingConnection(qintptr fd) override {
        auto* peer = new MyTcpSocket(root); peer->setParent(this);
        peer->str_login_name_ = "alice"; peer->setSocketDescriptor(fd);
        connect(peer,&QTcpSocket::readyRead,peer,&MyTcpSocket::RecvMsg);
        connect(peer,&QTcpSocket::disconnected,peer,[peer] { peer->fast_upload_.reset(); peer->deleteLater(); });
    }
};
void receive(QTcpSocket& socket, QByteArray& buffer, Uploader* uploader) {
    buffer += socket.readAll();
    while (buffer.size() >= int(sizeof(Pdu))) {
        uint total; memcpy(&total,buffer.constData(),4);
        if (total < sizeof(Pdu) || total > 1048576) std::abort();
        if (buffer.size() < int(total)) break;
        QByteArray frame = buffer.left(total); buffer.remove(0,total);
        uploader->HandleResponse(reinterpret_cast<Pdu*>(frame.data()));
    }
}
int main(int argc, char** argv) {
    QCoreApplication app(argc,argv);
    auto args = app.arguments();
    if (args.size() == 4 && args[1] == "--server") {
        ResumeHarnessServer server; server.root = args[2];
        if (!server.listen(QHostAddress::LocalHost,args[3].toUShort())) return 20;
        QTextStream out(stdout); out << "LISTEN " << server.serverPort() << '\n'; out.flush();
        return app.exec();
    }
    if (args.size() == 5 && args[1] == "--client-seed") {
        QTcpSocket socket; QByteArray buffer;
        Uploader uploader; uploader.SetContext("resume-test/alice", args[4]);
        QObject::connect(&socket,&QTcpSocket::readyRead,&app,[&] { receive(socket,buffer,&uploader); });
        QObject::connect(&socket,&QTcpSocket::connected,&app,[&] { uploader.Start(args[3],"."); });
        QObject::connect(&uploader,&Uploader::UploadPdu,&app,[&](Pdu* pdu) {
            socket.write(reinterpret_cast<char*>(pdu),pdu->total_len); free(pdu);
        });
        QObject::connect(&uploader,&Uploader::Status,&app,[&](const QString& text,qint64 done,qint64) {
            if (text.startsWith(QStringLiteral("正在上传")) && done >= 262144) {
                QTextStream out(stdout); out << "CLIENT_CHECKPOINT\n"; out.flush();
                QThread::sleep(1000); // 测试专用：父进程在下一片发送前kill，不执行析构。
            }
        });
        QObject::connect(&uploader,&Uploader::ErrorMsg,&app,[&](const QString& text) { QTextStream(stderr)<<text<<'\n'; app.exit(21); });
        socket.connectToHost(QHostAddress::LocalHost,args[2].toUShort());
        QTimer::singleShot(15000,&app,[&] { app.exit(22); });
        return app.exec();
    }
    QTemporaryDir temp;
    QString root = temp.path()+"/filesys", cache = temp.path()+"/client-cache";
    QDir().mkpath(root+"/alice/sub"); QDir().mkpath(cache);
    QByteArray bytes(4*1024*1024+17,'w'); bytes[262144]='b';
    QString source=temp.path()+"/transfer.bin";
    check(write(source,bytes),"source fixture");
    QProcess serverProcess;
    children.append(&serverProcess);
    auto startServer = [&](quint16 requestedPort) {
        serverProcess.start(app.applicationFilePath(),{"--server",root,QString::number(requestedPort)});
        if (!serverProcess.waitForStarted(5000)) return quint16(0);
        QByteArray output;
        while (!output.contains('\n') && serverProcess.waitForReadyRead(10000)) output += serverProcess.readAllStandardOutput();
        if (!output.startsWith("LISTEN ")) return quint16(0);
        return output.mid(7).trimmed().toUShort();
    };
    quint16 port=startServer(0);
    check(port!=0,"independent TCP server process started");
    QProcess clientProcess;
    children.append(&clientProcess);
    clientProcess.start(app.applicationFilePath(),{"--client-seed",QString::number(port),source,cache});
    check(clientProcess.waitForStarted(5000)&&clientProcess.waitForReadyRead(15000)&&
        clientProcess.readAllStandardOutput().contains("CLIENT_CHECKPOINT"),"independent client persisted first acknowledged chunk");
    {
        Uploader competing; competing.SetContext("resume-test/alice",cache);
        bool blocked=false;
        QObject::connect(&competing,&Uploader::ErrorMsg,&app,[&](const QString&) { blocked=true; });
        competing.Start(source,".");
        check(blocked&&!competing.active(),"live client journal cannot be overwritten by another process");
    }
    clientProcess.kill(); clientProcess.waitForFinished(5000);
    QThread::msleep(100); // 远端进程处理已关闭连接并释放写入锁。

    QTcpSocket socket; QByteArray buffer; Uploader* uploader=nullptr;
    QObject::connect(&socket,&QTcpSocket::readyRead,&app,[&] { receive(socket,buffer,uploader); });
    QObject::connect(&socket,&QTcpSocket::disconnected,&app,[&] { if(uploader) uploader->Disconnected(); });
    auto connectSocket=[&] {
        socket.abort(); buffer.clear(); socket.connectToHost(QHostAddress::LocalHost,port);
        return socket.waitForConnected(5000);
    };
    QEventLoop loop; QTimer timeout; timeout.setSingleShot(true);
    QString failure, terminal; bool success=false, instant=false, handled=false;
    qint64 sent=0, restored=-1, trigger=0;
    enum Mode { Normal, PauseAtAck, CrashServerAtAck } mode=Normal;
    QObject::connect(&timeout,&QTimer::timeout,&loop,[&] { failure="timeout"; loop.quit(); });
    auto createController=[&] {
        delete uploader; uploader=new Uploader(&app); uploader->SetContext("resume-test/alice",cache);
        QObject::connect(uploader,&Uploader::UploadPdu,&app,[&](Pdu* pdu) {
            if(pdu->type==kFastUploadChunk) sent+=pdu->msg_len-8;
            socket.write(reinterpret_cast<char*>(pdu),pdu->total_len); free(pdu);
        });
        QObject::connect(uploader,&Uploader::ResetConnection,&socket,&QTcpSocket::abort);
        QObject::connect(uploader,&Uploader::Completed,&loop,[&](bool value) { success=true;instant=value;loop.quit(); });
        QObject::connect(uploader,&Uploader::ErrorMsg,&loop,[&](const QString& text) { failure=text;loop.quit(); });
        QObject::connect(uploader,&Uploader::Status,&loop,[&](const QString& text,qint64 done,qint64) {
            if(text.startsWith(QStringLiteral("已恢复"))) restored=done;
            if(text.startsWith(QStringLiteral("已暂停"))||text.startsWith(QStringLiteral("已取消"))) { terminal=text;loop.quit(); }
            if(!handled&&text.startsWith(QStringLiteral("正在上传"))&&done>=trigger) {
                handled=true;
                if(mode==PauseAtAck) uploader->Pause();
                if(mode==CrashServerAtAck) { serverProcess.kill(); serverProcess.waitForFinished(5000); }
            }
        });
    };
    auto begin=[&](Mode nextMode,qint64 nextTrigger) {
        mode=nextMode;trigger=nextTrigger;handled=false;sent=0;restored=-1;
        success=false;instant=false;failure.clear();terminal.clear(); timeout.start(25000);
    };
    auto wait=[&] { if(!success&&failure.isEmpty()&&terminal.isEmpty()) loop.exec();timeout.stop(); };
    check(connectSocket(),"new client connection after killed client");
    createController();
    check(uploader->HasPending(),"fresh controller reads killed client journal");
    begin(PauseAtAck,524288);uploader->Resume();wait();
    check(failure.isEmpty()&&terminal.startsWith(QStringLiteral("已暂停"))&&restored==262144&&sent==262144,"client process restart resumes at confirmed offset then pauses");
    begin(CrashServerAtAck,786432);uploader->Resume();wait();
    check(!failure.isEmpty()&&restored==524288&&uploader->HasPending(),"server kill retains client recovery record");
    check(startServer(port)==port,"server restarts on same endpoint and storage");
    check(connectSocket(),"client reconnects to restarted server");
    createController();
    begin(Normal,0);uploader->Resume();wait();
    if(!failure.isEmpty()) QTextStream(stderr)<<failure<<'\n';
    check(success&&!instant&&restored==786432&&sent==bytes.size()-786432&&read(root+"/alice/transfer.bin")==bytes,"TCP server restart uploads only remaining bytes and verifies content");
    check(!uploader->HasPending(),"completed upload removes client journal");
    begin(Normal,0);uploader->Start(source,"sub");wait();
    check(success&&instant&&sent==0,"resume completion still supports zero-byte instant upload");

    QString cancelSource=temp.path()+"/cancel.bin";write(cancelSource,bytes+"cancel");
    begin(PauseAtAck,262144);uploader->Start(cancelSource,".");wait();
    check(failure.isEmpty()&&!terminal.isEmpty()&&uploader->HasPending(),"pause retains cancellable task");
    auto journals=QDir(cache).entryList({"*.json"},QDir::Files);
    QJsonObject journal=QJsonDocument::fromJson(read(QDir(cache).filePath(journals.first()))).object();
    QString key=QString::fromLatin1(QCryptographicHash::hash(QByteArray("alice"),QCryptographicHash::Sha256).toHex());
    QString record=root+".transfer-store/"+key+"/tasks/"+journal["id"].toString()+".json";
    begin(Normal,0);uploader->Cancel();wait();
    check(failure.isEmpty()&&terminal.startsWith(QStringLiteral("已取消"))&&!uploader->HasPending()&&!QFileInfo::exists(record)&&!QFileInfo::exists(root+"/alice/cancel.bin"),"wire cancel removes checkpoint and never publishes incomplete file");
    QString changedSource=temp.path()+"/changed.bin";write(changedSource,bytes+"changed");
    begin(PauseAtAck,262144);uploader->Start(changedSource,".");wait();
    QFile changed(changedSource);changed.open(QIODevice::Append);changed.write("mutation");changed.close();
    begin(Normal,0);uploader->Resume();wait();
    check(!success&&!failure.isEmpty()&&sent==0&&uploader->HasPending(),"changed source rejected before sending resumed data");
    begin(Normal,0);uploader->Cancel();wait();
    check(failure.isEmpty()&&!uploader->HasPending(),"changed source task can still be cancelled by saved ID");
    socket.abort();delete uploader;uploader=nullptr;
    serverProcess.kill();serverProcess.waitForFinished(5000);
    QTextStream(stdout)<<"TOTAL "<<passes<<" TCP resume checks passed\n";
    return 0;
}
