#include "RoomDialog.h"
#include "ApplicationInstance.h"
#include "ClassBridgeTransport.h"
#include "LaunchUrl.h"
#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QSessionManager>
#include <QSettings>
#include <QSystemTrayIcon>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <shellapi.h>
#endif

namespace {
QString formatMegabytes(qint64 bytes) {
    return QString::number(static_cast<double>(bytes) / (1024.0 * 1024.0), 'f', 1) + QStringLiteral(" MB");
}
} // namespace

RoomDialog::RoomDialog(RustClient& client, bool teacher, QWidget* parent)
    : QDialog(parent), m_client(client), m_teacher(teacher) {
    const QString appTitle = teacher ? QStringLiteral("考拉熊电子教室-老师端") : QStringLiteral("考拉熊电子教室-学生端");
    setWindowTitle(appTitle);
    setWindowIcon(ClassBridgeTransport::brandIcon());
    resize(480, 540);
    if (!teacher && QSystemTrayIcon::isSystemTrayAvailable()) {
        QApplication::setQuitOnLastWindowClosed(false);
        setWindowFlags(Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint | Qt::WindowMinimizeButtonHint | Qt::WindowCloseButtonHint);
        m_tray = new QSystemTrayIcon(ClassBridgeTransport::brandIcon(), this);
        m_tray->setToolTip(QStringLiteral("考拉熊电子教室-学生端"));
        auto* menu = new QMenu(this);
        const auto restore = [this] { ApplicationInstance::showWindow(this); };
        menu->addAction(QStringLiteral("打开课堂窗口"), this, restore);
        menu->addAction(QStringLiteral("检查更新"), this, [this, restore] {
            restore();
            triggerCheckUpdate();
        });
        menu->addAction(QStringLiteral("退出登录"), this, [this] { submit({{"action", "logout"}}); });
        menu->addSeparator();
        menu->addAction(QStringLiteral("退出程序"), qApp, &QApplication::quit);
        m_tray->setContextMenu(menu);
        connect(m_tray, &QSystemTrayIcon::activated, this, [restore](QSystemTrayIcon::ActivationReason reason) {
            if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) restore();
        });
        connect(qApp, &QGuiApplication::commitDataRequest, this, [this](QSessionManager&) {
            m_allowClose = true;
            if (m_tray) m_tray->hide();
        });
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
            m_allowClose = true;
            if (m_tray) m_tray->hide();
        });
        m_tray->show();
    }

    auto* layout = new QVBoxLayout(this);
    auto* brandRow = new QHBoxLayout;
    brandRow->setSpacing(10);
    auto* brandLogo = new QLabel(this);
    brandLogo->setPixmap(ClassBridgeTransport::brandIcon().pixmap(28, 28));
    brandLogo->setFixedSize(28, 28);
    auto* brandTitle = new QLabel(appTitle, this);
    auto brandFont = brandTitle->font();
    brandFont.setBold(true);
    brandFont.setPointSize(brandFont.pointSize() + 2);
    brandTitle->setFont(brandFont);
    m_versionLabel = new QLabel(this);
    m_versionLabel->setStyleSheet(QStringLiteral("color: #666666;"));
    m_checkUpdateBtn = new QPushButton(QStringLiteral("检查更新"), this);
    m_checkUpdateBtn->setObjectName("check-update");
    m_checkUpdateBtn->setAutoDefault(false);
    m_checkUpdateBtn->setVisible(false);
    connect(m_checkUpdateBtn, &QPushButton::clicked, this, &RoomDialog::triggerCheckUpdate);
    brandRow->addWidget(brandLogo);
    brandRow->addWidget(brandTitle, 1);
    brandRow->addWidget(m_versionLabel);
    brandRow->addWidget(m_checkUpdateBtn);
    layout->addLayout(brandRow);

    // 在线更新横幅（发现新版本、下载进度、就绪重启安装、或手动检查结果）
    auto* updateFrame = new QFrame(this);
    updateFrame->setFrameShape(QFrame::StyledPanel);
    updateFrame->setObjectName("update-banner");
    auto* updateLayout = new QVBoxLayout(updateFrame);
    updateLayout->setContentsMargins(10, 8, 10, 8);
    updateLayout->setSpacing(6);
    m_updateTitle = new QLabel(updateFrame);
    m_updateTitle->setWordWrap(true);
    auto updateTitleFont = m_updateTitle->font();
    updateTitleFont.setBold(true);
    m_updateTitle->setFont(updateTitleFont);
    updateLayout->addWidget(m_updateTitle);
    m_updateNotes = new QLabel(updateFrame);
    m_updateNotes->setWordWrap(true);
    m_updateNotes->setVisible(false);
    updateLayout->addWidget(m_updateNotes);
    m_updateProgress = new QProgressBar(updateFrame);
    m_updateProgress->setRange(0, 100);
    m_updateProgress->setVisible(false);
    updateLayout->addWidget(m_updateProgress);
    auto* updateActions = new QHBoxLayout;
    m_updateActionBtn = new QPushButton(updateFrame);
    m_updateActionBtn->setObjectName("update-action");
    m_updateActionBtn->setAutoDefault(false);
    m_updateDismissBtn = new QPushButton(QStringLiteral("关闭"), updateFrame);
    m_updateDismissBtn->setAutoDefault(false);
    updateActions->addWidget(m_updateActionBtn);
    updateActions->addWidget(m_updateDismissBtn);
    updateActions->addStretch(1);
    updateLayout->addLayout(updateActions);
    updateFrame->setVisible(false);
    m_updateBanner = updateFrame;
    layout->addWidget(m_updateBanner);

    connect(m_updateActionBtn, &QPushButton::clicked, this, [this] {
        const auto state = m_client.snapshot();
        const auto update = state.value("update").toObject();
        const auto status = update.value("status").toString();
        if (status == QStringLiteral("ready")) {
            installDownloadedUpdate(update.value("installer_path").toString(), state.value("phase").toString());
        } else if (status == QStringLiteral("available")) {
            m_manualUpdateCheck = true;
            m_dismissedVersion.clear();
            m_updateBannerDismissed = false;
            submit({{"action", "download_update"}});
        } else if (status == QStringLiteral("error")) {
            triggerCheckUpdate();
        }
    });
    connect(m_updateDismissBtn, &QPushButton::clicked, this, [this] {
        const auto update = m_client.snapshot().value("update").toObject();
        const auto latest = update.value("latest_version").toString();
        const auto status = update.value("status").toString();
        if (!latest.isEmpty() && (status == QStringLiteral("available") || status == QStringLiteral("ready"))) {
            m_dismissedVersion = latest;
        }
        m_updateBannerDismissed = true;
        refresh();
    });

    m_room = new QLabel(QStringLiteral("请选择登录方式进入课堂"), this);
    m_room->setObjectName("room-code");
    layout->addWidget(m_room);

    m_account = new QLabel(this);
    layout->addWidget(m_account);

    m_status = new QLabel(this);
    m_status->setObjectName("room-status");
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    // 学生端网页一键唤起后的待确认入课面板（禁止未确认静默远控）
    auto* bannerFrame = new QFrame(this);
    bannerFrame->setFrameShape(QFrame::StyledPanel);
    auto* bannerLayout = new QVBoxLayout(bannerFrame);
    m_pendingLabel = new QLabel(bannerFrame);
    m_pendingLabel->setWordWrap(true);
    bannerLayout->addWidget(m_pendingLabel);
    auto* bannerActions = new QHBoxLayout;
    m_confirmJoinBtn = new QPushButton(QStringLiteral("确认加入并授权本节课堂"), bannerFrame);
    m_confirmJoinBtn->setAutoDefault(false);
    m_cancelJoinBtn = new QPushButton(QStringLiteral("取消"), bannerFrame);
    m_cancelJoinBtn->setAutoDefault(false);
    bannerActions->addWidget(m_confirmJoinBtn);
    bannerActions->addWidget(m_cancelJoinBtn);
    bannerLayout->addLayout(bannerActions);
    bannerFrame->setVisible(false);
    m_pendingBanner = bannerFrame;
    layout->addWidget(m_pendingBanner);

    connect(m_confirmJoinBtn, &QPushButton::clicked, this, [this] {
        if (m_pendingTicket.isEmpty() || m_pendingCourseId.isEmpty()) return;
        const auto ticket = m_pendingTicket;
        const auto cid = m_pendingCourseId;
        clearPendingLaunch();
        if (m_consent) m_consent->setChecked(true);
        m_autoTriggered = true;
        submit({{"action", "authenticate_ticket"}, {"ticket", ticket}, {"course_id", cid}});
    });
    connect(m_cancelJoinBtn, &QPushButton::clicked, this, [this] {
        clearPendingLaunch();
        refresh();
    });

    if (!teacher) {
        m_consent = new QCheckBox(QStringLiteral("同意课堂权限授权"), this);
        auto* details = new QLabel(
            QStringLiteral("登录后按课次入课，由该课次的授课教师查看屏幕、远程控制并使用教学功能。离课或退出后自动终止本次授权。"),
            this);
        details->setWordWrap(true);
        layout->addWidget(details);
        m_consent->setObjectName("classroom-consent");
        m_consent->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
        layout->addWidget(m_consent);
    }

    // 登录区域：同时支持旧版 OJ 账号密码与新版 KLXOI 统一登录选项卡切换
    m_authTabs = new QTabWidget(this);
    m_authTabs->setObjectName("auth-tabs");

    m_legacyPage = new QWidget(m_authTabs);
    auto* legacyLayout = new QVBoxLayout(m_legacyPage);
    legacyLayout->setContentsMargins(10, 10, 10, 10);
    m_loginForm = new QWidget(m_legacyPage);
    auto* form = new QFormLayout(m_loginForm);
    form->setContentsMargins(0, 0, 0, 0);
    m_login = new QLineEdit(m_loginForm);
    m_login->setObjectName("oj-login");
    m_login->setMaxLength(256);
    m_login->setAccessibleName(QStringLiteral("OJ 账号"));
    m_password = new QLineEdit(m_loginForm);
    m_password->setObjectName("oj-password");
    m_password->setEchoMode(QLineEdit::Password);
    m_password->setMaxLength(1024);
    m_password->setAccessibleName(QStringLiteral("OJ 密码"));
    form->addRow(QStringLiteral("OJ 账号"), m_login);
    form->addRow(QStringLiteral("密码"), m_password);
    legacyLayout->addWidget(m_loginForm);
    m_rememberLegacy = new QCheckBox(QStringLiteral("记住账号和密码"), m_legacyPage);
    m_rememberLegacy->setObjectName("remember-legacy");
    m_rememberLegacy->setChecked(!teacher);
    legacyLayout->addWidget(m_rememberLegacy);
    connect(m_login, &QLineEdit::textChanged, this, [this] { m_localError.clear(); });
    connect(m_password, &QLineEdit::textChanged, this, [this] { m_localError.clear(); });
    connect(m_login, &QLineEdit::textEdited, this, [this](const QString& text) {
        if (m_usingSavedLegacyPassword && text.trimmed() != m_prefilledLegacyLogin) {
            m_usingSavedLegacyPassword = false;
            m_password->setPlaceholderText(QString());
        }
    });
    connect(m_password, &QLineEdit::textEdited, this, [this] {
        m_usingSavedLegacyPassword = false;
        m_password->setPlaceholderText(QString());
    });
    if (m_consent) connect(m_consent, &QCheckBox::toggled, this, [this] { m_localError.clear(); });

    m_legacyLoginBtn = new QPushButton(QStringLiteral("登录并进入当前课堂"), m_legacyPage);
    m_legacyLoginBtn->setObjectName("room-legacy-login");
    legacyLayout->addWidget(m_legacyLoginBtn);
    legacyLayout->addStretch(1);
    connect(m_legacyLoginBtn, &QPushButton::clicked, this, [this] {
        const QString loginText = m_login->text().trimmed();
        if (loginText.isEmpty()) {
            m_localError = QStringLiteral("请输入 OJ 账号");
            m_status->setText(m_localError);
            m_login->setFocus();
            return;
        }
        const bool useSaved =
            m_usingSavedLegacyPassword && m_password->text().isEmpty() && loginText == m_prefilledLegacyLogin;
        if (!useSaved && m_password->text().isEmpty()) {
            m_localError = QStringLiteral("请输入密码");
            m_status->setText(m_localError);
            m_password->setFocus();
            return;
        }
        if (m_consent && !m_consent->isChecked()) {
            m_localError = QStringLiteral("请先勾选“同意课堂权限授权”");
            m_status->setText(m_localError);
            m_consent->setFocus();
            return;
        }
        m_autoTriggered = false;
        const bool remember = m_rememberLegacy->isChecked();
        if (useSaved) {
            submit({{"action", "login"}, {"login", loginText}, {"use_saved_password", true}, {"remember", remember}});
        } else {
            submit({{"action", "login"}, {"login", loginText}, {"password", m_password->text()}, {"remember", remember}});
        }
    });
    connect(m_login, &QLineEdit::returnPressed, this, [this] {
        if (m_usingSavedLegacyPassword || !m_password->text().isEmpty()) {
            m_legacyLoginBtn->click();
        } else {
            m_password->setFocus();
        }
    });
    connect(m_password, &QLineEdit::returnPressed, m_legacyLoginBtn, &QPushButton::click);

    m_oidcPage = new QWidget(m_authTabs);
    auto* oidcLayout = new QVBoxLayout(m_oidcPage);
    oidcLayout->setContentsMargins(10, 10, 10, 10);
    auto* oidcHint = new QLabel(
        QStringLiteral("支持通过浏览器授权登录新版 KLXOI 平台，或直接从新版 KLXOI 网页课堂页面点击一键唤起。"),
        m_oidcPage);
    oidcHint->setWordWrap(true);
    oidcLayout->addWidget(oidcHint);

    m_start = new QPushButton(QStringLiteral("使用 KLXOI 账号登录"), m_oidcPage);
    m_start->setObjectName("room-start");
    m_start->setAutoDefault(false);
    oidcLayout->addWidget(m_start);
    connect(m_start, &QPushButton::clicked, this, [this] {
        const auto state = m_client.snapshot();
        if (state.value("sso_pending").toBool()) {
            submit({{"action", "cancel_sso"}});
            return;
        }
        if (m_consent && !m_consent->isChecked()) {
            m_localError = QStringLiteral("请先勾选“同意课堂权限授权”");
            m_status->setText(m_localError);
            m_consent->setFocus();
            return;
        }
        m_autoTriggered = false;
        submit({{"action", "start_sso"}});
    });

    m_restore = new QPushButton(QStringLiteral("一键继续上次登录"), m_oidcPage);
    m_restore->setAutoDefault(false);
    oidcLayout->addWidget(m_restore);
    connect(m_restore, &QPushButton::clicked, this, [this] {
        if (m_consent && !m_consent->isChecked()) {
            m_localError = QStringLiteral("请先勾选“同意课堂权限授权”");
            m_status->setText(m_localError);
            m_consent->setFocus();
            return;
        }
        m_autoTriggered = false;
        submit({{"action", "restore_sso"}});
    });

    m_authUrlLabel = new QLabel(m_oidcPage);
    m_authUrlLabel->setWordWrap(true);
    m_authUrlLabel->setOpenExternalLinks(true);
    m_authUrlLabel->setTextInteractionFlags(Qt::TextBrowserInteraction);
    m_authUrlLabel->setVisible(false);
    oidcLayout->addWidget(m_authUrlLabel);
    oidcLayout->addStretch(1);

    m_authTabs->addTab(m_legacyPage, QStringLiteral("旧版 OJ 账号登录"));
    m_authTabs->addTab(m_oidcPage, QStringLiteral("KLXOI 统一登录"));
    {
        QSettings settings(QStringLiteral("KoalaTeaching"), teacher ? QStringLiteral("TeacherUI") : QStringLiteral("StudentUI"));
        const int savedTab = qBound(0, settings.value(QStringLiteral("auth/preferred_tab"), 0).toInt(), 1);
        m_authTabs->setCurrentIndex(savedTab);
    }
    connect(m_authTabs, &QTabWidget::currentChanged, this, [this, teacher](int index) {
        if (m_syncingAuthTabs) return;
        m_localError.clear();
        QSettings settings(QStringLiteral("KoalaTeaching"), teacher ? QStringLiteral("TeacherUI") : QStringLiteral("StudentUI"));
        settings.setValue(QStringLiteral("auth/preferred_tab"), qBound(0, index, 1));
        refresh();
    });
    layout->addWidget(m_authTabs);

    m_courses = new QComboBox(this);
    m_courses->setAccessibleName(QStringLiteral("课堂课次"));
    layout->addWidget(m_courses);
    connect(m_courses, &QComboBox::currentIndexChanged, this, [this] {
        QTimer::singleShot(0, this, [this] { refresh(); });
    });

    m_select = new QPushButton(QStringLiteral("进入选中课次"), this);
    m_select->setAutoDefault(false);
    layout->addWidget(m_select);
    connect(m_select, &QPushButton::clicked, this, [this] {
        submit({{"action", "select_course"}, {"course_id", m_courses->currentData().toString()}});
    });

    m_reopen = new QPushButton(QStringLiteral("重新开启选中课堂"), this);
    m_reopen->setAutoDefault(false);
    layout->addWidget(m_reopen);
    connect(m_reopen, &QPushButton::clicked, this, [this] {
        submit({{"action", "reopen_course"}, {"course_id", m_courses->currentData().toString()}});
    });

    m_members = new QListWidget(this);
    layout->addWidget(m_members);
    m_members->setVisible(teacher);

    m_stop = new QPushButton(QStringLiteral("结束本节课堂"), this);
    m_stop->setObjectName("room-stop");
    m_stop->setAutoDefault(false);
    layout->addWidget(m_stop);
    connect(m_stop, &QPushButton::clicked, this, [this] {
        submit({{"action", "close_course"}});
    });

    m_logout = new QPushButton(QStringLiteral("退出登录"), this);
    m_logout->setAutoDefault(false);
    layout->addWidget(m_logout);
    connect(m_logout, &QPushButton::clicked, this, [this] {
        submit({{"action", "logout"}});
    });

    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &RoomDialog::refresh);
    timer->start(300);
    refresh();
}

