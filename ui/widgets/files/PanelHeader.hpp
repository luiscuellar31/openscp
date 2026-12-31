// What surrounds the list of a file panel: the band over it that says whose
// files it shows, a warning about them when there is one, and the line under it
// that says what it holds.
#pragma once

#include <QWidget>

class QLabel;
class QToolButton;

namespace openscpui {

class ElidedLabel;

class PanelHeader final : public QWidget {
    public:
    explicit PanelHeader(QWidget *parent);
    // `detail`, such as the account in the server, gives way to `title`.
    void setPlace(bool server, const QString &title,
                  const QString &detail = {});
    // Only the panel in use has the color of its side: blue for this computer
    // and green for a server.
    void setActive(bool active);
    // Adds a button at the end of the band.
    QToolButton *addButton(const QString &text);

    protected:
    void paintEvent(QPaintEvent *event) override;

    private:
    ElidedLabel *title_ = nullptr;
    ElidedLabel *detail_ = nullptr;
    bool server_ = false;
    bool active_ = false;
};

class PanelWarning final : public QWidget {
    public:
    explicit PanelWarning(QWidget *parent);
    // Only shows while there is a text.
    void setText(const QString &text);

    protected:
    void paintEvent(QPaintEvent *event) override;

    private:
    QLabel *text_ = nullptr;
};

QLabel *createPanelFooter(QWidget *parent);

} // namespace openscpui
