// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/screenshotomnidirectionalstitcher.h"

#include <QColorSpace>
#include <QPainter>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace snow_shot::presentation {
namespace {

constexpr double kDuplicateMadThreshold = 1.4;
constexpr double kMaxAcceptedMad = 16.5;
constexpr double kMinOverlapRatio = 0.16;

void blitRgba(QImage& destination, const QImage& source, int destX, int destY) {
    if (destination.isNull() || source.isNull())
        return;
    const QRect dstRect = QRect(destX, destY, source.width(), source.height())
                              .intersected(destination.rect());
    if (dstRect.isEmpty())
        return;
    const int srcOffsetX = dstRect.left() - destX;
    const int srcOffsetY = dstRect.top() - destY;
    const size_t rowBytes = static_cast<size_t>(dstRect.width()) * 4;
    for (int row = 0; row < dstRect.height(); ++row) {
        std::memcpy(destination.scanLine(dstRect.top() + row) +
                        static_cast<qsizetype>(dstRect.left()) * 4,
                    source.constScanLine(srcOffsetY + row) +
                        static_cast<qsizetype>(srcOffsetX) * 4,
                    rowBytes);
    }
}

double overlapMad(const std::uint8_t* prev, int pw, int ph, const std::uint8_t* curr, int cw,
                  int ch, int dx, int dy, int stride, int& sampleCount) {
    const int x0 = std::max(0, dx);
    const int y0 = std::max(0, dy);
    const int x1 = std::min(pw, cw + dx);
    const int y1 = std::min(ph, ch + dy);
    const int ovW = x1 - x0;
    const int ovH = y1 - y0;
    if (ovW <= 0 || ovH <= 0) {
        sampleCount = 0;
        return 1e9;
    }

    // Inset slightly on large overlaps to reduce scrollbar / border bias.
    const int insetX = ovW > 24 ? std::min(4, ovW / 12) : 0;
    const int insetY = ovH > 24 ? std::min(4, ovH / 12) : 0;
    const int startX = x0 + insetX;
    const int endX = x1 - insetX;
    const int startY = y0 + insetY;
    const int endY = y1 - insetY;

    std::uint64_t sumAbs = 0;
    int count = 0;
    const int step = std::max(1, stride);
    for (int py = startY; py < endY; py += step) {
        const int cy = py - dy;
        const std::uint8_t* pRow = prev + static_cast<size_t>(py) * static_cast<size_t>(pw);
        const std::uint8_t* cRow = curr + static_cast<size_t>(cy) * static_cast<size_t>(cw);
        for (int px = startX; px < endX; px += step) {
            const int cx = px - dx;
            sumAbs += static_cast<std::uint64_t>(
                std::abs(static_cast<int>(pRow[px]) - static_cast<int>(cRow[cx])));
            ++count;
        }
    }
    sampleCount = count;
    return count > 0 ? static_cast<double>(sumAbs) / static_cast<double>(count) : 1e9;
}

} // namespace

OmnidirectionalCanvasStitcher::OmnidirectionalCanvasStitcher(
    std::optional<std::uint64_t> maxOutputPixels) {
    if (maxOutputPixels.has_value() && *maxOutputPixels > 0)
        m_maxOutputPixels = *maxOutputPixels;
}

void OmnidirectionalCanvasStitcher::reset() {
    m_canvas = {};
    m_viewportOrigin = {};
    m_lastFullGray = {};
    m_lastSmallGray = {};
}

OmnidirectionalCanvasStitcher::GrayBuffer
OmnidirectionalCanvasStitcher::toGrayscale(const QImage& rgba) {
    GrayBuffer buffer;
    buffer.width = rgba.width();
    buffer.height = rgba.height();
    buffer.data.resize(static_cast<size_t>(buffer.width) * static_cast<size_t>(buffer.height));
    for (int y = 0; y < buffer.height; ++y) {
        const uchar* src = rgba.constScanLine(y);
        std::uint8_t* dst =
            buffer.data.data() + static_cast<size_t>(y) * static_cast<size_t>(buffer.width);
        for (int x = 0; x < buffer.width; ++x) {
            const int r = src[x * 4 + 0];
            const int g = src[x * 4 + 1];
            const int b = src[x * 4 + 2];
            dst[x] = static_cast<std::uint8_t>((77 * r + 150 * g + 29 * b) >> 8);
        }
    }
    return buffer;
}

