#pragma once

#include "audio/SystemAudioDevice.hpp"
#include "client/ClientApp.hpp"
#include "client/TrayMenuModel.hpp"

#include <QDateTime>
#include <QMenu>
#include <QObject>
#include <QString>
#include <QSystemTrayIcon>

#include <memory>

class ClientConfigFile;

// The tray icon and its menu over a ClientApp.
// Gotcha: ClientApp events come in on the asio thread and are queued onto the Qt thread.
class TrayController : public QObject, public ClientAppEvents {
    Q_OBJECT

public:
    explicit TrayController(ClientConfigFile& configFile);
    ~TrayController() override;

    // Shows the icon and starts connecting.
    void start();

    void onStateChanged(const ClientAppState& state) override;
    void onAlarm(const std::string& fromClientId, std::uint32_t durationSeconds) override;
    void onError(const std::string& message) override;

private:
    void applyState(const ClientAppState& state);
    void rebuildMenu();
    void requestMenuRebuild();
    void updateToolTip();
    void addItem(QMenu& menu, const TrayMenuItem& item);
    void runItem(const TrayMenuItem& item);
    void showError(const QString& message);

    SystemAudioDevice device_;
    std::unique_ptr<ClientApp> app_;
    QSystemTrayIcon trayIcon_;
    QMenu* menu_ = nullptr; // owned by the controller, replaced on every rebuild
    bool isMenuOpen_ = false;
    bool isMenuDirty_ = false;
    QString statusText_;
    ClientAppState latestState_;
    bool isExclusiveTalk_ = false;
    QString latestErrorText_;
    QDateTime lastErrorNotifyTime_;
};
