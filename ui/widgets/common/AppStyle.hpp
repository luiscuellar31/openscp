// The system's own style, with flat tool buttons, thin lines and rows of the
// same height in every window.
#pragma once

#include <QProxyStyle>

class QStyleOptionToolButton;

namespace openscpui {

// What a list sets to true for the style to draw its rows as the sections of a
// dialog, with room around them.
inline constexpr char kSectionListProperty[] = "sectionList";
// The same, for the list of a file panel, which starts where the texts over and
// under it do.
inline constexpr char kPanelListProperty[] = "panelList";
// For one whose rows act with a click, as buttons do: the one under the pointer
// stands out.
inline constexpr char kButtonListProperty[] = "buttonList";

class AppStyle : public QProxyStyle {
    public:
    AppStyle();

    using QProxyStyle::polish;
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
    int layoutSpacing(QSizePolicy::ControlType first,
                      QSizePolicy::ControlType second,
                      Qt::Orientation orientation,
                      const QStyleOption *option = nullptr,
                      const QWidget *widget = nullptr) const override;
    int pixelMetric(PixelMetric metric, const QStyleOption *option = nullptr,
                    const QWidget *widget = nullptr) const override;
    QRect subElementRect(SubElement element, const QStyleOption *option,
                         const QWidget *widget = nullptr) const override;
    QSize sizeFromContents(ContentsType type, const QStyleOption *option,
                           const QSize &size,
                           const QWidget *widget = nullptr) const override;
    QIcon standardIcon(StandardPixmap icon,
                       const QStyleOption *option = nullptr,
                       const QWidget *widget = nullptr) const override;
    int styleHint(StyleHint hint, const QStyleOption *option = nullptr,
                  const QWidget *widget = nullptr,
                  QStyleHintReturn *answer = nullptr) const override;

    private:
    void drawFlatButton(const QStyleOptionToolButton &tool, QPainter *painter,
                        const QWidget *widget) const;
};

// The style for this system, which the application owns once it is set.
QStyle *createAppStyle();

} // namespace openscpui