void RoomDialog::triggerCheckUpdate() {
    m_manualUpdateCheck = true;
    m_updateBannerDismissed = false;
    m_dismissedVersion.clear();
    submit({{"action", "check_update"}});
}

void RoomDialog::startAutoRestoreSso() {
    m_autoTriggered = true;
    submit({{"action", "restore_sso"}});
}

void RoomDialog::installDownloadedUpdate(const QString& installerPath, const QString& phase) {
    if (installerPath.trimmed().isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("安装更新"), QStringLiteral("找不到已下载的安装包，请重新检查更新。"));
        return;
    }
    if (phase == QStringLiteral("open") || phase == QStringLiteral("joined")) {
        const auto choice = QMessageBox::question(
            this,
            QStringLiteral("确认安装更新"),
            QStringLiteral("安装更新前将先退出当前课堂并关闭程序，安装完成后会自动重新打开。是否立即继续？"),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::Yes);
        if (choice != QMessageBox::Yes) return;
    }

#ifdef Q_OS_WIN
    const QString nativePath = QDir::toNativeSeparators(installerPath);
    const HINSTANCE res = ShellExecuteW(
        nullptr,
        L"runas",
        reinterpret_cast<LPCWSTR>(nativePath.utf16()),
        L"/AUTOSTART",
        nullptr,
        SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(res) > 32) {
        m_client.command({{"action", "disconnect"}});
        m_allowClose = true;
        if (m_tray) m_tray->hide();
        QApplication::quit();
    } else {
        QMessageBox::warning(
            this,
            QStringLiteral("无法启动安装程序"),
            QStringLiteral("未能获得管理员授权或安装程序启动失败（错误码 %1），您可稍后重试或手动运行：\n%2")
                .arg(reinterpret_cast<qintptr>(res))
                .arg(nativePath));
    }
