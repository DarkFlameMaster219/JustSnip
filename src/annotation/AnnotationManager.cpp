#include "annotation/AnnotationManager.h"

namespace justsnip {

void AnnotationManager::Clear() {
    items_.clear();
    undoStack_.clear();
    redoStack_.clear();
    nextId_ = 1;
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

bool AnnotationManager::Undo() {
    if (undoStack_.empty()) {
        return false;
    }
    redoStack_.push_back(std::move(items_));
    items_ = std::move(undoStack_.back());
    undoStack_.pop_back();
    return true;
}

bool AnnotationManager::Redo() {
    if (redoStack_.empty()) {
        return false;
    }
    undoStack_.push_back(std::move(items_));
    items_ = std::move(redoStack_.back());
    redoStack_.pop_back();
    return true;
}

} // namespace justsnip
