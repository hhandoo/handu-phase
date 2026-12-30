// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "quick_items.hpp"

#include <QQuickWindow>
#include <QSGGeometry>
#include <QSGGeometryNode>
#include <QSGVertexColorMaterial>

#include <algorithm>
#include <utility>

namespace hp::ui {

namespace {

using Vertex = QSGGeometry::ColoredPoint2D;

QSGGeometryNode* make_node(QSGGeometry::DrawingMode mode) {
    auto* node = new QSGGeometryNode;
    auto* geometry = new QSGGeometry(QSGGeometry::defaultAttributes_ColoredPoint2D(), 0);
    geometry->setDrawingMode(mode);
    geometry->setVertexDataPattern(QSGGeometry::StreamPattern);
    geometry->setLineWidth(1.0f);
    node->setGeometry(geometry);
    node->setFlag(QSGNode::OwnsGeometry);
    node->setMaterial(new QSGVertexColorMaterial);
    node->setFlag(QSGNode::OwnsMaterial);
    return node;
}

/// Vertex colours are premultiplied.
void set_vertex(Vertex& v, float x, float y, Rgba c) {
    const auto a = static_cast<unsigned>(c & 0xFFu);
    const auto ch = [a](Rgba value) { return static_cast<unsigned char>((value & 0xFFu) * a / 255u); };
    v.set(x, y, ch(c >> 24), ch(c >> 16), ch(c >> 8), static_cast<unsigned char>(a));
}

int fill_rects(QSGGeometryNode* node, const std::vector<RlRect>& rects) {
    QSGGeometry* g = node->geometry();
    const int count = static_cast<int>(rects.size() * 6);
    if (g->vertexCount() != count) {
        g->allocate(count);
    }
    Vertex* v = g->vertexDataAsColoredPoint2D();
    for (const RlRect& r : rects) {
        const float x0 = r.x;
        const float y0 = r.y;
        const float x1 = r.x + r.w;
        const float y1 = r.y + r.h;
        set_vertex(v[0], x0, y0, r.rgba);
        set_vertex(v[1], x1, y0, r.rgba);
        set_vertex(v[2], x0, y1, r.rgba);
        set_vertex(v[3], x1, y0, r.rgba);
        set_vertex(v[4], x1, y1, r.rgba);
        set_vertex(v[5], x0, y1, r.rgba);
        v += 6;
    }
    node->markDirty(QSGNode::DirtyGeometry);
    return count;
}

int fill_columns(QSGGeometryNode* node, const RenderList& list, float dpr) {
    QSGGeometry* g = node->geometry();
    const int count = static_cast<int>(list.minmax.size() * 2);
    if (g->vertexCount() != count) {
        g->allocate(count);
    }
    Vertex* v = g->vertexDataAsColoredPoint2D();
    const float min_h = 1.0f / std::max(1.0f, dpr); // at least one device pixel
    for (const RlColumns& run : list.columns) {
        const peaks::MinMax* mm = list.minmax.data() + run.first;
        for (std::uint32_t i = 0; i < run.count; ++i) {
            const float x = run.x0 + (static_cast<float>(i) + 0.5f) * run.dx;
            const float top = run.y_mid - mm[i].max * run.half_h;
            float bottom = run.y_mid - mm[i].min * run.half_h;
            if (bottom - top < min_h) {
                bottom = top + min_h;
            }
            set_vertex(v[0], x, top, run.rgba);
            set_vertex(v[1], x, bottom, run.rgba);
            v += 2;
        }
    }
    node->markDirty(QSGNode::DirtyGeometry);
    return count;
}

} // namespace

RenderListItem::RenderListItem(QQuickItem* parent) : QQuickItem(parent) {
    setFlag(ItemHasContents, true);
}

void RenderListItem::setBuilder(Builder builder) {
    builder_ = std::move(builder);
    invalidate();
}

void RenderListItem::invalidate() {
    polish();
    update();
}

void RenderListItem::geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) {
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size()) {
        invalidate();
    }
}

void RenderListItem::updatePolish() {
    ++polishes_;
    dpr_ = window() != nullptr ? static_cast<float>(window()->effectiveDevicePixelRatio()) : 1.0f;
    if (builder_) {
        builder_(list_, static_cast<float>(width()), static_cast<float>(height()), dpr_);
    } else {
        list_.clear();
    }
}

QSGNode* RenderListItem::updatePaintNode(QSGNode* old, UpdatePaintNodeData*) {
    QSGNode* root = old;
    if (root == nullptr) {
        root = new QSGNode;
        root->appendChildNode(make_node(QSGGeometry::DrawTriangles)); // rectangles
        root->appendChildNode(make_node(QSGGeometry::DrawLines));     // waveform columns
        root->appendChildNode(make_node(QSGGeometry::DrawTriangles)); // overlay
    }
    auto* rects = static_cast<QSGGeometryNode*>(root->childAtIndex(0));
    auto* columns = static_cast<QSGGeometryNode*>(root->childAtIndex(1));
    auto* overlay = static_cast<QSGGeometryNode*>(root->childAtIndex(2));
    int vertices = fill_rects(rects, list_.rects);
    vertices += fill_columns(columns, list_, dpr_);
    vertices += fill_rects(overlay, list_.overlay);
    last_vertices_.store(static_cast<std::size_t>(vertices), std::memory_order_relaxed);
    paints_.fetch_add(1, std::memory_order_relaxed);
    return root;
}

} // namespace hp::ui
