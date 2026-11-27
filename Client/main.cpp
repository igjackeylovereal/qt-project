#include "client.h"
#include "index.h"
#include "uistyle.h"

#include <QApplication>

int main(int argc, char* argv[]) {
  QApplication a(argc, argv);
  UiStyle::Apply(a);
  Client::GetInstance().show();
  return a.exec();
}