#else
    QMessageBox::information(
        this,
        QStringLiteral("安装更新"),
        QStringLiteral("仅支持在 Windows 端自动拉起安装包，已下载路径：\n%1").arg(installerPath));
#endif
}

void RoomDialog::clearPendingLaunch() {
    m_pendingTicket.clear();
    m_pendingCourseId.clear();
    m_pendingTitle.clear();
    if (m_pendingBanner) m_pendingBanner->setVisible(false);
}

void RoomDialog::handleLaunchUrl(const QString& rawUrl) {
    const auto parsed = parseLaunchUrl(rawUrl, m_teacher);
    if (!parsed.valid) {
        m_localError = QStringLiteral("无效的课堂唤起链接，请从 KLXOI 网页重新点击进入");
        m_status->setText(m_localError);
        ApplicationInstance::showWindow(this);
        return;
    }
    m_localError.clear();
    if (m_authTabs && m_authTabs->tabBar()->isVisible()) {
        m_syncingAuthTabs = true;
        m_authTabs->setCurrentIndex(1);
        m_syncingAuthTabs = false;
    }
    if (m_teacher) {
        clearPendingLaunch();
        m_autoTriggered = true;
        submit({{"action", "authenticate_ticket"}, {"ticket", parsed.ticket}, {"course_id", parsed.courseId}});
        return;
    }
    m_pendingTicket = parsed.ticket;
    m_pendingCourseId = parsed.courseId;
    m_pendingTitle = parsed.title.isEmpty() ? QStringLiteral("当前选定课次") : parsed.title;
    m_pendingLabel->setText(QStringLiteral(
        "网页请求加入课堂：【%1】\n"
        "加入后，授课教师可在课堂期间查看您的屏幕、使用教学工具或发起远程辅导；点击取消或结束课堂后授权立即结束。")
        .arg(m_pendingTitle));
    m_pendingBanner->setVisible(true);
    ApplicationInstance::showWindow(this);
    refresh();
}

