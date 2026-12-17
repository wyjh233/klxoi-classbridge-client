#pragma once
#include <QImage>
#include <QRect>
#include <QJsonArray>
#include <memory>
class DesktopCapture {
public:
    DesktopCapture();
    ~DesktopCapture();
    QImage capture(int screen, QRect& desktop);
    QJsonArray screens() const;
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
