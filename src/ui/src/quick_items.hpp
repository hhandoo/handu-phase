// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Qt Quick scene-graph back end of the render list (ADR 0001): a QQuickItem whose content is a
// RenderList, converted to vertex-coloured QSGGeometryNodes in updatePaintNode().
//
// The list is built on the GUI thread in updatePolish() by a builder function that the owner sets;
// updatePaintNode() runs on the render thread while the GUI thread is blocked, so it reads the
// list without further synchronisation. Geometry buffers are reallocated only when their vertex
// count changes.

#pragma once

#include "render_list.hpp"

#include <QQuickItem>

#include <atomic>
#include <cstddef>
#include <functional>

namespace hp::ui {

class RenderListItem final : public QQuickItem {
    Q_OBJECT
public:
    /// Fills the list for the item's current size (logical pixels) and device pixel ratio.
    using Builder = std::function<void(RenderList& list, float width, float height, float dpr)>;

    explicit RenderListItem(QQuickItem* parent = nullptr);

    void setBuilder(Builder builder);
    /// Rebuilds the list before the next frame and schedules that frame.
    void invalidate();

    /// The list of the latest polish (GUI thread).
    [[nodiscard]] const RenderList& renderList() const noexcept { return list_; }
    /// Vertices uploaded by the latest updatePaintNode() (any thread).
    [[nodiscard]] std::size_t lastVertexCount() const noexcept { return last_vertices_.load(std::memory_order_relaxed); }
    /// updatePaintNode() calls so far (any thread).
    [[nodiscard]] std::size_t paintCount() const noexcept { return paints_.load(std::memory_order_relaxed); }
    /// updatePolish() calls so far (GUI thread).
    [[nodiscard]] std::size_t polishCount() const noexcept { return polishes_; }

protected:
    void updatePolish() override;
    QSGNode* updatePaintNode(QSGNode* old, UpdatePaintNodeData* data) override;
    void geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) override;

private:
    Builder builder_;
    RenderList list_;
    float dpr_ = 1.0f;
    std::atomic<std::size_t> last_vertices_{0};
    std::atomic<std::size_t> paints_{0};
    std::size_t polishes_ = 0;
};

} // namespace hp::ui
