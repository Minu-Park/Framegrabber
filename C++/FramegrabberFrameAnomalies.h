#pragma once

/**
 * @file FramegrabberFrameAnomalies.h
 * @brief Bounded, allocation-free record of the data anomalies fitted into one DMA frame.
 *
 * Playground never rejects device data for a validation reason: a short, padded, oversized or
 * unknown-format transfer is described as far as possible and published. Each contradiction to what
 * was configured is recorded here instead, with fixed numeric evidence only.
 * The record is a plain value with fixed capacity, so the per-frame path allocates nothing.
 */

#include <array>
#include <cstddef>
#include <cstdint>

namespace FramegrabberDetail
{

/** @brief How a transfer differs from what was configured, or why it has no image. */
enum class FrameAnomalyReason : std::uint8_t
{
    /** FG_TRANSFER_LEN could not be read; the declared frame size was assumed readable. */
    TransferLengthUnavailable,
    /** The transfer is larger than the DMA buffer; only the buffer's bytes were read. */
    TransferExceedsBuffer,
    /** Fewer bytes arrived than the planned image holds; the rest is missing. */
    ShortTransfer,
    /** The transfer length cuts a declared row short; the declared geometry was used. */
    PartialRowLength,
    /** The received prefix is smaller than one pixel; the declared geometry was used. */
    RowSmallerThanPixel,
    /** Reserved diagnostic for previously inferred narrow geometry; never inferred from transfer length. */
    GeometryNarrowed,
    /** No supported typed image fits; the original readable source component is published without an image. */
    UnknownFormatRaw,
    /** Width, height or stride was unusable for a typed image; original bytes are retained without inventing rows. */
    InvalidGeometryRaw,
    /** The rows lie closer together than their pixels need; columns without room are not part of the image. */
    ShortRows,
    /** A YCbCr 4:2:2 or BiColor image has an odd width; the last column is not part of the image. */
    OddWidthTrimmed
};

inline constexpr std::size_t kFrameAnomalyReasonCount =
    static_cast<std::size_t>(FrameAnomalyReason::OddWidthTrimmed) + 1U;

/** @brief Returns a stable lowercase name for diagnostics. */
[[nodiscard]] constexpr const char* frameAnomalyName(const FrameAnomalyReason reason) noexcept
{
    switch (reason)
    {
    case FrameAnomalyReason::TransferLengthUnavailable: return "transfer_length_unavailable";
    case FrameAnomalyReason::TransferExceedsBuffer: return "transfer_exceeds_buffer";
    case FrameAnomalyReason::ShortTransfer: return "short_transfer";
    case FrameAnomalyReason::PartialRowLength: return "partial_row_length";
    case FrameAnomalyReason::RowSmallerThanPixel: return "row_smaller_than_pixel";
    case FrameAnomalyReason::GeometryNarrowed: return "geometry_narrowed";
    case FrameAnomalyReason::UnknownFormatRaw: return "unknown_format_raw";
    case FrameAnomalyReason::InvalidGeometryRaw: return "invalid_geometry_raw";
    case FrameAnomalyReason::ShortRows: return "short_rows";
    case FrameAnomalyReason::OddWidthTrimmed: return "odd_width_trimmed";
    }
    return "unknown";
}

/** @brief Fixed numeric evidence for one fitted anomaly; no strings and no pixel data. */
struct FrameAnomalyEvidence
{
    FrameAnomalyReason reason = FrameAnomalyReason::ShortTransfer;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint64_t sourceStride = 0;
    std::uint64_t plannedBytes = 0;
    std::uint64_t readableBytes = 0;
    std::int64_t sourceFormat = 0;
};

/** @brief Per-frame anomaly record with fixed capacity; overflow is counted per reason. */
struct FrameAnomalies
{
    static constexpr std::size_t capacity = 8;

    std::array<FrameAnomalyEvidence, capacity> entries{};
    std::size_t count = 0;
    std::array<std::uint32_t, kFrameAnomalyReasonCount> overflowByReason{};
    std::size_t overflow = 0;

    /** @brief Records one anomaly, or counts it as overflow when the record is full. */
    void add(const FrameAnomalyEvidence& evidence) noexcept
    {
        if (count < entries.size())
        {
            entries[count++] = evidence;
            return;
        }
        ++overflow;
        ++overflowByReason[static_cast<std::size_t>(evidence.reason)];
    }

    /** @brief Number of anomalies of @p reason, including overflowed ones. */
    [[nodiscard]] std::size_t countOf(const FrameAnomalyReason reason) const noexcept
    {
        std::size_t total = overflowByReason[static_cast<std::size_t>(reason)];
        for (std::size_t index = 0; index < count; ++index)
        {
            if (entries[index].reason == reason) ++total;
        }
        return total;
    }

    /** @brief Number of anomalies recorded or overflowed. */
    [[nodiscard]] std::size_t total() const noexcept { return count + overflow; }
};

/** @brief Per-reason running totals for one DMA; plain values so they can be copied out. */
using FrameAnomalyTotals = std::array<std::uint64_t, kFrameAnomalyReasonCount>;

}
