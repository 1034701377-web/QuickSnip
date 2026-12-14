#pragma once

#include "common/types.h"
#include <objidl.h>
#include <gdiplus.h>
#include <vector>

namespace qs {

class AnnotationStack {
public:
    void clear();
    void push(Annotation ann);
    bool canUndo() const { return !items_.empty(); }
    bool canRedo() const { return !redo_.empty(); }
    void undo();
    void redo();
    int nextStepNumber() const;

    const std::vector<Annotation>& items() const { return items_; }

    // Set/clear live in-progress annotation (drawn on top of committed items during dragging).
    void setActive(const Annotation* ann);
    void clearActive();
    const Annotation* active() const { return hasActive_ ? &active_ : nullptr; }

private:
    std::vector<Annotation> items_;
    std::vector<Annotation> redo_;
    bool hasActive_ = false;
    Annotation active_;
};

// Apply mosaic (pixelate or Gaussian blur) along brush points directly onto a BGRA PixelBuffer,
// clipped to clipRect (in buffer coordinates).
void applyMosaicToBuffer(PixelBuffer& target, const PixelBuffer& sourceClean, const Annotation& ann, const RectI& clipRect);

// Render a single non-mosaic annotation onto Gdiplus::Graphics.
// offsetX/offsetY are subtracted from annotation coordinates (e.g. selection.left/top when rendering cropped image).
void renderVectorAnnotation(Gdiplus::Graphics& g, const Annotation& ann, int offsetX = 0, int offsetY = 0);

// Render all annotations (both mosaic and vector) onto a cropped final PixelBuffer of selectionRect.
// fullCleanBuffer: un-annotated full virtual screen buffer.
// selectionRect: selection in buffer coordinates.
PixelBuffer renderFinalAnnotatedImage(
    const PixelBuffer& fullCleanBuffer,
    const RectI& selectionRect,
    const AnnotationStack& stack);

// Render all annotations onto a live GDI+ Graphics surface (buffer coordinates) for overlay preview.
// Mosaic annotations are applied into scratchRegionBuffer first or directly rendered from cleanBuffer.
void renderOverlayAnnotations(
    Gdiplus::Graphics& g,
    const PixelBuffer& fullCleanBuffer,
    const RectI& selectionRect,
    const AnnotationStack& stack);

} // namespace qs
