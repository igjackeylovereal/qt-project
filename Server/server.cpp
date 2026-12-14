#include "mytcpserver.h"
#include "server.h"
#include "../common/callconfig.h"

#include <QFile>
#include <QDebug>
#include <QDir>

// 实现：读取配置文件后，启动 MyTcpServer 监听指定 IP 和端口。
Server::Server(QWidget* parent)
    : QWidget(parent) {
    LoadConfig();
    if (!QDir().mkpath(str_root_path_)) qFatal("Cannot create file storage root");
    if (!MyTcpServer::GetInstance().listen(QHostAddress(str_ip_), us_port_))
        qCritical() << "监听失败" << MyTcpServer::GetInstance().errorString();
    else qInfo() << "监听成功" << str_ip_ << us_port_;
}

// 实现：C++11 函数局部静态变量保证线程安全的懒汉单例。
Server& Server::GetInstance() {
    static Server instance;
    return instance;
}

Server::~Server() {
}

// 实现：兼容 CRLF 和 LF 换行，检查配置行数后读取各字段。
void Server::LoadConfig() {
    QFile file(":/connect.config");                               // 打开 Qt 资源文件中内嵌的配置文件。
    if (!file.open(QIODevice::ReadOnly)) {
        qFatal("Cannot open connect.config");
    }
    QString str_data = QString::fromUtf8(file.readAll());
    str_data.replace("\r\n", "\n");
    QStringList str_list = str_data.split('\n');
    if (str_list.size() < 3) {
        qFatal("connect.config must contain IP, port and root path");
    }
    str_ip_ = str_list[0].trimmed();
    us_port_ = str_list[1].trimmed().toUShort();
    str_root_path_ = str_list[2].trimmed();
    const auto network = LoadCallConfig().value("network").toObject();
    str_ip_ = network.value("listenHost").toString(str_ip_).trimmed();
    us_port_ = CallConfigPort(network, "listenPort", us_port_);
    qDebug() << "ip" << str_ip_ << "port" << us_port_
             << "strRootPath" << str_root_path_;

    file.close();
}
