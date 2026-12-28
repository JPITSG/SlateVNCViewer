#pragma once
#include "geometry.hpp"

namespace slate {
// Shrinks or enlarges a picture of w by h pixels without a graphics card. A pixel of the result is
// the average of what it covers, which keeps small text readable and edges sharp. Nothing else
// matters for it, so a part that is drawn alone always fits the rest. All four bytes count alike.
// "target" says where the whole picture goes in "to", "part" what to draw of that.
void scale(const Pixel* from, int w, int h, Pixel* to, int rowLength, const Rect& target, const Rect& part);
} // namespace slate
