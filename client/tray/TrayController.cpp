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

// The same error is shown again only after this many seconds.
constexpr int kErrorRepeatSeconds = 30;

QString toQString(const std::string& text) { return QString::fromStdString(text); }

} // namespace

TrayController::TrayController(ClientConfigFile& configFile) : device_(configFile.getSettings().device) {
    app_ = std::make_unique<ClientApp>(configFile, device_, *this);
    latestState_ = app_->getState();
    trayIcon_.setContextMenu(&menu_);
    applyState(latestState_);
}

TrayController::~TrayController() {
    app_->stop();
    trayIcon_.hide();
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
    rebuildMenu();
}

void TrayController::rebuildMenu() {
    const TrayMenuModel model = buildTrayMenuModel(latestState_, isExclusiveTalk_);
    trayIcon_.setIcon(makeTrayIcon(model.iconKind));
    trayIcon_.setToolTip(toQString(model.statusText));

    menu_.clear();
    QAction* statusAction = menu_.addAction(toQString(model.statusText));
    statusAction->setEnabled(false);
    menu_.addSeparator();

    for (const TrayGroupMenu& groupMenu : model.groupMenus) {
        QMenu* groupSubmenu = menu_.addMenu(toQString(groupMenu.title));
        addItem(*groupSubmenu, groupMenu.mute);
        addItem(*groupSubmenu, groupMenu.deaf);
    }
    addItem(menu_, model.muteAll);
    addItem(menu_, model.deafAll);
    menu_.addSeparator();

    QMenu* talkSubmenu = menu_.addMenu("Talk to");
    for (const TrayMenuItem& item : model.talkItems) addItem(*talkSubmenu, item);
    if (model.talkItems.empty()) talkSubmenu->addAction("(nobody)")->setEnabled(false);
    talkSubmenu->addSeparator();
    addItem(*talkSubmenu, model.exclusiveTalk);
    addItem(menu_, model.stopTalking);

    QMenu* alarmSubmenu = menu_.addMenu("Alarm");
    for (const TrayMenuItem& item : model.alarmItems) addItem(*alarmSubmenu, item);
    if (model.alarmItems.empty()) alarmSubmenu->addAction("(no clients)")->setEnabled(false);
    menu_.addSeparator();

    addItem(menu_, model.volume);
    addItem(menu_, model.gain);
    menu_.addSeparator();
    addItem(menu_, model.quit);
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
        rebuildMenu();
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
    if (message == lastErrorText_ && lastErrorTime_.secsTo(nowTime) < kErrorRepeatSeconds) return;
    lastErrorText_ = message;
    lastErrorTime_ = nowTime;
    trayIcon_.showMessage("interkom error", message, QSystemTrayIcon::Critical);
}
