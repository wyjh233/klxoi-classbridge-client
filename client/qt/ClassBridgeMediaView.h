#pragma once
#include "ClassBridgeApi.h"
#include <QImage>
#include <QSet>
#include <QWidget>
#include <QTimer>
#include <QPoint>
class QMouseEvent;
class QKeyEvent;
class QWheelEvent;
class QFocusEvent;
class QInputMethodEvent;
class KeyboardShortcutTrapper;

class CLASSBRIDGE_TRANSPORT_API ClassBridgeMediaView : public QWidget {
    Q_OBJECT
public:
    ClassBridgeMediaView(QString source, QString stream, bool readOnly, bool ownsSubscription, QWidget* parent = nullptr);
    ~ClassBridgeMediaView() override;
    void setReadOnly(bool value);
    void setScreen(int value);
    void sendShortcut(const QList<int>& keys);
    void releaseInputs();
    QImage image() const;
protected:
    void paintEvent(QPaintEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void keyReleaseEvent(QKeyEvent*) override;
    void focusInEvent(QFocusEvent*) override;
    void focusOutEvent(QFocusEvent*) override;
    void inputMethodEvent(QInputMethodEvent*) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void closeEvent(QCloseEvent*) override;
private:
    void subscribe();
    bool sendInput(QJsonObject event);
    QPoint imagePoint(QPoint point) const;
    QRect imageRect() const;
    void key(QKeyEvent*, bool pressed);
    QString m_source, m_stream;
    bool m_readOnly, m_ownsSubscription;
    int m_screen = 0, m_quality = -1;
    qint64 m_lastSubscribe = 0;
    QTimer m_poll;
    QSet<int> m_keys;
    QSet<int> m_buttons;
    QImage m_image;
    KeyboardShortcutTrapper* m_trapper = nullptr;
};
