// The application's style on macOS, which rounds the controls that Qt draws
// square there and lines up those of a row.
#pragma once

#include "widgets/common/AppStyle.hpp"

class QStyleOptionButton;
class QStyleOptionSpinBox;

namespace openscpui {

class MacAppStyle final : public AppStyle {
    public:
    using AppStyle::AppStyle;

    using AppStyle::polish;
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
    QRect subElementRect(SubElement element, const QStyleOption *option,
                         const QWidget *widget = nullptr) const override;
    QRect subControlRect(ComplexControl control,
                         const QStyleOptionComplex *option, SubControl part,
                         const QWidget *widget = nullptr) const override;
    QSize sizeFromContents(ContentsType type, const QStyleOption *option,
                           const QSize &size,
                           const QWidget *widget = nullptr) const override;

    private:
    void drawIndicator(PrimitiveElement element, const QStyleOption *option,
                       QPainter *painter, const QWidget *widget) const;
    void drawMenuButton(const QStyleOptionButton &button, QPainter *painter,
                        const QWidget *widget) const;
    void drawSpinBox(const QStyleOptionSpinBox &spin, QPainter *painter,
                     const QWidget *widget) const;
};

} // namespace openscpui
