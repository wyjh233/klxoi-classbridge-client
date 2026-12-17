# 使用同版本教师界面，在连接建立和功能目标分发处接入 ClassBridge。
set(master_source "${VEYON_SOURCE_DIR}/master/src")
file(GLOB master_sources "${master_source}/*.cpp" "${master_source}/*.h" "${master_source}/*.ui")
foreach(source main MainWindow MainToolBar ComputerMonitoringView ComputerMonitoringWidget ComputerControlListModel ComputerManager VeyonMaster NetworkObjectFilterProxyModel CheckableItemProxyModel SlideshowModel SpotlightModel)
    file(READ "${master_source}/${source}.cpp" implementation)
    if(source STREQUAL "main")
        string(REPLACE "QApplication app( argc, argv );"
            "QApplication app( argc, argv );\n    app.setApplicationDisplayName(QStringLiteral(\"考拉熊电子教室-老师端\"));\n    app.setWindowIcon(ClassBridgeTransport::brandIcon());" implementation "${implementation}")
        string(REPLACE "QStringLiteral(\":/master/splash.png\")"
            "QStringLiteral(\":/koala/splash-teacher.png\")" implementation "${implementation}")
        string(REPLACE "MainWindow::initAuthentication()" "ClassBridgeTransport::initializeAuthentication()" implementation "${implementation}")
    elseif(source STREQUAL "MainWindow")
        string(REPLACE "ui->setupUi( this );"
            "ui->setupUi( this );\n    setWindowTitle(QStringLiteral(\"考拉熊电子教室-老师端\"));\n    setWindowIcon(ClassBridgeTransport::brandIcon());" implementation "${implementation}")
        string(REPLACE "btn->setObjectName( feature.name() );"
            "btn->setObjectName( feature.name() );\n        ClassBridgeFeaturePolicy::bindControl(btn, feature, ui->computerMonitoringWidget->model(), [this] { return m_master.filteredComputerControlInterfaces(); });" implementation "${implementation}")
        string(REPLACE "action->setObjectName( subFeature.uid().toString() );"
            "action->setObjectName( subFeature.uid().toString() );\n        ClassBridgeFeaturePolicy::bindControl(action, subFeature, ui->computerMonitoringWidget->model(), [this] { return m_master.filteredComputerControlInterfaces(); });" implementation "${implementation}")
        # 两个连接入口共用一列，按钮采用小图标加文字，避免增加整条工具栏的高度。
        string(REPLACE "btn->addTo( ui->toolBar );" [=[
        if (feature.name() == QStringLiteral("ClassBridgeRoom") ||
            feature.name() == QStringLiteral("ClassBridgeLanAuthentication"))
        {
            auto* column = ui->toolBar->findChild<QWidget*>(QStringLiteral("classBridgeConnectionColumn"), Qt::FindDirectChildrenOnly);
            if (!column)
            {
                column = new QWidget(ui->toolBar);
                column->setObjectName(QStringLiteral("classBridgeConnectionColumn"));
                auto* layout = new QVBoxLayout(column);
                layout->setContentsMargins(0, 0, 0, 0);
                layout->setSpacing(0);
                ui->toolBar->addWidget(column);
            }
            btn->setIconSize(QSize(16, 16));
            btn->setToolButtonStyle(ToolButton::iconOnlyMode() ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon);
            btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
            auto* layout = qobject_cast<QVBoxLayout*>(column->layout());
            layout->insertWidget(feature.name() == QStringLiteral("ClassBridgeRoom") ? 0 : 1, btn);
        }
        else
        {
            btn->addTo(ui->toolBar);
        }
]=] implementation "${implementation}")
        string(PREPEND implementation "#include <QVBoxLayout>\n#include \"ClassBridgeFeaturePolicy.h\"\n")
    elseif(source STREQUAL "MainToolBar")
        string(REPLACE "ToolButton::setIconOnlyMode( m_mainWindow, newToolButtonIconMode );" [=[
    ToolButton::setIconOnlyMode(m_mainWindow, newToolButtonIconMode);
    const auto column = findChild<QWidget*>(QStringLiteral("classBridgeConnectionColumn"), Qt::FindDirectChildrenOnly);
    if (column)
    {
        for (auto* button : column->findChildren<ToolButton*>())
            button->setToolButtonStyle(newToolButtonIconMode ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon);
    }
]=] implementation "${implementation}")
    elseif(source STREQUAL "ComputerMonitoringView")
        string(REPLACE "\tconst auto alreadyActive = feature.testFlag( Feature::Flag::Mode ) &&"
            "    computerControlInterfaces = ClassBridgeFeaturePolicy::targets(feature, computerControlInterfaces);\n    if (!ClassBridgeFeaturePolicy::available(feature, computerControlInterfaces)) return;\n\tconst auto alreadyActive = feature.testFlag( Feature::Flag::Mode ) &&" implementation "${implementation}")
        string(PREPEND implementation "#include \"ClassBridgeFeaturePolicy.h\"\n")
    elseif(source STREQUAL "ComputerMonitoringWidget")
        string(REPLACE "m_featureMenu->addAction(QIcon(feature.iconUrl()),"
            "auto* action = m_featureMenu->addAction(QIcon(feature.iconUrl())," implementation "${implementation}")
        string(REPLACE "this, [=, this] () { runFeature(feature); });"
            "this, [=, this] () { runFeature(feature); });\n    ClassBridgeFeaturePolicy::updateControl(action, feature, ClassBridgeFeaturePolicy::selectedOrAll(*master()));" implementation "${implementation}")
        string(REPLACE "auto menu = m_featureMenu->addMenu( QIcon( parentFeature.iconUrl() ), label );"
            "auto menu = m_featureMenu->addMenu( QIcon( parentFeature.iconUrl() ), label );\n    ClassBridgeFeaturePolicy::updateControl(menu->menuAction(), parentFeature, ClassBridgeFeaturePolicy::selectedOrAll(*master()));" implementation "${implementation}")
        string(REPLACE "menu->addAction(QIcon(subFeature.iconUrl()),"
            "auto* action = menu->addAction(QIcon(subFeature.iconUrl())," implementation "${implementation}")
        string(REPLACE "\t\t);\n\t}\n}\n\n\n\nvoid ComputerMonitoringWidget::runDoubleClickFeature"
            "\t\t);\n        ClassBridgeFeaturePolicy::updateControl(action, subFeature, ClassBridgeFeaturePolicy::selectedOrAll(*master()));\n\t}\n}\n\n\n\nvoid ComputerMonitoringWidget::runDoubleClickFeature" implementation "${implementation}")
        string(PREPEND implementation "#include \"ClassBridgeFeaturePolicy.h\"\n")
    elseif(source STREQUAL "ComputerControlListModel")
        string(REPLACE "void qt_blurImage(QImage& blurImage, qreal radius, bool quality, int transposed);" "" implementation "${implementation}")
        string(REPLACE "qt_blurImage(image, std::max(10, controlInterface->scaledFramebufferSize().width() / 64), false, 0);"
            "ClassBridgeMonitoring::blur(image, std::max(10, controlInterface->scaledFramebufferSize().width() / 64));" implementation "${implementation}")
        string(PREPEND implementation "#include \"ClassBridgeMonitoring.h\"\n")
        string(REPLACE "controlInterface->start( computerScreenSize(), ComputerControlInterface::UpdateMode::Monitoring );"
            "ClassBridgeTransport::startConnection(controlInterface, computerScreenSize(), ComputerControlInterface::UpdateMode::Monitoring);" implementation "${implementation}")
    elseif(source STREQUAL "ComputerManager")
        string(REPLACE "m_computerTreeModel->loadStates( checkedNetworkObjects );"
            "if (ClassBridgeTransport::enabled() && !checkedNetworkObjects.contains(ClassBridgeDirectory::RoomLocation.toString()))\n        checkedNetworkObjects.append(ClassBridgeDirectory::RoomLocation.toString());\n    m_computerTreeModel->loadStates( checkedNetworkObjects );" implementation "${implementation}")
        string(PREPEND implementation "#include \"ClassBridgeDirectory.h\"\n")
    elseif(source STREQUAL "VeyonMaster")
        string(REPLACE "VeyonCore::config().veyonServerPort() + VeyonCore::sessionId()" "ClassBridgeTransport::localServerPort()" implementation "${implementation}")
        string(REPLACE "m_localSessionControlInterface.start({}, ComputerControlInterface::UpdateMode::Disabled);"
            "ClassBridgeTransport::startConnection(&m_localSessionControlInterface, {}, ComputerControlInterface::UpdateMode::Disabled, true);" implementation "${implementation}")
        string(REPLACE "const auto computerControlInterfaces = filteredComputerControlInterfaces();"
            "const auto computerControlInterfaces = ClassBridgeFeaturePolicy::targets(feature, filteredComputerControlInterfaces());\n    if (!ClassBridgeFeaturePolicy::available(feature, computerControlInterfaces)) return;" implementation "${implementation}")
        string(PREPEND implementation "#include \"ClassBridgeFeaturePolicy.h\"\n")
    elseif(source STREQUAL "NetworkObjectFilterProxyModel")
        # 局域网的地点/本机隐藏条件不应过滤掉公网房间及其回环地址。
        string(REPLACE "bool NetworkObjectFilterProxyModel::filterAcceptsRowRecursive(const QModelIndex& index) const\n{"
            "bool NetworkObjectFilterProxyModel::filterAcceptsRowRecursive(const QModelIndex& index) const\n{\n    if (ClassBridgeTransport::enabled()) {\n        const auto uid = sourceModel()->data(index, NetworkObjectModel::UidRole).toUuid();\n        const auto parentUid = sourceModel()->data(index.parent(), NetworkObjectModel::UidRole).toUuid();\n        if (uid == ClassBridgeDirectory::RoomLocation)\n            return !m_excludeEmptyGroups || sourceModel()->rowCount(index) > 0;\n        if (parentUid == ClassBridgeDirectory::RoomLocation) return !m_excludeComputers;\n    }" implementation "${implementation}")
        string(PREPEND implementation "#include \"ClassBridgeDirectory.h\"\n")
    elseif(source STREQUAL "CheckableItemProxyModel")
        # 房间成员会动态出现，初始选中房间时也选中已经加载的成员。
        string(REPLACE "void CheckableItemProxyModel::updateNewRows(const QModelIndex &parent, int first, int last)\n{"
            "void CheckableItemProxyModel::updateNewRows(const QModelIndex &parent, int first, int last)\n{\n    if (ClassBridgeTransport::enabled() && !parent.isValid()) {\n        for (int row = first; row <= last; ++row) {\n            const auto child = index(row, 0);\n            if (indexToUuid(child) == ClassBridgeDirectory::RoomLocation &&\n                m_checkStates.value(ClassBridgeDirectory::RoomLocation) == Qt::Checked)\n                setChildData(child, Qt::Checked);\n        }\n    }" implementation "${implementation}")
        string(REPLACE "\tendResetModel();\n}\n\n\n\nQUuid CheckableItemProxyModel::indexToUuid"
            "    if (ClassBridgeTransport::enabled() && m_checkStates.value(ClassBridgeDirectory::RoomLocation) == Qt::Checked) {\n        const auto locations = match(index(0, 0), m_uidRole, ClassBridgeDirectory::RoomLocation, 1, Qt::MatchExactly | Qt::MatchRecursive);\n        if (!locations.isEmpty()) setChildData(locations.first(), Qt::Checked);\n    }\n\tendResetModel();\n}\n\n\n\nQUuid CheckableItemProxyModel::indexToUuid" implementation "${implementation}")
        string(PREPEND implementation "#include \"ClassBridgeDirectory.h\"\n")
    endif()
    string(REPLACE "controlInterface->state()" "ClassBridgeTransport::state(controlInterface)" implementation "${implementation}")
    string(REPLACE "computerControlInterface->state()" "ClassBridgeTransport::state(computerControlInterface)" implementation "${implementation}")
    string(REPLACE "controlInterface->scaledFramebuffer()" "ClassBridgeTransport::framebuffer(controlInterface, true)" implementation "${implementation}")
    string(REPLACE "controlInterface->framebuffer()" "ClassBridgeTransport::framebuffer(controlInterface)" implementation "${implementation}")
    string(REPLACE "controlInterface->screenSize()" "ClassBridgeTransport::screenSize(controlInterface)" implementation "${implementation}")
    string(REPLACE "m_currentControlInterface->state()" "ClassBridgeTransport::state(m_currentControlInterface)" implementation "${implementation}")
    string(REPLACE "m_currentControlInterface->hasValidFramebuffer()" "!ClassBridgeTransport::framebuffer(m_currentControlInterface).isNull()" implementation "${implementation}")
    string(REPLACE "Veyon Master" "考拉熊电子教室-老师端" implementation "${implementation}")
    set(adapted "${CMAKE_CURRENT_BINARY_DIR}/adapted/master/${source}.cpp")
    file(CONFIGURE OUTPUT "${adapted}" CONTENT "#include \"ClassBridgeTransport.h\"\n${implementation}" @ONLY)
    list(REMOVE_ITEM master_sources "${master_source}/${source}.cpp")
    list(APPEND master_sources "${adapted}")
endforeach()
add_executable(classbridge-master WIN32 ${master_sources} qt/ClassBridgeMonitoring.cpp qt/ClassBridgeFeaturePolicy.cpp "${VEYON_SOURCE_DIR}/master/resources/master.qrc")
set_target_properties(classbridge-master PROPERTIES OUTPUT_NAME "veyon-master" AUTOUIC_SEARCH_PATHS "${master_source}")
target_include_directories(classbridge-master PRIVATE "${master_source}" "${CMAKE_CURRENT_SOURCE_DIR}/qt")
target_link_libraries(classbridge-master PRIVATE classbridge-transport classbridge-veyon-core)
target_precompile_headers(classbridge-master PRIVATE "${VEYON_SOURCE_DIR}/core/src/PrecompiledHeader.h")
