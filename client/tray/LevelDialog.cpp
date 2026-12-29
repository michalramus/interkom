#include "LevelDialog.hpp"

#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QSlider>
#include <QVBoxLayout>

std::optional<std::uint32_t> askLevelPercent(const QString& title, std::uint32_t startPercent) {
    QDialog dialog;
    dialog.setWindowTitle(title);
    auto* layout = new QVBoxLayout{&dialog};
    auto* percentLabel = new QLabel{&dialog};
    auto* levelSlider = new QSlider{Qt::Horizontal, &dialog};
    levelSlider->setRange(0, 200);
    levelSlider->setTickInterval(50);
    levelSlider->setTickPosition(QSlider::TicksBelow);
    levelSlider->setMinimumWidth(260);
    QObject::connect(levelSlider, &QSlider::valueChanged, percentLabel,
                     [percentLabel](int value) { percentLabel->setText(QString::number(value) + "%"); });
    levelSlider->setValue(static_cast<int>(startPercent));
    percentLabel->setText(QString::number(levelSlider->value()) + "%");
    auto* buttonBox = new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog};
    QObject::connect(buttonBox, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttonBox, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(percentLabel);
    layout->addWidget(levelSlider);
    layout->addWidget(buttonBox);
    dialog.show();
    dialog.raise();
    dialog.activateWindow();
    if (dialog.exec() != QDialog::Accepted) return std::nullopt;
    return static_cast<std::uint32_t>(levelSlider->value());
}
