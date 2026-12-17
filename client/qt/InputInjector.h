#pragma once
#include "RustClient.h"
#include <QRect>
#include <QSize>
#include <QMap>
#include <QList>

class InputInjector {
public:
    ~InputInjector();
    void apply(const RustClient::InputMessage& event, QRect desktop, QSize canvas);
    void releaseAll();
private:
    void key(int key, quint32 nativeVirtual, const QString& text, bool pressed, int modifiers);
    void button(int button, bool pressed);
    void move(QPoint point);
    QMap<int, QList<quint32>> m_keys;
    QMap<int, bool> m_buttons;
};
