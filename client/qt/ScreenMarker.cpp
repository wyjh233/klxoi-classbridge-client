#include <QApplication>
#include <QFile>
#include <QKeyEvent>
#include <QWidget>

class Marker : public QWidget {
public:
    QString path;
    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_F8) {
            QFile file(path); if (file.open(QIODevice::WriteOnly)) file.write("classbridge-input-ok");
        }
        QWidget::keyPressEvent(event);
    }
};
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (argc != 2) return 1;
    Marker window; window.path = QString::fromLocal8Bit(argv[1]);
    window.setWindowTitle(QStringLiteral("ClassBridge 远控测试"));
    window.setStyleSheet(QStringLiteral("background: #2456a8;"));
    window.setFocusPolicy(Qt::StrongFocus);
    window.resize(640, 480); window.move(0, 0); window.show(); window.activateWindow(); window.setFocus();
    return app.exec();
}