OmnidirectionalCanvasStitcher::GrayBuffer
OmnidirectionalCanvasStitcher::downsampleGray(const GrayBuffer& full, int factor) {
    if (factor <= 1 || full.width < factor * 8 || full.height < factor * 8)
        return full;
    GrayBuffer small;
    small.width = full.width / factor;
    small.height = full.height / factor;
    small.data.resize(static_cast<size_t>(small.width) * static_cast<size_t>(small.height));
    const int area = factor * factor;
    for (int y = 0; y < small.height; ++y) {
        for (int x = 0; x < small.width; ++x) {
            int sum = 0;
            for (int dy = 0; dy < factor; ++dy) {
                const std::uint8_t* row =
                    full.data.data() +
                    static_cast<size_t>(y * factor + dy) * static_cast<size_t>(full.width) +
                    static_cast<size_t>(x * factor);
                for (int dx = 0; dx < factor; ++dx)
                    sum += row[dx];
            }
            small.data[static_cast<size_t>(y) * static_cast<size_t>(small.width) +
                       static_cast<size_t>(x)] = static_cast<std::uint8_t>(sum / area);
        }
    }
    return small;
}

double OmnidirectionalCanvasStitcher::frameMeanAbsDiff(const GrayBuffer& a, const GrayBuffer& b) {
    if (a.width != b.width || a.height != b.height || a.data.empty())
        return 1e9;
    std::uint64_t sum = 0;
    const size_t total = a.data.size();
    for (size_t i = 0; i < total; ++i) {
        sum += static_cast<std::uint64_t>(
            std::abs(static_cast<int>(a.data[i]) - static_cast<int>(b.data[i])));
    }
    return static_cast<double>(sum) / static_cast<double>(total);
}

std::optional<OmnidirectionalCanvasStitcher::MatchCandidate>
OmnidirectionalCanvasStitcher::estimateTranslation2D(const GrayBuffer& prevFull,
                                                     const GrayBuffer& currFull,
                                                     const GrayBuffer& prevSmall,
                                                     const GrayBuffer& currSmall, int scale) {
    const int sw = prevSmall.width;
    const int sh = prevSmall.height;
    if (sw != currSmall.width || sh != currSmall.height || sw < 8 || sh < 8)
        return std::nullopt;

    const int maxDx = static_cast<int>(std::floor(sw * 0.72));
    const int maxDy = static_cast<int>(std::floor(sh * 0.72));
    const int minOverlapArea =
        std::max(36, static_cast<int>(std::floor(static_cast<double>(sw * sh) * kMinOverlapRatio)));
    const int coarseStep = (sw >= 96 && sh >= 96) ? 2 : 1;
    const int sampleStride = (sw >= 120 && sh >= 120) ? 2 : 1;

    std::vector<MatchCandidate> topCandidates;
    topCandidates.reserve(8);

    const auto considerCandidate = [&](int dx, int dy, double mad) {
        for (auto& existing : topCandidates) {
            if (std::abs(existing.dx - dx) <= 3 && std::abs(existing.dy - dy) <= 3) {
                if (mad < existing.mad)
                    existing = {dx, dy, mad};
                return;
            }
        }
        if (topCandidates.size() < 6) {
            topCandidates.push_back({dx, dy, mad});
        } else {
            auto worst = std::max_element(
                topCandidates.begin(), topCandidates.end(),
                [](const MatchCandidate& a, const MatchCandidate& b) { return a.mad < b.mad; });
            if (mad < worst->mad)
                *worst = {dx, dy, mad};
        }
    };

    for (int dy = -maxDy; dy <= maxDy; dy += coarseStep) {
        const int ovH = sh - std::abs(dy);
        if (ovH <= 0)
            continue;
        for (int dx = -maxDx; dx <= maxDx; dx += coarseStep) {
            if (dx == 0 && dy == 0)
                continue;
            const int ovW = sw - std::abs(dx);
            if (ovW * ovH < minOverlapArea)
                continue;
            int samples = 0;
            const double mad = overlapMad(prevSmall.data.data(), sw, sh, currSmall.data.data(), sw,
                                          sh, dx, dy, sampleStride, samples);
            if (samples >= 16 && mad < kMaxAcceptedMad * 2.2)
                considerCandidate(dx, dy, mad);
        }
    }

    if (topCandidates.empty())
        return std::nullopt;

    // Refine each top coarse peak at 1px small-scale resolution.
    std::vector<MatchCandidate> refinedSmall;
    refinedSmall.reserve(topCandidates.size());
    for (const auto& seed : topCandidates) {
        MatchCandidate best = seed;
        for (int dy = std::max(-maxDy, seed.dy - 2); dy <= std::min(maxDy, seed.dy + 2); ++dy) {
            for (int dx = std::max(-maxDx, seed.dx - 2); dx <= std::min(maxDx, seed.dx + 2); ++dx) {
                if (dx == 0 && dy == 0)
                    continue;
                if ((sw - std::abs(dx)) * (sh - std::abs(dy)) < minOverlapArea)
                    continue;
                int samples = 0;
                const double mad = overlapMad(prevSmall.data.data(), sw, sh, currSmall.data.data(),
                                              sw, sh, dx, dy, 1, samples);
                if (samples >= 16 && mad < best.mad)
                    best = {dx, dy, mad};
            }
        }
        refinedSmall.push_back(best);
    }

    // Refine in full resolution around top small-scale candidates.
    const int fw = prevFull.width;
    const int fh = prevFull.height;
    const int fullMaxDx = static_cast<int>(std::floor(fw * 0.75));
    const int fullMaxDy = static_cast<int>(std::floor(fh * 0.75));
    const int fullMinArea =
        std::max(64, static_cast<int>(std::floor(static_cast<double>(fw * fh) * kMinOverlapRatio)));
    const int fullStride = (fw >= 400 && fh >= 400) ? 2 : 1;
    const int radius = std::max(1, scale);

    MatchCandidate globalBest{0, 0, 1e9};
    for (const auto& seed : refinedSmall) {
        const int centerX = seed.dx * scale;
        const int centerY = seed.dy * scale;
        for (int dy = std::max(-fullMaxDy, centerY - radius);
             dy <= std::min(fullMaxDy, centerY + radius); ++dy) {
            for (int dx = std::max(-fullMaxDx, centerX - radius);
                 dx <= std::min(fullMaxDx, centerX + radius); ++dx) {
                if (dx == 0 && dy == 0)
                    continue;
                if ((fw - std::abs(dx)) * (fh - std::abs(dy)) < fullMinArea)
                    continue;
                int samples = 0;
                const double mad = overlapMad(prevFull.data.data(), fw, fh, currFull.data.data(),
                                              fw, fh, dx, dy, fullStride, samples);
                if (samples >= 32 && mad < globalBest.mad)
                    globalBest = {dx, dy, mad};
            }
        }
    }

    if (globalBest.mad > kMaxAcceptedMad)
        return std::nullopt;
    return globalBest;
}

