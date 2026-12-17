#pragma once
#include "RustClient.h"
#include "InputInjector.h"
#include <QObject>
#include <QImage>
#include <QMap>
#include <QPointer>
#include <QTimer>
#include <memory>
class QWidget;
class ClassroomFeatureExecutor;
class CaptureStream;

class ClassroomSession : public QObject {
    Q_OBJECT
public:
    explicit ClassroomSession(RustClient& client, QObject* parent = nullptr);
    ~ClassroomSession() override;
Q_SIGNALS:
    void featureReply(const QJsonObject& metadata, const QByteArray& bytes);
private:
    void poll();
    void event(const QJsonObject& event, const QByteArray& data = {});
    void capture();
    void demo(const QJsonObject& state);
    void reset();
    void settings();
    bool teachingSource(const QString& source) const;
    RustClient& m_client;
    QTimer m_poll, m_capture;
    QMap<QString, std::shared_ptr<CaptureStream>> m_sources;
    struct Canvas { QImage image; quint64 epoch = 0; quint64 sequence = 0; };
    QMap<QString, Canvas> m_canvases;
    std::unique_ptr<ClassroomFeatureExecutor> m_executor;
    InputInjector m_input;
    QString m_course;
    QString m_demoId;
    QPointer<QWidget> m_window;
    qint64 m_lastSettings = 0;
    bool m_settingClipboard = false;
};
