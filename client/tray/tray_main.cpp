// Tray client: the beltpack in the system tray.
//
//   interkom-client-tray [--config <file>]
//
// Without --config it uses client.hcl in the platform config directory, created with defaults if missing.

#include "TrayController.hpp"
#include "cli.hpp"
#include "config/ClientConfigFile.hpp"

#include <QApplication>
#include <QDir>
#include <QMessageBox>
#include <QStandardPaths>
#include <QStringList>
#include <QSystemTrayIcon>
#include <QTimer>

#include <csignal>
#include <cstdlib>
#include <iostream>
#include <optional>

namespace {

// Returns the --config path, the default one, or nothing on a bad command line.
std::optional<QString> getConfigPath(const QStringList& arguments) {
    if (arguments.size() == 1) {
        return QDir{QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)}.filePath("client.hcl");
    }
    if (arguments.size() == 3 && arguments[1] == "--config") return arguments[2];
    return std::nullopt;
}

// Reports a startup problem on stderr and in a dialog.
int failStartup(const QString& message) {
    std::cerr << message.toStdString() << "\n";
    QMessageBox::critical(nullptr, "interkom", message);
    return EXIT_FAILURE;
}

} // namespace

int main(int argc, char** argv) {
    QApplication application{argc, argv};
    QApplication::setApplicationName("interkom");
    QApplication::setOrganizationName("interkom");
    QApplication::setQuitOnLastWindowClosed(false);

    const std::optional<QString> configPath = getConfigPath(QApplication::arguments());
    if (!configPath) {
        std::cerr << "usage: " << argv[0] << " [--config <file>]\n";
        return EXIT_FAILURE;
    }
    const std::string configPathText = configPath->toStdString();
    if (const auto error = ClientConfigFile::createDefaultFile(configPathText)) {
        return failStartup("config: " + QString::fromStdString(*error));
    }
    ClientConfigFile::LoadResult loaded = ClientConfigFile::loadFile(configPathText);
    if (!loaded.isOk()) return failStartup("config: " + QString::fromStdString(*loaded.error));
    if (const auto error = validate(loaded.file->getSettings())) {
        return failStartup("config: " + QString::fromStdString(*error));
    }
    if (const auto error = loaded.file->ensureClientId()) {
        return failStartup("config: " + QString::fromStdString(*error));
    }
    if (!QSystemTrayIcon::isSystemTrayAvailable()) return failStartup("no system tray available");
    std::cout << "interkom tray: config " << configPathText << "\n" << std::flush;

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    // Polls the signal flag, since a signal handler must not call into Qt.
    QTimer signalTimer;
    QObject::connect(&signalTimer, &QTimer::timeout, [] {
        if (g_quit.load(std::memory_order_relaxed)) QApplication::quit();
    });
    signalTimer.start(200);

    int exitCode = EXIT_SUCCESS;
    {
        TrayController controller{*loaded.file};
        controller.start();
        exitCode = QApplication::exec();
    }
    return exitCode;
}
