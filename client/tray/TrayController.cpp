#include "TrayController.hpp"

#include "LevelDialog.hpp"
#include "TrayIcons.hpp"
#include "config/ClientConfigFile.hpp"

#include <QAction>
#include <QApplication>
#include <QMetaObject>

namespace {

// How long an ALARM sent from the tray rings.
constexpr std::uint32_t kAlarmSeconds = 5;

// An error notification is shown at most once per this many seconds.
constexpr int kErrorRepeatSeconds = 30;

QString toQString(const std::string& text) { return QString::fromStdString(text); }

} // namespace

TrayController::TrayController(ClientConfigFile& configFile) : device_(configFile.getSettings().device) {
    app_ = std::make_unique<ClientApp>(configFile, device_, *this);
    latestState_ = app_->getState();
    applyState(latestState_);
}

TrayController::~TrayController() {
    app_->stop();
    trayIcon_.hide();
    trayIcon_.setContextMenu(nullptr);
    delete menu_;
}

void TrayController::start() {
    trayIcon_.show();
    app_->start();
}

void TrayController::onStateChanged(const ClientAppState& state) {
    QMetaObject::invokeMethod(this, [this, state] { applyState(state); }, Qt::QueuedConnection);
}

void TrayController::onAlarm(const std::string& fromClientId, std::uint32_t durationSeconds) {
    const QString text = "Alarm from " + toQString(fromClientId) + " (" + QString::number(durationSeconds) + " s)";
    QMetaObject::invokeMethod(
        this, [this, text] { trayIcon_.showMessage("interkom", text, QSystemTrayIcon::Warning); },
        Qt::QueuedConnection);
}

void TrayController::onError(const std::string& message) {
    const QString text = toQString(message);
    QMetaObject::invokeMethod(this, [this, text] { showError(text); }, Qt::QueuedConnection);
}

void TrayController::applyState(const ClientAppState& state) {
    latestState_ = state;
    requestMenuRebuild();
}

void TrayController::requestMenuRebuild() {
    if (menu_ != nullptr && menu_->isVisible()) isMenuDirty_ = true;
    else rebuildMenu();
}

void TrayController::updateToolTip() {
    QString toolTip = statusText_;
    if (!latestErrorText_.isEmpty()) toolTip += "\n" + latestErrorText_;
    trayIcon_.setToolTip(toolTip);
}

void TrayController::rebuildMenu() {
    const TrayMenuModel model = buildTrayMenuModel(latestState_, isExclusiveTalk_);
    trayIcon_.setIcon(makeTrayIcon(model.iconKind));
    statusText_ = toQString(model.statusText);
    if (latestState_.connectionState == ClientConnectionState::Registered) latestErrorText_.clear();
    updateToolTip();

    auto* nextMenu = new QMenu;
    connect(nextMenu, &QMenu::aboutToHide, this, [this] {
        if (!isMenuDirty_) return;
        // Queued: the menu being hidden must not be replaced inside its own signal.
        QMetaObject::invokeMethod(
            this, [this] {
                if (isMenuDirty_ && (menu_ == nullptr || !menu_->isVisible())) rebuildMenu();
            },
            Qt::QueuedConnection);
    });
    QMenu& menu = *nextMenu;
    QAction* statusAction = menu.addAction(toQString(model.statusText));
    statusAction->setEnabled(false);
    menu.addSeparator();

    for (const TrayGroupMenu& groupMenu : model.groupMenus) {
        QMenu* groupSubmenu = menu.addMenu(toQString(groupMenu.title));
        addItem(*groupSubmenu, groupMenu.mute);
        addItem(*groupSubmenu, groupMenu.deaf);
    }
    addItem(menu, model.muteAll);
    addItem(menu, model.deafAll);
    menu.addSeparator();

    QMenu* talkSubmenu = menu.addMenu("Talk to");
    for (const TrayMenuItem& item : model.talkItems) addItem(*talkSubmenu, item);
    if (model.talkItems.empty()) talkSubmenu->addAction("(nobody)")->setEnabled(false);
    talkSubmenu->addSeparator();
    addItem(*talkSubmenu, model.exclusiveTalk);
    addItem(menu, model.stopTalking);

    QMenu* alarmSubmenu = menu.addMenu("Alarm");
    for (const TrayMenuItem& item : model.alarmItems) addItem(*alarmSubmenu, item);
    if (model.alarmItems.empty()) alarmSubmenu->addAction("(no clients)")->setEnabled(false);
    menu.addSeparator();

    addItem(menu, model.volume);
    addItem(menu, model.gain);
    menu.addSeparator();
    addItem(menu, model.quit);

    QMenu* previousMenu = menu_;
    menu_ = nextMenu;
    isMenuDirty_ = false;
    trayIcon_.setContextMenu(menu_);
    if (previousMenu != nullptr) previousMenu->deleteLater();
}

void TrayController::addItem(QMenu& menu, const TrayMenuItem& item) {
    QAction* action = menu.addAction(toQString(item.text));
    action->setCheckable(item.isCheckable);
    action->setChecked(item.isChecked);
    action->setEnabled(item.isEnabled);
    // Queued: the click handler may rebuild the menu that owns this action.
    connect(action, &QAction::triggered, this, [this, item] { runItem(item); }, Qt::QueuedConnection);
}

void TrayController::runItem(const TrayMenuItem& item) {
    switch (item.actionType) {
    case TrayActionType::MuteGroup: app_->setMute(item.targetId, !item.isChecked); break;
    case TrayActionType::DeafGroup: app_->setDeaf(item.targetId, !item.isChecked); break;
    case TrayActionType::MuteAll: app_->setMute(std::nullopt, !item.isChecked); break;
    case TrayActionType::DeafAll: app_->setDeaf(std::nullopt, !item.isChecked); break;
    case TrayActionType::TalkGroup:
        if (item.isChecked) app_->stopSendTo();
        else app_->startSendTo({.groupId = item.targetId, .isExclusive = isExclusiveTalk_});
        break;
    case TrayActionType::TalkClient:
        if (item.isChecked) app_->stopSendTo();
        else app_->startSendTo({.clientId = item.targetId, .isExclusive = isExclusiveTalk_});
        break;
    case TrayActionType::ToggleExclusive:
        isExclusiveTalk_ = !isExclusiveTalk_;
        requestMenuRebuild();
        break;
    case TrayActionType::StopTalking: app_->stopSendTo(); break;
    case TrayActionType::Alarm: app_->sendAlarm(item.targetId, kAlarmSeconds); break;
    case TrayActionType::Volume:
        if (const auto volumePercent = askLevelPercent("Volume", latestState_.volumePercent)) app_->setVolume(*volumePercent);
        break;
    case TrayActionType::Gain:
        if (const auto gainPercent = askLevelPercent("Gain", latestState_.gainPercent)) app_->setGain(*gainPercent);
        break;
    case TrayActionType::Quit: QApplication::quit(); break;
    }
}

void TrayController::showError(const QString& message) {
    const QDateTime nowTime = QDateTime::currentDateTime();
    latestErrorText_ = message;
    updateToolTip();
    if (lastErrorNotifyTime_.isValid() && lastErrorNotifyTime_.secsTo(nowTime) < kErrorRepeatSeconds) return;
    lastErrorNotifyTime_ = nowTime;
    trayIcon_.showMessage("interkom error", message, QSystemTrayIcon::Critical);
}