void RoomDialog::submit(const QJsonObject& command) {
    m_localError.clear();
    if (!m_client.command(command)) {
        m_localError = m_client.error();
        m_status->setText(m_localError);
    } else refresh();
}

void RoomDialog::refresh() {
    const auto state = m_client.snapshot();
    setProperty("teaching-snapshot", state);
    const auto phase = state.value("phase").toString();
    const auto errMsg = state.value("error").toString();
    const auto user = state.value("user").toObject();
    const bool authenticated = !user.value("id").toString().isEmpty();
    const bool legacyEnabled = state.value("legacy_login_enabled").toBool(true);
    const bool oidcEnabled = !state.value("oidc_issuer").toString().isEmpty();
    const bool bothAuth = legacyEnabled && oidcEnabled;
    const bool ssoPending = state.value("sso_pending").toBool();
    const bool hasSaved = state.value("has_saved_session").toBool();
    const auto authUrl = state.value("sso_auth_url").toString();
    const bool busy = phase == "authenticating" || phase == "connecting";
    const auto course = state.value("course").toObject();
    const bool joined = !course.value("id").toString().isEmpty();

    const auto appVersion = state.value("app_version").toString();
    const auto updateUrl = state.value("update_url").toString();
    m_versionLabel->setText(appVersion.isEmpty() ? QString() : QStringLiteral("v%1").arg(appVersion));
    m_checkUpdateBtn->setVisible(!updateUrl.isEmpty());

    const auto update = state.value("update").toObject();
    const auto updateStatus = update.value("status").toString();
    const auto latestVer = update.value("latest_version").toString();
    const auto updateNotes = update.value("release_notes").toString();
    const qint64 downloadedBytes = static_cast<qint64>(update.value("downloaded_bytes").toDouble());
    const qint64 totalBytes = static_cast<qint64>(update.value("total_bytes").toDouble());
    const auto updateErr = update.value("error").toString();

    if (updateStatus != m_lastUpdateStatus && updateStatus == QStringLiteral("available")) {
        m_updateBannerDismissed = false;
        if (!m_teacher && m_tray && !latestVer.isEmpty() && m_notifiedVersion != latestVer) {
            m_notifiedVersion = latestVer;
            m_tray->showMessage(
                QStringLiteral("发现考拉熊电子教室新版本 v%1").arg(latestVer),
                QStringLiteral("点击托盘图标可下载并安装更新"),
                QSystemTrayIcon::Information,
                6000);
        }
    }
    m_lastUpdateStatus = updateStatus;
    m_checkUpdateBtn->setEnabled(updateStatus != QStringLiteral("checking") && updateStatus != QStringLiteral("downloading"));

    bool showBanner = false;
    if (updateStatus == QStringLiteral("checking")) {
        showBanner = m_manualUpdateCheck;
        m_updateTitle->setText(QStringLiteral("正在检查新版本…"));
        m_updateNotes->setVisible(false);
        m_updateProgress->setVisible(false);
        m_updateActionBtn->setVisible(false);
        m_updateDismissBtn->setVisible(false);
    } else if (updateStatus == QStringLiteral("up_to_date")) {
        showBanner = m_manualUpdateCheck && !m_updateBannerDismissed;
        m_updateTitle->setText(QStringLiteral("当前已是最新版本（v%1）").arg(appVersion));
        m_updateNotes->setVisible(false);
        m_updateProgress->setVisible(false);
        m_updateActionBtn->setVisible(false);
        m_updateDismissBtn->setText(QStringLiteral("关闭"));
        m_updateDismissBtn->setVisible(true);
    } else if (updateStatus == QStringLiteral("available")) {
        showBanner = m_dismissedVersion != latestVer && !m_updateBannerDismissed;
        const QString sizeText = totalBytes > 0 ? QStringLiteral("（%1）").arg(formatMegabytes(totalBytes)) : QString();
        m_updateTitle->setText(QStringLiteral("发现新版本 v%1%2").arg(latestVer, sizeText));
        m_updateNotes->setText(updateNotes);
        m_updateNotes->setVisible(!updateNotes.isEmpty());
        m_updateProgress->setVisible(false);
        m_updateActionBtn->setText(QStringLiteral("立即更新"));
        m_updateActionBtn->setVisible(true);
        m_updateDismissBtn->setText(QStringLiteral("暂不更新"));
        m_updateDismissBtn->setVisible(true);
    } else if (updateStatus == QStringLiteral("downloading")) {
        showBanner = true;
        const int pct = totalBytes > 0 ? qBound(0, static_cast<int>((downloadedBytes * 100) / totalBytes), 100) : 0;
        const QString progText = totalBytes > 0
            ? QStringLiteral("（%1 / %2）").arg(formatMegabytes(downloadedBytes), formatMegabytes(totalBytes))
            : QString();
        m_updateTitle->setText(QStringLiteral("正在下载更新 v%1 %2").arg(latestVer, progText));
        m_updateNotes->setText(updateNotes);
        m_updateNotes->setVisible(!updateNotes.isEmpty());
        m_updateProgress->setValue(pct);
        m_updateProgress->setVisible(true);
        m_updateActionBtn->setVisible(false);
        m_updateDismissBtn->setVisible(false);
    } else if (updateStatus == QStringLiteral("ready")) {
        showBanner = m_dismissedVersion != latestVer && !m_updateBannerDismissed;
        m_updateTitle->setText(QStringLiteral("新版本 v%1 已下载并校验完成").arg(latestVer));
        m_updateNotes->setText(updateNotes);
        m_updateNotes->setVisible(!updateNotes.isEmpty());
        m_updateProgress->setValue(100);
        m_updateProgress->setVisible(true);
        m_updateActionBtn->setText(QStringLiteral("立即安装并重启"));
        m_updateActionBtn->setVisible(true);
        m_updateDismissBtn->setText(QStringLiteral("稍后安装"));
        m_updateDismissBtn->setVisible(true);
    } else if (updateStatus == QStringLiteral("error")) {
        showBanner = m_manualUpdateCheck && !m_updateBannerDismissed;
        m_updateTitle->setText(QStringLiteral("更新失败：%1").arg(updateErr));
        m_updateNotes->setVisible(false);
        m_updateProgress->setVisible(false);
        m_updateActionBtn->setText(QStringLiteral("重试"));
        m_updateActionBtn->setVisible(true);
        m_updateDismissBtn->setText(QStringLiteral("关闭"));
        m_updateDismissBtn->setVisible(true);
    }
    m_updateBanner->setVisible(showBanner);

    const bool hasSavedLegacy = state.value("has_saved_legacy_credentials").toBool();
    const QString savedLegacyLogin = state.value("saved_legacy_login").toString();
    const auto applySavedLegacyPrefill = [this, &savedLegacyLogin] {
        m_login->setText(savedLegacyLogin);
        m_password->clear();
        m_password->setPlaceholderText(QStringLiteral("已保存密码（直接点击登录，或输入新密码）"));
        m_usingSavedLegacyPassword = true;
        m_prefilledLegacyLogin = savedLegacyLogin;
        m_rememberLegacy->setChecked(true);
    };
    if (!m_legacyCredInitialized) {
        m_legacyCredInitialized = true;
        m_lastHasSavedLegacy = hasSavedLegacy;
        if (hasSavedLegacy && !savedLegacyLogin.isEmpty()) {
            applySavedLegacyPrefill();
        } else {
            m_rememberLegacy->setChecked(!m_teacher);
        }
    }

    if (authenticated) m_localError.clear();
    if (authenticated && !m_wasAuthenticated) {
        m_password->clear();
        if (hasSavedLegacy && !savedLegacyLogin.isEmpty()) {
            applySavedLegacyPrefill();
        } else {
            m_password->setPlaceholderText(QString());
            m_usingSavedLegacyPassword = false;
            m_prefilledLegacyLogin.clear();
        }
    }
    const bool loggedOutNow = !authenticated && m_wasAuthenticated;
    if (m_lastHasSavedLegacy && !hasSavedLegacy) {
        m_usingSavedLegacyPassword = false;
        m_prefilledLegacyLogin.clear();
        m_password->clear();
        m_password->setPlaceholderText(QString());
    }
    if (loggedOutNow && !hasSavedLegacy) {
        m_rememberLegacy->setChecked(!m_teacher);
    }
    m_lastHasSavedLegacy = hasSavedLegacy;
    m_wasAuthenticated = authenticated;

    if (m_autoTriggered && !busy && !authenticated && !errMsg.isEmpty() && !isVisible()) {
        m_autoTriggered = false;
        ApplicationInstance::showWindow(this);
    }

    if (joined) {
        m_room->setText(course.value("title").toString());
    } else if (authenticated) {
        m_room->setText(QStringLiteral("等待当前课次"));
    } else if (bothAuth) {
        m_room->setText(QStringLiteral("请选择登录方式进入课堂"));
    } else if (oidcEnabled) {
        m_room->setText(QStringLiteral("请通过 KLXOI 统一登录"));
    } else {
        m_room->setText(QStringLiteral("请使用 OJ 账号登录"));
    }
    m_account->setText(authenticated
        ? QStringLiteral("%1（%2）").arg(user.value("nickname").toString(), user.value("name").toString())
        : QString());

    m_authTabs->setVisible(!authenticated);
    m_authTabs->tabBar()->setVisible(bothAuth);
    m_syncingAuthTabs = true;
    if (!bothAuth) {
        m_authTabs->setCurrentIndex(legacyEnabled ? 0 : 1);
    } else if (ssoPending) {
        m_authTabs->setCurrentIndex(1);
    }
    m_syncingAuthTabs = false;

    const bool onOidcTab = m_authTabs->currentIndex() == 1;
    QString status;
    if (!errMsg.isEmpty()) status = errMsg;
    else if (!m_localError.isEmpty()) status = m_localError;
    else if (ssoPending) status = QStringLiteral("已在浏览器中打开 KLXOI 登录页，请完成授权后自动返回…");
    else if (busy) status = QStringLiteral("正在连接课堂，请稍候…");
    else if (phase == "open") status = QStringLiteral("已进入课堂，学生将自动汇合；课次到点不会自动断开");
    else if (phase == "joined") status = QStringLiteral("已进入课堂，本次教师授权生效");
    else if (authenticated) status = joined ? QStringLiteral("已进入课次，等待教师上线")
        : QStringLiteral("当前没有唯一的上课课次；新课开始时将自动进入，也可从下方手动选择");
    else if (onOidcTab) status = QStringLiteral("支持在浏览器中一键登录 KLXOI，或从网页课次页面直接点击唤起");
    else status = QStringLiteral("请输入旧版 OJ 账号和密码登录课堂");
    m_status->setText(status);

    m_loginForm->setVisible(!authenticated && legacyEnabled);
    m_loginForm->setEnabled(m_client.valid() && !busy);
    m_rememberLegacy->setVisible(!authenticated && legacyEnabled);
    m_rememberLegacy->setEnabled(m_client.valid() && !busy);
    m_legacyLoginBtn->setVisible(!authenticated && legacyEnabled);
    m_legacyLoginBtn->setEnabled(m_client.valid() && !busy);

    m_start->setVisible(!authenticated && oidcEnabled);
    m_start->setEnabled(m_client.valid() && (!busy || ssoPending));
    m_start->setText(ssoPending ? QStringLiteral("取消浏览器登录") : QStringLiteral("使用 KLXOI 账号登录"));

    m_restore->setVisible(!authenticated && oidcEnabled && !ssoPending && hasSaved);
    m_restore->setEnabled(!busy && m_client.valid());

    if (!authenticated && oidcEnabled && ssoPending && !authUrl.isEmpty()) {
        m_authUrlLabel->setText(QStringLiteral("浏览器未自动弹出？<a href=\"%1\">点此在浏览器完成登录</a>").arg(authUrl.toHtmlEscaped()));
        m_authUrlLabel->setVisible(true);
    } else {
        m_authUrlLabel->setVisible(false);
    }

    if (m_consent) {
        m_consent->setVisible(!authenticated && m_pendingTicket.isEmpty());
        m_consent->setEnabled(!busy);
    }

    const auto coursesArray = state.value("courses").toArray();
    const bool popupOpen = m_courses->view() && m_courses->view()->isVisible();
    if (coursesArray != m_lastCourses && !popupOpen) {
        m_lastCourses = coursesArray;
        const auto selected = m_courses->currentData().toString();
        m_courses->blockSignals(true);
        m_courses->clear();
        for (const auto& value : coursesArray) {
            const auto item = value.toObject();
            m_courses->addItem(item.value("title").toString()
                + (item.value("state") == "closed" ? QStringLiteral("（已结束）") : QString()),
                item.value("id").toString());
            m_courses->setItemData(m_courses->count() - 1, item, Qt::UserRole + 1);
        }
        if (const auto index = m_courses->findData(selected); index >= 0) m_courses->setCurrentIndex(index);
        m_courses->blockSignals(false);
    }

    m_courses->setVisible(authenticated);
    m_select->setVisible(authenticated);
    const auto selectedCourse = m_courses->currentData(Qt::UserRole + 1).toJsonObject();
    m_select->setEnabled(m_courses->count() > 0 && !busy && selectedCourse.value("state") != "closed");
    m_reopen->setVisible(authenticated && m_teacher);
    m_reopen->setEnabled(selectedCourse.value("state") == "closed" && selectedCourse.value("canClose").toBool());
    m_stop->setVisible(authenticated && m_teacher);
    m_stop->setEnabled(joined && course.value("canClose").toBool());
    m_logout->setVisible(authenticated);
    m_logout->setEnabled(!busy);

    const auto membersArray = state.value("members").toArray();
    if (membersArray != m_lastMembers) {
        m_lastMembers = membersArray;
        m_members->clear();
        for (const auto& value : membersArray) {
            const auto member = value.toObject();
            m_members->addItem(member.value("nickname").toString()
                + (member.value("online").toBool(true) ? QString() : QStringLiteral("（离线）")));
        }
    }
}

void RoomDialog::closeEvent(QCloseEvent* event) {
    if (m_tray && m_tray->isVisible() && !m_allowClose && !QCoreApplication::closingDown()) {
        hide();
        event->ignore();
    } else QDialog::closeEvent(event);
}

void RoomDialog::reject() {
    if (m_tray && m_tray->isVisible() && !m_allowClose && !QCoreApplication::closingDown()) hide();
    else QDialog::reject();
}
