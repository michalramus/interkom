#pragma once

#include "client/TrayMenuModel.hpp"

#include <QIcon>

// Draws the tray icon for a state with QPainter.
QIcon makeTrayIcon(TrayIconKind iconKind);
