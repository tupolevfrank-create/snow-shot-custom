// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/components/screenshotcornertoast.h"

#include <QApplication>
#include <QColor>
#include <QCursor>
#include <QDesktopServices>
#include <QDir>
#include <QEnterEvent>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QVector>

#include <algorithm>

namespace snow_shot::presentation {
namespace {

constexpr int kToastWidth = 340;
constexpr int kToastMargin = 16;
constexpr int kToastStackGap = 10;
constexpr int kMaxVisibleToasts = 4;

QVector<QPointer<ScreenshotCornerToast>>& activeToasts() {
    static QVector<QPointer<ScreenshotCornerToast>> toasts;
    return toasts;
}

bool isDarkTheme() {
    return QApplication::palette().color(QPalette::Window).lightness() < 128;
}

QColor accentColorFor(ScreenshotCornerToast::Severity severity) {
    switch (severity) {
    case ScreenshotCornerToast::Severity::Success:
        return QColor(34, 197, 94);
    case ScreenshotCornerToast::Severity::Info:
        return QColor(59, 130, 246);
    case ScreenshotCornerToast::Severity::Warning:
        return QColor(245, 158, 11);
    case ScreenshotCornerToast::Severity::Error:
        return QColor(239, 68, 68);
    }
    return QColor(34, 197, 94);
}

QScreen* targetScreenForToast() {
    if (QScreen* cursorScreen = QGuiApplication::screenAt(QCursor::pos()))
        return cursorScreen;
    return QGuiApplication::primaryScreen();
}

} // namespace

ScreenshotCornerToast::ScreenshotCornerToast(const Request& request, QWidget* parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                          Qt::WindowDoesNotAcceptFocus),
      m_request(request) {
    setObjectName(QStringLiteral("screenshotCornerToast"));
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_DeleteOnClose, true);
    setFocusPolicy(Qt::NoFocus);
    setFixedWidth(kToastWidth);

