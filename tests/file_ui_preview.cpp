#include "client.h"
#include "file.h"
#include "uistyle.h"
#include <QApplication>
#include <QTimer>
#include <QImage>
#include <QTextStream>
#include <QFontDatabase>
int main(int argc, char** argv) {
    // 测试预览不登录、不发送业务请求、不访问数据库。
    auto* app = new QApplication(argc, argv);
    int fontId = QFontDatabase::addApplicationFont("C:/Windows/Fonts/msyh.ttc");
    QTextStream(stdout) << "Preview font loaded=" << (fontId >= 0) << '\n';
    UiStyle::Apply(*app);
    Client& client = Client::GetInstance();
    client.socket_.abort();
    client.str_login_name_ = "preview";
    File window;
    window.resize(980, 640); window.show();
    bool saved = false;
    QTimer::singleShot(300, [&] {
        saved = window.grab().save(app->arguments().value(1, "file-upload-preview.png"));
        QTextStream(stdout) << (saved ? "PASS file UI render\n" : "FAIL file UI render\n");
        app->quit();
    });
    app->exec();
    return saved ? 0 : 1;
}