OmnidirectionalStitchOutcome OmnidirectionalCanvasStitcher::pushFrame(const QImage& rawFrame) {
    OmnidirectionalStitchOutcome outcome;
    if (rawFrame.isNull() || rawFrame.width() < 16 || rawFrame.height() < 16) {
        outcome.event = OmnidirectionalStitchOutcome::Event::Unmatched;
        return outcome;
    }

    const QImage frame = rawFrame.format() == QImage::Format_RGBA8888
                             ? rawFrame
                             : rawFrame.convertToFormat(QImage::Format_RGBA8888);

    const int effectiveScale = (frame.width() >= 160 && frame.height() >= 160)
                                   ? 4
                                   : ((frame.width() >= 64 && frame.height() >= 64) ? 2 : 1);
    GrayBuffer fullGray = toGrayscale(frame);
    GrayBuffer smallGray = downsampleGray(fullGray, effectiveScale);

    if (m_canvas.isNull()) {
        if (static_cast<std::uint64_t>(frame.width()) *
                static_cast<std::uint64_t>(frame.height()) >
            m_maxOutputPixels) {
            outcome.event = OmnidirectionalStitchOutcome::Event::OutputTooLarge;
            return outcome;
        }
        m_canvas = frame.copy();
        m_canvas.setColorSpace(QColorSpace::SRgb);
        m_viewportOrigin = QPoint(0, 0);
        m_lastFullGray = std::move(fullGray);
        m_lastSmallGray = std::move(smallGray);
        m_pyramidScale = effectiveScale;

        outcome.event = OmnidirectionalStitchOutcome::Event::Initial;
        outcome.viewportOrigin = m_viewportOrigin;
        outcome.canvasSize = m_canvas.size();
        return outcome;
    }

    if (fullGray.width != m_lastFullGray.width || fullGray.height != m_lastFullGray.height) {
        outcome.event = OmnidirectionalStitchOutcome::Event::Unmatched;
        outcome.viewportOrigin = m_viewportOrigin;
        outcome.canvasSize = m_canvas.size();
        return outcome;
    }

    const double dupMad = frameMeanAbsDiff(m_lastSmallGray, smallGray);
    if (dupMad < kDuplicateMadThreshold) {
        outcome.event = OmnidirectionalStitchOutcome::Event::Duplicate;
        outcome.viewportOrigin = m_viewportOrigin;
        outcome.canvasSize = m_canvas.size();
        outcome.matchError = dupMad;
        return outcome;
    }

    const auto match = estimateTranslation2D(m_lastFullGray, fullGray, m_lastSmallGray, smallGray,
                                             m_pyramidScale);
    if (!match.has_value()) {
        outcome.event = OmnidirectionalStitchOutcome::Event::Unmatched;
        outcome.viewportOrigin = m_viewportOrigin;
        outcome.canvasSize = m_canvas.size();
        return outcome;
    }

    const int dx = match->dx;
    const int dy = match->dy;
    int newX = m_viewportOrigin.x() + dx;
    int newY = m_viewportOrigin.y() + dy;

    const int minX = std::min(0, newX);
    const int minY = std::min(0, newY);
    const int maxX = std::max(m_canvas.width(), newX + frame.width());
    const int maxY = std::max(m_canvas.height(), newY + frame.height());
    const int nextW = maxX - minX;
    const int nextH = maxY - minY;

    const bool expanded =
        minX < 0 || minY < 0 || nextW > m_canvas.width() || nextH > m_canvas.height();

    if (expanded) {
        if (static_cast<std::uint64_t>(nextW) * static_cast<std::uint64_t>(nextH) >
            m_maxOutputPixels) {
            outcome.event = OmnidirectionalStitchOutcome::Event::OutputTooLarge;
            outcome.viewportOrigin = m_viewportOrigin;
            outcome.canvasSize = m_canvas.size();
            return outcome;
        }
        QImage expandedCanvas(nextW, nextH, QImage::Format_RGBA8888);
        if (expandedCanvas.isNull()) {
            outcome.event = OmnidirectionalStitchOutcome::Event::OutputTooLarge;
            outcome.viewportOrigin = m_viewportOrigin;
            outcome.canvasSize = m_canvas.size();
            return outcome;
        }
        expandedCanvas.fill(Qt::black);
        expandedCanvas.setColorSpace(QColorSpace::SRgb);
        blitRgba(expandedCanvas, m_canvas, -minX, -minY);
        m_canvas = std::move(expandedCanvas);
        newX -= minX;
        newY -= minY;
    }

    blitRgba(m_canvas, frame, newX, newY);
    m_viewportOrigin = QPoint(newX, newY);
    m_lastFullGray = std::move(fullGray);
    m_lastSmallGray = std::move(smallGray);

    outcome.event = expanded ? OmnidirectionalStitchOutcome::Event::Extended
                             : OmnidirectionalStitchOutcome::Event::Covered;
    outcome.delta = QPoint(dx, dy);
    outcome.viewportOrigin = m_viewportOrigin;
    outcome.canvasSize = m_canvas.size();
    outcome.matchError = match->mad;
    return outcome;
}

