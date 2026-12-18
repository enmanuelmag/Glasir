// SPDX-License-Identifier: MIT
#pragma once
#include "chroma.h"
#include "ui_widgets.h"
#include <optional>

namespace glasir::ui {
inline std::optional<Chroma> chroma_toggle(Chroma mode) {
    bool enabled = mode == Chroma::Hybrid;
    if (toggle("Enhanced Chroma Reconstruction", &enabled,
               "Use brightness and colour edges to refine fine colour details in subsampled video. "
               "Turn off for linear interpolation."))
        return enabled ? Chroma::Hybrid : Chroma::Linear;
    return std::nullopt;
}
}  // namespace glasir::ui
