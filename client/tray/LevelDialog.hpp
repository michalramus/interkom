#pragma once

#include <QString>

#include <cstdint>
#include <optional>

class QWidget;

// Shows a 0..200% slider dialog; returns the chosen percent, or nothing on cancel.
std::optional<std::uint32_t> askLevelPercent(const QString& title, std::uint32_t startPercent);
