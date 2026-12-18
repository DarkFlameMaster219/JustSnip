#pragma once

#include "annotation/AnnotationTypes.h"
#include <optional>
#include <vector>

namespace justsnip {

struct HitResult {
    uint32_t annotationId = 0;
    EditHandle handle = EditHandle::None;
    bool Hit() const { return annotationId != 0 && handle != EditHandle::None; }
};

class AnnotationManager {
public:
    void Clear();

    uint32_t AddAnnotation(Annotation item);
    bool ReplaceAnnotation(const Annotation& updated);
    bool DeleteSelected();

    const std::vector<Annotation>& Items() const { return items_; }
    Annotation* FindById(uint32_t id);
    const Annotation* FindById(uint32_t id) const;

    uint32_t SelectedId() const { return selectedId_; }
    void Select(uint32_t id) { selectedId_ = id; }
    void ClearSelection() { selectedId_ = 0; }
    const Annotation* GetSelected() const { return FindById(selectedId_); }

    // Hit testing: checks handles of the currently selected annotation first,
    // then tests bodies in reverse Z-order (topmost first).
    HitResult HitTest(D2D1_POINT_2F pt, float handleRadius = 8.0f, float bodyTolerance = 7.0f) const;
    EditHandle HitTestHandles(const Annotation& item, D2D1_POINT_2F pt, float handleRadius) const;
    bool HitTestBody(const Annotation& item, D2D1_POINT_2F pt, float tolerance) const;

    // Secondary editing workflow: snapshot before drag -> live preview drag -> commit to undo stack
    void BeginInteractiveEdit(uint32_t id);
    void ApplyInteractiveDrag(EditHandle handle, float dx, float dy, bool constrainAspect);
    void EndInteractiveEdit(bool commit);

    // Live style edits on the currently selected annotation
    bool UpdateSelectedColor(D2D1_COLOR_F color);
    bool UpdateSelectedSizeTier(int sizeTier);

    // Undo / Redo
    bool CanUndo() const { return !undoStack_.empty(); }
    bool CanRedo() const { return !redoStack_.empty(); }
    bool Undo();
    bool Redo();

    // Pure geometry transform helper (also used by unit tests)
    static Annotation ComputeTransformed(
        const Annotation& base,
        EditHandle handle,
        float dx,
        float dy,
        bool constrainAspect);

    // Returns the 8 resize handle positions for Rect/Ellipse (NW,N,NE,E,SE,S,SW,W)
    static std::array<D2D1_POINT_2F, 8> GetRectHandles(const D2D1_RECT_F& r);

private:
    void PushUndoState(std::vector<Annotation> snapshot);

    std::vector<Annotation> items_;
    std::vector<std::vector<Annotation>> undoStack_;
    std::vector<std::vector<Annotation>> redoStack_;
    uint32_t nextId_ = 1;
    uint32_t selectedId_ = 0;

    bool editingActive_ = false;
    uint32_t editingId_ = 0;
    Annotation editingInitialItem_{};
    std::vector<Annotation> editingPreSnapshot_;
    bool editingModified_ = false;
};

} // namespace justsnip
