#pragma once

#include "annotation/AnnotationTypes.h"
#include <array>
#include <vector>

namespace justsnip {

class AnnotationManager {
public:
    void Clear();

    uint32_t AddAnnotation(Annotation item);
    const std::vector<Annotation>& Items() const { return items_; }

    // Undo / Redo
    bool CanUndo() const { return !undoStack_.empty(); }
    bool CanRedo() const { return !redoStack_.empty(); }
    bool Undo();
    bool Redo();

    // Returns the 8 resize handle positions for a rectangle (NW,N,NE,E,SE,S,SW,W)
    static std::array<D2D1_POINT_2F, 8> GetRectHandles(const D2D1_RECT_F& r);

private:
    void PushUndoState(std::vector<Annotation> snapshot);

    std::vector<Annotation> items_;
    std::vector<std::vector<Annotation>> undoStack_;
    std::vector<std::vector<Annotation>> redoStack_;
    uint32_t nextId_ = 1;
};

} // namespace justsnip
