#pragma once
#include <QDialog>
#include <QJsonArray>
#include "RustClient.h"
class QLabel;
class QLineEdit;
class QPushButton;
class QListWidget;
class QCloseEvent;
class QSystemTrayIcon;
class QComboBox;
class QCheckBox;
class QProgressBar;
class QTabWidget;
class QWidget;

class RoomDialog : public QDialog {
    Q_OBJECT
public:
    RoomDialog(RustClient& client, bool teacher, QWidget* parent = nullptr);
    void handleLaunchUrl(const QString& rawUrl);
    void startAutoRestoreSso();
protected:
    void closeEvent(QCloseEvent* event) override;
    void reject() override;
private:
    void refresh();
    void submit(const QJsonObject& command);
    void clearPendingLaunch();
    void triggerCheckUpdate();
    void installDownloadedUpdate(const QString& installerPath, const QString& phase);
    QSystemTrayIcon* m_tray = nullptr;
    RustClient& m_client;
    bool m_teacher;
    QLabel* m_versionLabel = nullptr;
    QPushButton* m_checkUpdateBtn = nullptr;
    QWidget* m_updateBanner = nullptr;
    QLabel* m_updateTitle = nullptr;
    QLabel* m_updateNotes = nullptr;
    QProgressBar* m_updateProgress = nullptr;
    QPushButton* m_updateActionBtn = nullptr;
    QPushButton* m_updateDismissBtn = nullptr;
    QLabel* m_status = nullptr;
    QLabel* m_room = nullptr;
    QLabel* m_account = nullptr;
    QTabWidget* m_authTabs = nullptr;
    QWidget* m_legacyPage = nullptr;
    QWidget* m_oidcPage = nullptr;
    QWidget* m_loginForm = nullptr;
    QLineEdit* m_login = nullptr;
    QLineEdit* m_password = nullptr;
    QCheckBox* m_rememberLegacy = nullptr;
    QCheckBox* m_consent = nullptr;
    QPushButton* m_legacyLoginBtn = nullptr;
    QPushButton* m_start = nullptr;
    QPushButton* m_restore = nullptr;
    QLabel* m_authUrlLabel = nullptr;
    QWidget* m_pendingBanner = nullptr;
    QLabel* m_pendingLabel = nullptr;
    QPushButton* m_confirmJoinBtn = nullptr;
    QPushButton* m_cancelJoinBtn = nullptr;
    QString m_pendingTicket;
    QString m_pendingCourseId;
    QString m_pendingTitle;
    QComboBox* m_courses = nullptr;
    QPushButton* m_stop = nullptr;
    QPushButton* m_select = nullptr;
    QPushButton* m_reopen = nullptr;
    QPushButton* m_logout = nullptr;
    QListWidget* m_members = nullptr;
    QString m_localError;
    QJsonArray m_lastCourses;
    QJsonArray m_lastMembers;
    QString m_lastUpdateStatus;
    QString m_dismissedVersion;
    QString m_notifiedVersion;
    QString m_prefilledLegacyLogin;
    bool m_manualUpdateCheck = false;
    bool m_updateBannerDismissed = false;
    bool m_syncingAuthTabs = false;
    bool m_wasAuthenticated = false;
    bool m_legacyCredInitialized = false;
    bool m_lastHasSavedLegacy = false;
    bool m_usingSavedLegacyPassword = false;
    bool m_autoTriggered = false;
    bool m_allowClose = false;
};
