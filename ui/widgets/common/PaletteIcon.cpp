#include "widgets/common/PaletteIcon.hpp"

#include <QApplication>
#include <QFile>
#include <QIconEngine>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>
#include <QPixmapCache>
#include <QSvgRenderer>

#include <utility>

namespace openscpui {
namespace {

constexpr int kLargeSize = 24;
// A larger count says "99+", which is the same picture for all of them.
constexpr int kLargestCount = 99;

class PaletteIconEngine final : public QIconEngine {
    public:
    PaletteIconEngine(QString path, QByteArray svg, QByteArray largeSvg,
                      int count)
        : path_(std::move(path)), svg_(std::move(svg)),
          largeSvg_(std::move(largeSvg)),
          count_(qMin(count, kLargestCount + 1)) {}

    void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode,
               QIcon::State state) override {
        Q_UNUSED(state);
        const qreal scale = painter->device()->devicePixelRatio();
        painter->drawPixmap(rect, picture(rect.size() * scale, mode, scale));
    }

    QPixmap pixmap(const QSize &size, QIcon::Mode mode,
                   QIcon::State state) override {
        return scaledPixmap(size, mode, state, 1.0);
    }

    QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode,
                         QIcon::State state, qreal scale) override {
        Q_UNUSED(state);
#if QT_VERSION >= 0x060800
        return picture(size * scale, mode, scale);
#else
        // Before 6.8, Qt gives the size in device pixels.
        return picture(size, mode, scale);
#endif
    }

    QIconEngine *clone() const override { return new PaletteIconEngine(*this); }

    private:
    // Drawn once and kept: a list paints the same few icons in all its rows.
    // The palette color is part of the key, so a theme change draws anew.
    QPixmap picture(const QSize &pixels, QIcon::Mode mode, qreal scale) const {
        const QString key = QStringLiteral("openscp-icon:%1:%2x%3@%4:%5:%6:%7")
                                .arg(path_)
                                .arg(pixels.width())
                                .arg(pixels.height())
                                .arg(scale)
                                .arg(colorFor(mode).rgba())
                                .arg(mode == QIcon::Disabled)
                                .arg(count_);
        QPixmap pixmap;
        if (QPixmapCache::find(key, &pixmap))
            return pixmap;
        pixmap = QPixmap(pixels);
        pixmap.fill(Qt::transparent);
        pixmap.setDevicePixelRatio(scale);
        {
            const QSize logicalSize = pixmap.deviceIndependentSize().toSize();
            QPainter painter(&pixmap);
            draw(&painter, QRect(QPoint(), logicalSize), mode);
        }
        QPixmapCache::insert(key, pixmap);
        return pixmap;
    }

    void draw(QPainter *painter, const QRect &rect, QIcon::Mode mode) const {
        const QColor color = colorFor(mode);
        const bool large = rect.width() >= kLargeSize;
        QByteArray svg = large && !largeSvg_.isEmpty() ? largeSvg_ : svg_;
        const bool followsText = svg.contains("currentColor");
        svg.replace("currentColor", color.name(QColor::HexRgb).toLatin1());
        QSvgRenderer renderer(svg);
        renderer.setAspectRatioMode(Qt::KeepAspectRatio);
        if (mode == QIcon::Disabled && !followsText) {
            paintInGray(painter, rect, renderer);
            return;
        }
        if (large && count_ > 0)
            paintCount(painter, rect);
        // SVG colors have no alpha; the palette's text often does.
        if (followsText)
            painter->setOpacity(color.alphaF());
        renderer.render(painter, rect);
    }

    // Faded and without its colors, for an icon that has its own.
    static void paintInGray(QPainter *painter, const QRect &rect,
                            QSvgRenderer &renderer) {
        const qreal ratio = painter->device()->devicePixelRatioF();
        QImage image(rect.size() * ratio, QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(ratio);
        image.fill(Qt::transparent);
        {
            QPainter colors(&image);
            renderer.render(&colors, QRectF(QPointF(), QSizeF(rect.size())));
        }
        for (int y = 0; y < image.height(); ++y) {
            auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                const int gray = qGray(line[x]);
                line[x] = qRgba(gray, gray, gray, qAlpha(line[x]));
            }
        }
        painter->save();
        painter->setOpacity(painter->opacity() * 0.4);
        painter->drawImage(rect, image);
        painter->restore();
    }

    // Leaves the number, and a gap around it, out of what is painted next: the
    // icon.
    void paintCount(QPainter *painter, const QRect &rect) const {
        // The selection of a list stands out more than that of a text.
        const QPalette palette = QApplication::palette("QAbstractItemView");
        const QString number = count_ > kLargestCount ? QStringLiteral("99+")
                                                      : QString::number(count_);
        QFont font = QApplication::font();
        font.setPixelSize(10);
        font.setBold(true);
        constexpr int height = 13;
        const int width =
            qMax(height, QFontMetrics(font).horizontalAdvance(number) + 6);
        const QRectF badge(rect.right() + 1 - width, rect.top(), width, height);
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(Qt::NoPen);
        painter->setBrush(palette.color(QPalette::Active, QPalette::Highlight));
        painter->drawRoundedRect(badge, height / 2.0, height / 2.0);
        painter->setPen(
            palette.color(QPalette::Active, QPalette::HighlightedText));
        painter->setFont(font);
        painter->drawText(badge, Qt::AlignCenter, number);
        constexpr qreal gap = 1.5;
        QPainterPath icon;
        icon.addRect(rect);
        QPainterPath taken;
        taken.addRoundedRect(badge.adjusted(-gap, -gap, gap, gap),
                             height / 2.0 + gap, height / 2.0 + gap);
        painter->setClipPath(icon - taken, Qt::IntersectClip);
    }

    static QColor colorFor(QIcon::Mode mode) {
        // Only lists and tables draw selected icons, and on macOS their
        // selection has its own colors.
        if (mode == QIcon::Selected)
            return QApplication::palette("QAbstractItemView")
                .color(QPalette::Active, QPalette::HighlightedText);
        const QPalette palette = QApplication::palette();
        if (mode == QIcon::Disabled)
            return palette.color(QPalette::Disabled, QPalette::WindowText);
        return palette.color(QPalette::Active, QPalette::WindowText);
    }

    QString path_;
    QByteArray svg_;
    // Empty when the icon has a single size.
    QByteArray largeSvg_;
    int count_ = 0;
};

QByteArray contentsOf(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

QIcon paletteIcon(const QString &path, int count) {
    const QByteArray svg = contentsOf(path);
    if (svg.isEmpty())
        return {};
    QString large = path;
    large.replace(QStringLiteral(".svg"), QStringLiteral("-32.svg"));
    return QIcon(new PaletteIconEngine(path, svg, contentsOf(large), count));
}

} // namespace openscpui
