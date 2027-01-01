// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOMNIDIRECTIONALSTITCHER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOMNIDIRECTIONALSTITCHER_H

#include <QImage>
#include <QPoint>
#include <QSize>

#include <cstdint>
#include <optional>
#include <vector>

namespace snow_shot::presentation {

struct OmnidirectionalStitchOutcome final {
    enum class Event {
        Initial,
        Duplicate,
        Unmatched,
        Covered,
        Extended,
        OutputTooLarge,
    };

    Event event = Event::Unmatched;
    QPoint delta;          // (dx, dy) displacement of current frame relative to previous frame
    QPoint viewportOrigin; // current frame top-left in canvas coordinates
    QSize canvasSize;
    double matchError = 0.0;
};

class OmnidirectionalCanvasStitcher final {
  public:
    explicit OmnidirectionalCanvasStitcher(
        std::optional<std::uint64_t> maxOutputPixels = std::nullopt);

    void reset();
    [[nodiscard]] OmnidirectionalStitchOutcome pushFrame(const QImage& frame);

    [[nodiscard]] bool isEmpty() const {
        return m_canvas.isNull();
    }
    [[nodiscard]] QSize canvasSize() const {
        return m_canvas.size();
    }
    [[nodiscard]] QPoint viewportOrigin() const {
        return m_viewportOrigin;
    }
    [[nodiscard]] QImage canvasImage() const {
        return m_canvas;
    }
    [[nodiscard]] QImage trimmedImage(int top, int bottom) const;
    [[nodiscard]] QImage renderScaledPreview(int previewWidth = 128) const;

  private:
    struct GrayBuffer {
        int width = 0;
        int height = 0;
        std::vector<std::uint8_t> data;
    };

    [[nodiscard]] static GrayBuffer toGrayscale(const QImage& rgba);
    [[nodiscard]] static GrayBuffer downsampleGray(const GrayBuffer& full, int factor);
    [[nodiscard]] static double frameMeanAbsDiff(const GrayBuffer& a, const GrayBuffer& b);

    struct MatchCandidate {
        int dx = 0;
        int dy = 0;
        double mad = 1e9;
    };

    [[nodiscard]] static std::optional<MatchCandidate>
    estimateTranslation2D(const GrayBuffer& prevFull, const GrayBuffer& currFull,
                          const GrayBuffer& prevSmall, const GrayBuffer& currSmall, int scale);

    std::uint64_t m_maxOutputPixels = 64ULL * 1024ULL * 1024ULL;
    QImage m_canvas;
    QPoint m_viewportOrigin;
    GrayBuffer m_lastFullGray;
    GrayBuffer m_lastSmallGray;
    int m_pyramidScale = 4;
};

} // namespace snow_shot::presentation

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOMNIDIRECTIONALSTITCHER_H
