#pragma once
#include <QLocalServer>
#include <QLockFile>
#include <functional>
#include <memory>

class QWidget;

// 每个登录会话、每种角色各一个实例；本地通道支持唤回窗口并投递启动 URL。
class ApplicationInstance : public QObject {
public:
    enum class Result { Primary, Activated, Error };
    explicit ApplicationInstance(QString role);
    Result start(const QString& launchUrl = {});
    QString error() const { return m_error; }
    void setActivationHandler(std::function<void(const QString&)> handler) {
        m_activate = std::move(handler);
    }
    static void showWindow(QWidget* window);
private:
    bool maintenanceActive() const;
    QString m_role;
    QString m_error;
    std::unique_ptr<QLockFile> m_lock;
    QLocalServer m_server;
    std::function<void(const QString&)> m_activate;
};
