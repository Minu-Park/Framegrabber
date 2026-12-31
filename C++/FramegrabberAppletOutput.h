#pragma once

#include <sisoboards.h>
#include <string_view>

namespace FramegrabberDetail
{
/**
 * An exact board + running applet identity with a documented unused fourth sample for FG_RGBA8/BGRA8.
 * AW001883 v02 (IC 4C SingleArea), AW001887 v02 (imaFlex Penta PentaLine), 2025-02-25.
 * Never extrapolate to other versions/applets/boards or infer padding by looking for zero-valued alpha.
 * The caller supplies actual SDK readbacks, not catalog fallback identity.
 */
[[nodiscard]] inline bool hasDocumentedZeroFourthSample(const int boardType,
                                                         const std::string_view appletStem,
                                                         const std::string_view version) noexcept
{
    return (boardType == PN_MICROENABLE6_CXP12_IC_4C && appletStem == "Acq_SingleCXP12Area" && version == "2.5.8.0")
        || (boardType == PN_MICROENABLE6_IMAFLEX_CXP12_PENTA && appletStem == "Acq_PentaCXP12Line" && version == "1.1.3.0");
}
} // namespace FramegrabberDetail
