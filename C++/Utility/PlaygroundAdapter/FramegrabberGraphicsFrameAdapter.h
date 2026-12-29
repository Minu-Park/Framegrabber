#pragma once

/** @file FramegrabberGraphicsFrameAdapter.h @brief Describes DMA buffers as GraphicsFrames. */

#include "Framegrabber.h"
#include "FramegrabberCaptureTransaction.h"

#include <GraphicsEngine/GraphicsFrame.h>

#include <cstddef>
#include <string>

/**
 * A frame holds the bytes that the DMA wrote, exactly as they are, with the reported FG_FORMAT. If the arrangement of
 * the samples is known, an image refers to them: nothing is unpacked, padded or copied, and samples that were not
 * transferred are invalid. Other formats have no image.
 */
namespace FramegrabberGraphicsFrameAdapter
{
enum class FrameBuildOutcome
{
    Built,
    /** No readable DMA bytes; nothing was copied. */
    Unusable,
    /** The builder could not obtain frame memory; publish() reports the refusal. */
    StorageRefused,
    /** The DMA copy was dropped (for example the buffer was overwritten during the copy). */
    CopyDropped
};

/**
 * @brief Copies the readable DMA bytes once through the synchronous overwrite-check gate and describes them.
 *
 * On CopyDropped do not publish the builder.
 */
[[nodiscard]] FrameBuildOutcome buildFrame(
    GraphicsFrameBuilder& builder,
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    FramegrabberDetail::CaptureCopyGate& copyGate,
    std::string* failureReason = nullptr);

/** @brief Describes the bytes that the DMA wrote into a fixed buffer, where they stay. */
[[nodiscard]] FrameBuildOutcome buildFixedFrame(
    GraphicsFrameBuilder& builder,
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    const void* bufferData,
    std::size_t bufferBytes,
    std::size_t readableBytes,
    FramegrabberDetail::FrameAnomalies* anomalies = nullptr,
    std::string* failureReason = nullptr);
} // namespace FramegrabberGraphicsFrameAdapter
