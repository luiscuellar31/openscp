// The application's style over Fusion, which Qt gives to most Linux desktops:
// it makes clear what Fusion leaves hard to see or out of line there.
#pragma once

#include "widgets/common/AppStyle.hpp"

class QStyleOptionFocusRect;
class QStyleOptionProgressBar;

namespace openscpui {

class FusionAppStyle final : public AppStyle {
    public:
    using AppStyle::AppStyle;

    using AppStyle::polish;
    void polish(QPalette &palette) override;
    void polish(QWidget *widget) override;
    void drawPrimitive(PrimitiveElement element, const QStyleOption *option,
                       QPainter *painter,
                       const QWidget *widget = nullptr) const override;
    void drawControl(ControlElement element, const QStyleOption *option,
                     QPainter *painter,
                     const QWidget *widget = nullptr) const override;
    void drawComplexControl(ComplexControl control,
                            const QStyleOptionComplex *option,
                            QPainter *painter,
                            const QWidget *widget = nullptr) const override;
    int pixelMetric(PixelMetric metric, const QStyleOption *option = nullptr,
                    const QWidget *widget = nullptr) const override;
    QRect subElementRect(SubElement element, const QStyleOption *option,
                         const QWidget *widget = nullptr) const override;
    QSize sizeFromContents(ContentsType type, const QStyleOption *option,
                           const QSize &size,
                           const QWidget *widget = nullptr) const override;

    private:
    void drawFocus(const QStyleOptionFocusRect &focus, QPainter *painter,
                   const QWidget *widget) const;
    void drawProgressBar(const QStyleOptionProgressBar &bar, QPainter *painter,
                         const QWidget *widget) const;
};

} // namespace openscpui