QImage OmnidirectionalCanvasStitcher::trimmedImage(int top, int bottom) const {
    if (m_canvas.isNull())
        return {};
    const int clampedTop = std::clamp(top, 0, m_canvas.height() - 1);
    const int clampedBottom = std::clamp(bottom, clampedTop + 1, m_canvas.height());
    if (clampedTop == 0 && clampedBottom == m_canvas.height())
        return m_canvas.copy();
    return m_canvas.copy(0, clampedTop, m_canvas.width(), clampedBottom - clampedTop);
}

QImage OmnidirectionalCanvasStitcher::renderScaledPreview(int previewWidth) const {
    if (m_canvas.isNull() || previewWidth <= 0)
        return {};
    const qreal scale =
        static_cast<qreal>(previewWidth) / static_cast<qreal>(std::max(1, m_canvas.width()));
    const int targetHeight =
        std::max(1, qCeil(static_cast<qreal>(m_canvas.height()) * scale));
    QImage scaled = m_canvas.scaled(QSize(previewWidth, targetHeight), Qt::IgnoreAspectRatio,
                                    Qt::SmoothTransformation);
    if (scaled.format() != QImage::Format_RGBA8888)
        scaled = scaled.convertToFormat(QImage::Format_RGBA8888);
    return scaled;
}

} // namespace snow_shot::presentation
