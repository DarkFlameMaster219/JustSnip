#include "annotation/AnnotationManager.h"

#include <algorithm>
#include <cmath>

namespace justsnip {

namespace {

float DistSq(D2D1_POINT_2F a, D2D1_POINT_2F b) {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    return dx * dx + dy * dy;
}

float DistPointToSegment(D2D1_POINT_2F p, D2D1_POINT_2F a, D2D1_POINT_2F b) {
    const float vx = b.x - a.x;
    const float vy = b.y - a.y;
    const float lenSq = vx * vx + vy * vy;
    if (lenSq < 1e-4f) {
        return std::sqrt(DistSq(p, a));
    }
    const float t = std::clamp(((p.x - a.x) * vx + (p.y - a.y) * vy) / lenSq, 0.0f, 1.0f);
    D2D1_POINT_2F proj{a.x + t * vx, a.y + t * vy};
    return std::sqrt(DistSq(p, proj));
}

bool PointInRectInflated(D2D1_POINT_2F p, D2D1_RECT_F r, float pad) {
    r = NormalizeRectF(r);
    return p.x >= r.left - pad && p.x <= r.right + pad &&
           p.y >= r.top - pad && p.y <= r.bottom + pad;
}

} // namespace

void AnnotationManager::Clear() {
    items_.clear();
    undoStack_.clear();
    redoStack_.clear();
    nextId_ = 1;
    selectedId_ = 0;
    editingActive_ = false;
    editingId_ = 0;
    editingModified_ = false;
}

void AnnotationManager::PushUndoState(std::vector<Annotation> snapshot) {
    undoStack_.push_back(std::move(snapshot));
    if (undoStack_.size() > 100) {
        undoStack_.erase(undoStack_.begin());
    }
    redoStack_.clear();
}

uint32_t AnnotationManager::AddAnnotation(Annotation item) {
    PushUndoState(items_);
    item.id = nextId_++;
    if (item.kind == AnnotationKind::Rect || item.kind == AnnotationKind::Ellipse) {
        item.bounds = NormalizeRectF(item.bounds);
    }
    const uint32_t id = item.id;
    items_.push_back(std::move(item));
    return id;
}

bool AnnotationManager::ReplaceAnnotation(const Annotation& updated) {
    for (auto& it : items_) {
        if (it.id == updated.id) {
            PushUndoState(items_);
            it = updated;
            return true;
        }
    }
    return false;
}

bool AnnotationManager::DeleteSelected() {
    if (selectedId_ == 0) {
        return false;
    }
    auto it = std::find_if(items_.begin(), items_.end(), [this](const Annotation& a) {
        return a.id == selectedId_;
    });
    if (it == items_.end()) {
        selectedId_ = 0;
        return false;
    }
    PushUndoState(items_);
    items_.erase(it);
    selectedId_ = 0;
    return true;
}

Annotation* AnnotationManager::FindById(uint32_t id) {
    if (id == 0) return nullptr;
    for (auto& it : items_) {
        if (it.id == id) return &it;
    }
    return nullptr;
}

const Annotation* AnnotationManager::FindById(uint32_t id) const {
    if (id == 0) return nullptr;
    for (const auto& it : items_) {
        if (it.id == id) return &it;
    }
    return nullptr;
}

std::array<D2D1_POINT_2F, 8> AnnotationManager::GetRectHandles(const D2D1_RECT_F& raw) {
    const D2D1_RECT_F r = NormalizeRectF(raw);
    const float mx = (r.left + r.right) * 0.5f;
    const float my = (r.top + r.bottom) * 0.5f;
    return {{
        {r.left, r.top},     // NW
        {mx, r.top},         // N
        {r.right, r.top},    // NE
        {r.right, my},       // E
        {r.right, r.bottom}, // SE
        {mx, r.bottom},      // S
        {r.left, r.bottom},  // SW
        {r.left, my},        // W
    }};
}

EditHandle AnnotationManager::HitTestHandles(const Annotation& item, D2D1_POINT_2F pt, float handleRadius) const {
    const float radSq = handleRadius * handleRadius;
    if (item.kind == AnnotationKind::Rect || item.kind == AnnotationKind::Ellipse) {
        static constexpr std::array<EditHandle, 8> kHandles = {
            EditHandle::ResizeNW, EditHandle::ResizeN, EditHandle::ResizeNE, EditHandle::ResizeE,
            EditHandle::ResizeSE, EditHandle::ResizeS, EditHandle::ResizeSW, EditHandle::ResizeW};
        const auto pts = GetRectHandles(item.bounds);
        for (size_t i = 0; i < pts.size(); ++i) {
            if (DistSq(pt, pts[i]) <= radSq) {
                return kHandles[i];
            }
        }
    } else if (item.kind == AnnotationKind::Arrow) {
        if (DistSq(pt, item.endPt) <= radSq) {
            return EditHandle::ArrowEnd;
        }
        if (DistSq(pt, item.startPt) <= radSq) {
            return EditHandle::ArrowStart;
        }
    }
    return EditHandle::None;
}

bool AnnotationManager::HitTestBody(const Annotation& item, D2D1_POINT_2F pt, float tolerance) const {
    switch (item.kind) {
        case AnnotationKind::Rect: {
            const D2D1_RECT_F r = NormalizeRectF(item.bounds);
            const float tol = std::max(tolerance, item.strokeWidth * 0.6f + 4.0f);
            const D2D1_POINT_2F tl{r.left, r.top};
            const D2D1_POINT_2F tr{r.right, r.top};
            const D2D1_POINT_2F br{r.right, r.bottom};
            const D2D1_POINT_2F bl{r.left, r.bottom};
            return DistPointToSegment(pt, tl, tr) <= tol ||
                   DistPointToSegment(pt, tr, br) <= tol ||
                   DistPointToSegment(pt, br, bl) <= tol ||
                   DistPointToSegment(pt, bl, tl) <= tol;
        }
        case AnnotationKind::Ellipse: {
            const D2D1_RECT_F r = NormalizeRectF(item.bounds);
            const float rx = (r.right - r.left) * 0.5f;
            const float ry = (r.bottom - r.top) * 0.5f;
            if (rx < 2.0f || ry < 2.0f) {
                return PointInRectInflated(pt, r, tolerance);
            }
            const float cx = (r.left + r.right) * 0.5f;
            const float cy = (r.top + r.bottom) * 0.5f;
            const float nx = (pt.x - cx) / rx;
            const float ny = (pt.y - cy) / ry;
            const float radial = std::sqrt(nx * nx + ny * ny);
            const float avgR = (rx + ry) * 0.5f;
            const float approxDist = std::fabs(radial - 1.0f) * avgR;
            const float tol = std::max(tolerance, item.strokeWidth * 0.6f + 4.0f);
            return approxDist <= tol;
        }
        case AnnotationKind::Arrow: {
            const float tol = std::max(tolerance, item.strokeWidth * 1.6f + 5.0f);
            return DistPointToSegment(pt, item.startPt, item.endPt) <= tol;
        }
        case AnnotationKind::Text: {
            return PointInRectInflated(pt, item.bounds, 5.0f);
        }
        case AnnotationKind::Pen: {
            if (item.points.empty()) return false;
            const float tol = std::max(tolerance, item.strokeWidth * 0.6f + 5.0f);
            if (item.points.size() == 1) {
                return std::sqrt(DistSq(pt, item.points[0])) <= tol;
            }
            for (size_t i = 1; i < item.points.size(); ++i) {
                if (DistPointToSegment(pt, item.points[i - 1], item.points[i]) <= tol) {
                    return true;
                }
            }
            return false;
        }
        case AnnotationKind::Mosaic:
            // Mosaic remains a background masking layer so shapes drawn over it are easy to pick
            return false;
    }
    return false;
}

HitResult AnnotationManager::HitTest(D2D1_POINT_2F pt, float handleRadius, float bodyTolerance) const {
    if (selectedId_ != 0) {
        if (const Annotation* sel = FindById(selectedId_)) {
            const EditHandle h = HitTestHandles(*sel, pt, handleRadius);
            if (h != EditHandle::None) {
                return HitResult{sel->id, h};
            }
        }
    }

    for (auto it = items_.rbegin(); it != items_.rend(); ++it) {
        if (HitTestBody(*it, pt, bodyTolerance)) {
            return HitResult{it->id, EditHandle::MoveBody};
        }
    }
    return HitResult{};
}

Annotation AnnotationManager::ComputeTransformed(
    const Annotation& base,
    EditHandle handle,
    float dx,
    float dy,
    bool constrainAspect) {
    Annotation out = base;
    if (handle == EditHandle::MoveBody) {
        out.bounds.left += dx;
        out.bounds.right += dx;
        out.bounds.top += dy;
        out.bounds.bottom += dy;
        out.startPt.x += dx;
        out.startPt.y += dy;
        out.endPt.x += dx;
        out.endPt.y += dy;
        for (auto& p : out.points) {
            p.x += dx;
            p.y += dy;
        }
        return out;
    }

    if (out.kind == AnnotationKind::Arrow) {
        if (handle == EditHandle::ArrowStart) {
            out.startPt.x += dx;
            out.startPt.y += dy;
        } else if (handle == EditHandle::ArrowEnd) {
            out.endPt.x += dx;
            out.endPt.y += dy;
        }
        return out;
    }

    if (out.kind == AnnotationKind::Rect || out.kind == AnnotationKind::Ellipse) {
        D2D1_RECT_F r = NormalizeRectF(base.bounds);
        switch (handle) {
            case EditHandle::ResizeNW: r.left += dx; r.top += dy; break;
            case EditHandle::ResizeN:  r.top += dy; break;
            case EditHandle::ResizeNE: r.right += dx; r.top += dy; break;
            case EditHandle::ResizeE:  r.right += dx; break;
            case EditHandle::ResizeSE: r.right += dx; r.bottom += dy; break;
            case EditHandle::ResizeS:  r.bottom += dy; break;
            case EditHandle::ResizeSW: r.left += dx; r.bottom += dy; break;
            case EditHandle::ResizeW:  r.left += dx; break;
            default: break;
        }

        if (constrainAspect &&
            (handle == EditHandle::ResizeNW || handle == EditHandle::ResizeNE ||
             handle == EditHandle::ResizeSE || handle == EditHandle::ResizeSW)) {
            const float w = r.right - r.left;
            const float h = r.bottom - r.top;
            const float side = std::max(std::fabs(w), std::fabs(h));
            if (handle == EditHandle::ResizeNW) {
                r.left = r.right - (w < 0 ? -side : side);
                r.top = r.bottom - (h < 0 ? -side : side);
            } else if (handle == EditHandle::ResizeNE) {
                r.right = r.left + (w < 0 ? -side : side);
                r.top = r.bottom - (h < 0 ? -side : side);
            } else if (handle == EditHandle::ResizeSW) {
                r.left = r.right - (w < 0 ? -side : side);
                r.bottom = r.top + (h < 0 ? -side : side);
            } else {
                r.right = r.left + (w < 0 ? -side : side);
                r.bottom = r.top + (h < 0 ? -side : side);
            }
        }
        out.bounds = NormalizeRectF(r);
    }
    return out;
}

void AnnotationManager::BeginInteractiveEdit(uint32_t id) {
    const Annotation* item = FindById(id);
    if (!item) {
        editingActive_ = false;
        return;
    }
    editingActive_ = true;
    editingId_ = id;
    editingInitialItem_ = *item;
    editingPreSnapshot_ = items_;
    editingModified_ = false;
    selectedId_ = id;
}

void AnnotationManager::ApplyInteractiveDrag(EditHandle handle, float dx, float dy, bool constrainAspect) {
    if (!editingActive_) return;
    Annotation* target = FindById(editingId_);
    if (!target) return;
    *target = ComputeTransformed(editingInitialItem_, handle, dx, dy, constrainAspect);
    if (std::fabs(dx) > 0.5f || std::fabs(dy) > 0.5f) {
        editingModified_ = true;
    }
}

void AnnotationManager::EndInteractiveEdit(bool commit) {
    if (!editingActive_) return;
    if (commit && editingModified_) {
        PushUndoState(std::move(editingPreSnapshot_));
    } else if (!commit) {
        items_ = std::move(editingPreSnapshot_);
    }
    editingActive_ = false;
    editingId_ = 0;
    editingModified_ = false;
    editingPreSnapshot_.clear();
}

bool AnnotationManager::UpdateSelectedColor(D2D1_COLOR_F color) {
    Annotation* sel = FindById(selectedId_);
    if (!sel || sel->kind == AnnotationKind::Mosaic) {
        return false;
    }
    PushUndoState(items_);
    sel->color = color;
    return true;
}

bool AnnotationManager::UpdateSelectedSizeTier(int sizeTier) {
    Annotation* sel = FindById(selectedId_);
    if (!sel) return false;
    sizeTier = std::clamp(sizeTier, 0, 2);
    if (sel->sizeTier == sizeTier) return false;
    PushUndoState(items_);
    sel->sizeTier = sizeTier;
    if (sel->kind == AnnotationKind::Text) {
        sel->fontSize = FontSizeForTier(sizeTier);
    } else if (sel->kind == AnnotationKind::Mosaic) {
        sel->strokeWidth = MosaicWidthForTier(sizeTier);
    } else {
        sel->strokeWidth = ShapeStrokeForTier(sizeTier);
    }
    return true;
}

bool AnnotationManager::Undo() {
    if (undoStack_.empty()) {
        return false;
    }
    redoStack_.push_back(std::move(items_));
    items_ = std::move(undoStack_.back());
    undoStack_.pop_back();
    if (!FindById(selectedId_)) {
        selectedId_ = 0;
    }
    return true;
}

bool AnnotationManager::Redo() {
    if (redoStack_.empty()) {
        return false;
    }
    undoStack_.push_back(std::move(items_));
    items_ = std::move(redoStack_.back());
    redoStack_.pop_back();
    if (!FindById(selectedId_)) {
        selectedId_ = 0;
    }
    return true;
}

} // namespace justsnip