    const bool dark = isDarkTheme();
    const QColor textPrimary = dark ? QColor(241, 245, 249) : QColor(15, 23, 42);
    const QColor textSecondary = dark ? QColor(148, 163, 184) : QColor(71, 85, 105);
    const QColor actionColor = dark ? QColor(96, 165, 250) : QColor(22, 119, 255);
    const QColor closeColor = dark ? QColor(148, 163, 184) : QColor(100, 116, 139);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 12, 12, 12);
    root->setSpacing(6);

    auto* headerRow = new QHBoxLayout;
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(8);

    m_titleLabel = new QLabel(request.title.trimmed().isEmpty() ? tr("Snow Shot") : request.title,
                              this);
    m_titleLabel->setObjectName(QStringLiteral("screenshotCornerToastTitle"));
    QFont titleFont = m_titleLabel->font();
    titleFont.setPixelSize(13);
    titleFont.setWeight(QFont::DemiBold);
    m_titleLabel->setFont(titleFont);
    QPalette titlePalette = m_titleLabel->palette();
    titlePalette.setColor(QPalette::WindowText, textPrimary);
    m_titleLabel->setPalette(titlePalette);
    headerRow->addWidget(m_titleLabel, 1);

    m_closeButton = new QPushButton(QStringLiteral("\u00D7"), this);
    m_closeButton->setObjectName(QStringLiteral("screenshotCornerToastClose"));
    m_closeButton->setFlat(true);
    m_closeButton->setCursor(Qt::PointingHandCursor);
    m_closeButton->setFocusPolicy(Qt::NoFocus);
    m_closeButton->setFixedSize(22, 22);
    m_closeButton->setStyleSheet(
        QStringLiteral("QPushButton { border: none; background: transparent; color: %1; "
                       "font-size: 16px; padding: 0; } QPushButton:hover { color: %2; }")
            .arg(closeColor.name(), textPrimary.name()));
    connect(m_closeButton, &QPushButton::clicked, this, [this]() { close(); });
    headerRow->addWidget(m_closeButton, 0, Qt::AlignTop);
    root->addLayout(headerRow);

    if (!request.message.trimmed().isEmpty()) {
        m_messageLabel = new QLabel(request.message, this);
        m_messageLabel->setObjectName(QStringLiteral("screenshotCornerToastMessage"));
        m_messageLabel->setWordWrap(true);
        QFont messageFont = m_messageLabel->font();
        messageFont.setPixelSize(12);
        m_messageLabel->setFont(messageFont);
        QPalette msgPalette = m_messageLabel->palette();
        msgPalette.setColor(QPalette::WindowText, textSecondary);
        m_messageLabel->setPalette(msgPalette);
        root->addWidget(m_messageLabel);
    }

    const bool hasFileActions = !request.filePath.trimmed().isEmpty();
    const bool hasPrimaryAction =
        !request.primaryActionLabel.trimmed().isEmpty() && static_cast<bool>(request.onPrimaryAction);
    if (hasFileActions || hasPrimaryAction) {
        if (hasFileActions)
            setCursor(Qt::PointingHandCursor);
        auto* actionsRow = new QHBoxLayout;
        actionsRow->setContentsMargins(0, 2, 0, 0);
        actionsRow->setSpacing(12);

        const QString linkStyle =
            QStringLiteral("QPushButton { border: none; background: transparent; color: %1; "
                           "font-size: 12px; font-weight: 500; padding: 2px 0; text-align: left; } "
                           "QPushButton:hover { text-decoration: underline; }")
                .arg(actionColor.name());

        if (hasPrimaryAction) {
            m_primaryActionButton = new QPushButton(request.primaryActionLabel, this);
            m_primaryActionButton->setObjectName(QStringLiteral("screenshotCornerToastPrimaryAction"));
            m_primaryActionButton->setFlat(true);
            m_primaryActionButton->setCursor(Qt::PointingHandCursor);
            m_primaryActionButton->setFocusPolicy(Qt::NoFocus);
            m_primaryActionButton->setStyleSheet(linkStyle);
            connect(m_primaryActionButton, &QPushButton::clicked, this, [this]() {
                auto callback = m_request.onPrimaryAction;
                close();
                if (callback)
                    callback();
            });
            actionsRow->addWidget(m_primaryActionButton, 0);
        }

        if (hasFileActions) {
            m_openButton = new QPushButton(tr("Open"), this);
            m_openButton->setObjectName(QStringLiteral("screenshotCornerToastOpen"));
            m_openButton->setFlat(true);
            m_openButton->setCursor(Qt::PointingHandCursor);
            m_openButton->setFocusPolicy(Qt::NoFocus);
            m_openButton->setStyleSheet(linkStyle);
            connect(m_openButton, &QPushButton::clicked, this, [this]() {
                QDesktopServices::openUrl(QUrl::fromLocalFile(m_request.filePath));
                close();
            });
            actionsRow->addWidget(m_openButton, 0);

            m_folderButton = new QPushButton(tr("Show in folder"), this);
            m_folderButton->setObjectName(QStringLiteral("screenshotCornerToastFolder"));
            m_folderButton->setFlat(true);
            m_folderButton->setCursor(Qt::PointingHandCursor);
            m_folderButton->setFocusPolicy(Qt::NoFocus);
            m_folderButton->setStyleSheet(linkStyle);
            connect(m_folderButton, &QPushButton::clicked, this, [this]() {
                const QString folder = QFileInfo(m_request.filePath).absolutePath();
                if (!folder.isEmpty())
                    QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
                close();
            });
            actionsRow->addWidget(m_folderButton, 0);
        }
        actionsRow->addStretch(1);
        root->addLayout(actionsRow);
    }

    adjustSize();

    m_dismissTimer = new QTimer(this);
    m_dismissTimer->setSingleShot(true);
    connect(m_dismissTimer, &QTimer::timeout, this, [this]() { beginDismiss(); });

    m_fadeTimer = new QTimer(this);
    m_fadeTimer->setInterval(20);
    connect(m_fadeTimer, &QTimer::timeout, this, [this]() {
        m_opacity = std::max<qreal>(0.0, m_opacity - 0.12);
        setWindowOpacity(m_opacity);
        if (m_opacity <= 0.01) {
            m_fadeTimer->stop();
            close();
        }
    });

    const int duration = std::clamp(request.durationMs, 1000, 15000);
    m_dismissTimer->start(duration);
}

ScreenshotCornerToast::~ScreenshotCornerToast() {
    auto& list = activeToasts();
    list.removeIf([this](const QPointer<ScreenshotCornerToast>& item) {
        return item.isNull() || item.data() == this;
    });
    relayoutActiveToasts();
}

