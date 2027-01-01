// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_COMPONENTS_SCREENSHOTCORNERTOAST_H
#define SNOW_SHOT_PRESENTATION_COMPONENTS_SCREENSHOTCORNERTOAST_H

#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QWidget>

#include <functional>

class QLabel;
class QPushButton;
class QTimer;

namespace snow_shot::presentation {

class ScreenshotCornerToast final : public QWidget {
    Q_OBJECT

  public:
    enum class Severity {
        Success,
        Info,
        Warning,
        Error,
    };

    struct Request final {
        QString title;
        QString message;
        Severity severity = Severity::Success;
        QString filePath;
        QString primaryActionLabel;
        std::function<void()> onPrimaryAction;
        int durationMs = 3600;
    };

    static ScreenshotCornerToast* show(const Request& request);
    static void dismissAll();
    [[nodiscard]] static QPoint computeCornerPosition(const QRect& availableGeometry,
                                                      const QSize& toastSize, int stackOffset = 0,
                                                      int margin = 16);

    [[nodiscard]] QString titleText() const;
    [[nodiscard]] QString messageText() const;
    [[nodiscard]] QString filePath() const;
    [[nodiscard]] bool isCountdownPaused() const;

  protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;

  private:
    explicit ScreenshotCornerToast(const Request& request, QWidget* parent = nullptr);
    ~ScreenshotCornerToast() override;

    void beginDismiss();
    static void relayoutActiveToasts();

    Request m_request;
    QLabel* m_titleLabel = nullptr;
    QLabel* m_messageLabel = nullptr;
    QPushButton* m_primaryActionButton = nullptr;
    QPushButton* m_openButton = nullptr;
    QPushButton* m_folderButton = nullptr;
    QPushButton* m_closeButton = nullptr;
    QTimer* m_dismissTimer = nullptr;
    QTimer* m_fadeTimer = nullptr;
    qreal m_opacity = 1.0;
    bool m_hovered = false;
    bool m_closing = false;
};

} // namespace snow_shot::presentation

#endif // SNOW_SHOT_PRESENTATION_COMPONENTS_SCREENSHOTCORNERTOAST_H
