#include "widgets/files/PanelHeader.hpp"

#include "widgets/common/Appearance.hpp"
#include "widgets/common/ElidedLabel.hpp"
#include "widgets/common/KeyboardFocusIndicator.hpp"
#include "widgets/common/PaletteIcon.hpp"

#include <QHBoxLayout>
#include <QPainter>
#include <QToolButton>

namespace openscpui {
namespace {

constexpr int kIconSize = 16;

QColor sideColor(bool server, const QPalette &palette) {
    if (isDark(palette))
        return server ? QColor(0x45, 0x6b, 0x24) : QColor(0x2f, 0x61, 0x9f);
    return server ? QColor(0x59, 0x80, 0x2e) : QColor(0x3a, 0x6f, 0xb0);
}

} // namespace

PanelHeader::PanelHeader(QWidget *parent) : QWidget(parent) {
    setMinimumHeight(26);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *line = new QHBoxLayout(this);
    // What follows the title ends at the edge, whether text or a flat button.
    line->setContentsMargins(kEdge + kIconSize + kIconGap, 0,
                             kEdge - kButtonSide, 0);
    line->setSpacing(16);

    title_ = new ElidedLabel(Qt::ElideRight, this);
    QFont titleFont = textFont();
    titleFont.setWeight(QFont::DemiBold);
    title_->setFont(titleFont);
    line->addWidget(title_);

    detail_ = new ElidedLabel(Qt::ElideMiddle, this);
    detail_->setFont(smallFont());
    detail_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    detail_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    detail_->setContentsMargins(0, 0, kButtonSide, 0);
    line->addWidget(detail_, 1);
}

void PanelHeader::setPlace(bool server, const QString &title,
                           const QString &detail) {
    server_ = server;
    title_->setText(title);
    detail_->setText(detail);
    update();
}

void PanelHeader::setActive(bool active) {
    if (active_ == active)
        return;
    active_ = active;
    QPalette colors;
    if (active)
        colors.setColor(QPalette::WindowText, Qt::white);
    setPalette(colors);
}

QToolButton *PanelHeader::addButton(const QString &text) {
    auto *button = new QToolButton(this);
    button->setAutoRaise(true);
    button->setFont(smallFont());
    button->setText(text);
    button->setFocusPolicy(Qt::TabFocus);
    new KeyboardFocusIndicator(button);
    layout()->addWidget(button);
    return button;
}

void PanelHeader::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.fillRect(rect(), active_ ? sideColor(server_, palette())
                                     : hoverColor(palette()));
    const QString icon = !server_  ? QStringLiteral("place-computer")
                         : active_ ? QStringLiteral("place-server-light")
                                   : QStringLiteral("place-server");
    paletteIcon(QStringLiteral(":/assets/icons/%1.svg").arg(icon))
        .paint(&painter,
               QRect(kEdge, (height() - kIconSize) / 2, kIconSize, kIconSize));
}

PanelWarning::PanelWarning(QWidget *parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *line = new QHBoxLayout(this);
    line->setContentsMargins(kEdge + kIconSize + kIconGap, 5, kEdge, 6);
    text_ = new QLabel(this);
    text_->setTextFormat(Qt::PlainText);
    text_->setWordWrap(true);
    line->addWidget(text_);
    hide();
}

void PanelWarning::setText(const QString &text) {
    text_->setText(text);
    setVisible(!text.isEmpty());
}

void PanelWarning::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.fillRect(rect(), isDark(palette()) ? QColor(0x3b, 0x33, 0x13)
                                               : QColor(0xff, 0xf5, 0xcf));
    paletteIcon(QStringLiteral(":/assets/icons/status-warning.svg"))
        .paint(&painter, QRect(kEdge, 5, kIconSize, kIconSize));
}

QLabel *createPanelFooter(QWidget *parent) {
    auto *footer = new ElidedLabel(Qt::ElideRight, parent);
    footer->setFont(smallFont());
    footer->setForegroundRole(QPalette::PlaceholderText);
    footer->setContentsMargins(kEdge, 0, kEdge, 0);
    footer->setMinimumHeight(22);
    return footer;
}

} // namespace openscpui