ScreenshotCornerToast* ScreenshotCornerToast::show(const Request& request) {
    if (QGuiApplication::instance() == nullptr)
        return nullptr;
    auto& list = activeToasts();
    list.removeIf([](const QPointer<ScreenshotCornerToast>& item) { return item.isNull(); });
    while (list.size() >= kMaxVisibleToasts) {
        auto oldest = list.takeFirst();
        if (oldest)
            oldest->close();
    }

    auto* toast = new ScreenshotCornerToast(request);
    list.push_back(toast);
    relayoutActiveToasts();
    toast->QWidget::show();
    return toast;
}

void ScreenshotCornerToast::dismissAll() {
    const auto snapshot = activeToasts();
    activeToasts().clear();
    for (const auto& toast : snapshot) {
        if (toast)
            toast->close();
    }
}

QPoint ScreenshotCornerToast::computeCornerPosition(const QRect& availableGeometry,
                                                    const QSize& toastSize, int stackOffset,
                                                    int margin) {
    const int x = availableGeometry.right() - toastSize.width() - margin + 1;
    const int y = availableGeometry.bottom() - toastSize.height() - margin - stackOffset + 1;
    return QPoint(std::max(availableGeometry.left() + margin, x),
                  std::max(availableGeometry.top() + margin, y));
}

void ScreenshotCornerToast::relayoutActiveToasts() {
    if (QGuiApplication::instance() == nullptr)
        return;
    QScreen* screen = targetScreenForToast();
    if (screen == nullptr)
        return;
    const QRect available = screen->availableGeometry();
    auto& list = activeToasts();
    int offset = 0;
    for (qsizetype i = list.size() - 1; i >= 0; --i) {
        ScreenshotCornerToast* toast = list.at(i).data();
        if (toast == nullptr)
            continue;
        toast->adjustSize();
        toast->move(computeCornerPosition(available, toast->size(), offset, kToastMargin));
        offset += toast->height() + kToastStackGap;
    }
}

QString ScreenshotCornerToast::titleText() const {
    return m_titleLabel ? m_titleLabel->text() : QString();
}

QString ScreenshotCornerToast::messageText() const {
    return m_messageLabel ? m_messageLabel->text() : QString();
}

QString ScreenshotCornerToast::filePath() const {
    return m_request.filePath;
}

bool ScreenshotCornerToast::isCountdownPaused() const {
    return m_hovered;
}

void ScreenshotCornerToast::beginDismiss() {
    if (m_closing || m_hovered)
        return;
    m_closing = true;
    m_fadeTimer->start();
}

void ScreenshotCornerToast::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const bool dark = isDarkTheme();
    const QColor cardBg = dark ? QColor(24, 28, 36, 242) : QColor(255, 255, 255, 246);
    const QColor borderColor = dark ? QColor(255, 255, 255, 34) : QColor(15, 23, 42, 28);
    const QColor accent = accentColorFor(m_request.severity);

    const QRectF cardRect = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
    painter.setBrush(cardBg);
    painter.setPen(QPen(borderColor, 1.0));
    painter.drawRoundedRect(cardRect, 10.0, 10.0);

    // Left status accent pill
    const QRectF accentRect(cardRect.left() + 6.0, cardRect.top() + 10.0, 4.0,
                            std::max<qreal>(12.0, cardRect.height() - 20.0));
    painter.setPen(Qt::NoPen);
    painter.setBrush(accent);
    painter.drawRoundedRect(accentRect, 2.0, 2.0);
}

void ScreenshotCornerToast::enterEvent(QEnterEvent* event) {
    QWidget::enterEvent(event);
    m_hovered = true;
    if (m_dismissTimer)
        m_dismissTimer->stop();
    if (m_fadeTimer && m_fadeTimer->isActive()) {
        m_fadeTimer->stop();
        m_closing = false;
        m_opacity = 1.0;
        setWindowOpacity(1.0);
    }
}

void ScreenshotCornerToast::leaveEvent(QEvent* event) {
    QWidget::leaveEvent(event);
    m_hovered = false;
    if (!m_closing && m_dismissTimer)
        m_dismissTimer->start(1800);
}

void ScreenshotCornerToast::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && !m_request.filePath.trimmed().isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_request.filePath));
        close();
        return;
    }
    QWidget::mousePressEvent(event);
}

} // namespace snow_shot::presentation
