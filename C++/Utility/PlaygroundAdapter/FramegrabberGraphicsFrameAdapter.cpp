#include "FramegrabberGraphicsFrameAdapter.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>
#include <utility>

namespace
{
using Role = GraphicsChannelRole;

/** The samples of a DMA format in the order in which they lie in the buffer. */
struct NominalFormat
{
    /** One letter for each sample of a group of pixels: M mono, F color filter, R, G, B, A, X without a meaning, Y, U and V. */
    const char* samples = nullptr;
    int bits = 0;
    /** Pixels of a group. */
    int pixels = 1;
    /** Colors of a two by two color filter, row by row. */
    const char* mosaic = nullptr;

    [[nodiscard]] int samplesPerGroup() const noexcept { return static_cast<int>(std::strlen(samples)); }
};

/** The arrangement that the applet tables give a format. It is not the claim of a standard format; see the README. */
[[nodiscard]] std::optional<NominalFormat> nominalFormat(const Framegrabber::PixelFormat format) noexcept
{
    using Format = Framegrabber::PixelFormat;
    switch (format)
    {
    case Format::Binary: return NominalFormat{"M", 1};
    case Format::Mono8: return NominalFormat{"M", 8};
    case Format::Mono10: return NominalFormat{"M", 10};
    case Format::Mono12: return NominalFormat{"M", 12};
    case Format::Mono14: return NominalFormat{"M", 14};
    case Format::Mono16: return NominalFormat{"M", 16};
    case Format::Mono32: return NominalFormat{"M", 32};
    case Format::RGB24: return NominalFormat{"RGB", 8};
    case Format::RGB10: return NominalFormat{"RGB", 10};
    case Format::RGB12: return NominalFormat{"RGB", 12};
    case Format::RGB14: return NominalFormat{"RGB", 14};
    case Format::RGB48: return NominalFormat{"RGB", 16};
    case Format::BGR24: return NominalFormat{"BGR", 8};
    case Format::BGR10: return NominalFormat{"BGR", 10};
    case Format::BGR12: return NominalFormat{"BGR", 12};
    case Format::BGR14: return NominalFormat{"BGR", 14};
    case Format::BGR48: return NominalFormat{"BGR", 16};
    case Format::RGBA32: return NominalFormat{"RGBA", 8};
    case Format::RGBA10: return NominalFormat{"RGBA", 10};
    case Format::RGBA12: return NominalFormat{"RGBA", 12};
    case Format::RGBA14: return NominalFormat{"RGBA", 14};
    case Format::RGBA64: return NominalFormat{"RGBA", 16};
    case Format::BGRA32: return NominalFormat{"BGRA", 8};
    case Format::BGRA10: return NominalFormat{"BGRA", 10};
    case Format::BGRA12: return NominalFormat{"BGRA", 12};
    case Format::BGRA14: return NominalFormat{"BGRA", 14};
    case Format::BGRA64: return NominalFormat{"BGRA", 16};
    case Format::RGBX32: return NominalFormat{"RGBX", 8};
    case Format::RGBX10: return NominalFormat{"RGBX", 10};
    case Format::RGBX12: return NominalFormat{"RGBX", 12};
    case Format::RGBX14: return NominalFormat{"RGBX", 14};
    case Format::RGBX64: return NominalFormat{"RGBX", 16};
    case Format::YCbCr422_8: return NominalFormat{"YUYV", 8, 2};
    case Format::YCbCr422_8_CbYCrY: return NominalFormat{"UYVY", 8, 2};
#define BAYER(pattern, colors) \
    case Format::Bayer##pattern##8: return NominalFormat{"F", 8, 1, colors}; \
    case Format::Bayer##pattern##10: return NominalFormat{"F", 10, 1, colors}; \
    case Format::Bayer##pattern##12: return NominalFormat{"F", 12, 1, colors}; \
    case Format::Bayer##pattern##14: return NominalFormat{"F", 14, 1, colors}; \
    case Format::Bayer##pattern##16: return NominalFormat{"F", 16, 1, colors};
    BAYER(GR, "GRBG")
    BAYER(RG, "RGGB")
    BAYER(GB, "GBRG")
    BAYER(BG, "BGGR")
#undef BAYER
#define BICOLOR(order) \
    case Format::BiColor##order##8: return NominalFormat{#order, 8, 2}; \
    case Format::BiColor##order##10: return NominalFormat{#order, 10, 2}; \
    case Format::BiColor##order##12: return NominalFormat{#order, 12, 2};
    BICOLOR(RGBG)
    BICOLOR(GRGB)
    BICOLOR(BGRG)
    BICOLOR(GBGR)
#undef BICOLOR
    case Format::Unknown:
    case Format::Raw:
    case Format::Jpeg: break;
    }
    return std::nullopt;
}

[[nodiscard]] Role roleOf(const char sample) noexcept
{
    switch (sample)
    {
    case 'M': return Role::Mono;
    case 'F': return Role::Mosaic;
    case 'R': return Role::Red;
    case 'G': return Role::Green;
    case 'B': return Role::Blue;
    case 'A': return Role::Alpha;
    case 'Y': return Role::Luma;
    case 'U': return Role::ChromaBlue;
    case 'V': return Role::ChromaRed;
    default: return Role::Unknown;
    }
}

/** Whether the SDK names the samples of this format, but not the order in which they lie in a pixel. */
[[nodiscard]] bool isChannelOrderAssumed(const int fgFormat) noexcept
{
    return fgFormat == FG_COL32 || fgFormat == FG_YUV422_8 || fgFormat == FG_YCBCR422_8;
}

/**
 * Bits from one sample to the next, or 0 if they are not known. Samples follow each other without gaps, or each lies in
 * the low bits of a 16-bit word. For 10, 12 and 14 bits only the depth that the SDK reports tells the two apart.
 */
[[nodiscard]] int sampleStep(const NominalFormat& format, const std::optional<int> reportedPixelBits) noexcept
{
    const bool eitherWay = format.bits > 8 && format.bits < 16;
    if (!reportedPixelBits) return eitherWay ? 0 : format.bits;
    const int pixelBits = *reportedPixelBits;
    const int perPixel = format.samplesPerGroup() / format.pixels;
    if (pixelBits == perPixel * format.bits) return format.bits;
    if (eitherWay && pixelBits == perPixel * 16) return 16;
    // The applet states the significant bits of a 16-bit gray value.
    if (format.bits == 16 && perPixel == 1 && format.pixels == 1 && !format.mosaic && pixelBits > 8 && pixelBits < 16)
        return 16;
    return 0;
}

/** Channels of the samples of @p format, each @p step bits after the previous one. */
void declareChannels(GraphicsSampleComponentLayout& layout, const NominalFormat& format, const int step, const int stride)
{
    const int count = format.samplesPerGroup();
    for (int first = 0; first < count; ++first)
    {
        const char sample = format.samples[first];
        if (std::strchr(format.samples, sample) != format.samples + first) continue;
        // Every sample that occurs again does so at equal distances.
        const auto occurrences = static_cast<int>(std::count(format.samples, format.samples + count, sample));
        GraphicsChannel channel;
        channel.role = roleOf(sample);
        channel.type = GraphicsSampleType::Unsigned;
        channel.bits = static_cast<std::uint8_t>(format.bits);
        channel.columnsPerSample = static_cast<std::uint32_t>(format.pixels / occurrences);
        GraphicsSamplePosition position;
        position.firstBit = static_cast<std::uint64_t>(first) * static_cast<std::uint64_t>(step);
        position.groupStepBits = static_cast<std::uint64_t>(count / occurrences) * static_cast<std::uint64_t>(step);
        position.rowStepBits = static_cast<std::int64_t>(stride) * 8;
        position.wordBits = static_cast<std::uint8_t>(step == 16 || step == 32 ? step : 8);
        // The applets write words with the low byte first, like the standard layouts above.
        if (position.wordBits != 8U) position.byteOrder = GraphicsSampleByteOrder::LittleEndian;
        channel.position = position;
        layout.channels.push_back(std::move(channel));
    }
    if (!format.mosaic) return;
    GraphicsMosaicPattern mosaic{2U, 2U, {}};
    for (const char* color = format.mosaic; *color != '\0'; ++color) mosaic.colors.push_back(roleOf(*color));
    layout.mosaic = std::move(mosaic);
}

/** Basler FG_FORMAT is a vendor code, not a PFNC identifier. Only equate storage that is documented
 * by the SDK and the output-format chapter of the supported applets. In particular, the actual
 * output depth distinguishes packed RGB10/12 from RGB10/12 in 16-bit component containers.
 * https://docs.baslerweb.com/frame-grabbers/sdk/fg__define_8h
 * imaFlex CXP-12 Penta Acq_PentaCXP12Line, sections 1.6 and 17.1.
 */
struct StandardPhysicalLayout
{
    std::uint32_t code;
    int bits;
    GraphicsSampleByteOrder byteOrder;
    GraphicsSampleBitOrder bitOrder = GraphicsSampleBitOrder::NotApplicable;
};

[[nodiscard]] std::optional<StandardPhysicalLayout> standardPhysicalLayout(
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor) noexcept
{
    constexpr auto bytes = GraphicsSampleByteOrder::NotApplicable;
    constexpr auto words = GraphicsSampleByteOrder::LittleEndian;
    constexpr auto lsb = GraphicsSampleBitOrder::LeastSignificantFirst;
    if (!descriptor.reportedPixelBits) return std::nullopt;
    const int actualBits = *descriptor.reportedPixelBits;
    std::optional<StandardPhysicalLayout> layout;
    switch (descriptor.fgFormat)
    {
    case FG_GRAY: layout = StandardPhysicalLayout{0x01080001U, 8, bytes}; break;
    case FG_GRAY10: layout = StandardPhysicalLayout{0x010A0046U, 10, bytes, lsb}; break;
    case FG_GRAY12: layout = StandardPhysicalLayout{0x010C0047U, 12, bytes, lsb}; break;
    case FG_GRAY14: layout = StandardPhysicalLayout{0x010E0104U, 14, bytes, lsb}; break;
    case FG_GRAY16: layout = StandardPhysicalLayout{0x01100007U, 16, words}; break;
    case FG_RGB8: layout = StandardPhysicalLayout{0x02180014U, 24, bytes}; break;
    case FG_COL24: layout = StandardPhysicalLayout{0x02180015U, 24, bytes}; break;
    case FG_RGB16: layout = StandardPhysicalLayout{0x02300033U, 48, words}; break;
    case FG_COL48: layout = StandardPhysicalLayout{0x0230004BU, 48, words}; break;
    case FG_RGBA8: layout = StandardPhysicalLayout{0x02200016U, 32, bytes}; break;
    case FG_BGRA8: layout = StandardPhysicalLayout{0x02200017U, 32, bytes}; break;
    case FG_COL30: layout = StandardPhysicalLayout{0x021E0048U, 30, bytes, lsb}; break;
    case FG_COL36: layout = StandardPhysicalLayout{0x02240049U, 36, bytes, lsb}; break;
    case FG_RGB10:
        layout = actualBits == 48 ? StandardPhysicalLayout{0x02300018U, 48, words}
                                               : StandardPhysicalLayout{0x021E005CU, 30, bytes, lsb};
        break;
    case FG_RGB12:
        layout = actualBits == 48 ? StandardPhysicalLayout{0x0230001AU, 48, words}
                                               : StandardPhysicalLayout{0x0224005DU, 36, bytes, lsb};
        break;
    case FG_RGB14: // No established contiguous RGB14p identity in the current standard registry.
        if (actualBits == 48) layout = StandardPhysicalLayout{0x0230005EU, 48, words};
        break;
#define BAYER(pattern, code8, code10, code12, code14, code16) \
    case FG_BAYER##pattern##8: layout = StandardPhysicalLayout{code8, 8, bytes}; break; \
    case FG_BAYER##pattern##10: layout = StandardPhysicalLayout{code10, 10, bytes, lsb}; break; \
    case FG_BAYER##pattern##12: layout = StandardPhysicalLayout{code12, 12, bytes, lsb}; break; \
    case FG_BAYER##pattern##14: layout = StandardPhysicalLayout{code14, 14, bytes, lsb}; break; \
    case FG_BAYER##pattern##16: layout = StandardPhysicalLayout{code16, 16, words}; break;
    BAYER(GR, 0x01080008U, 0x010A0056U, 0x010C0057U, 0x010E0105U, 0x0110002EU)
    BAYER(RG, 0x01080009U, 0x010A0058U, 0x010C0059U, 0x010E0106U, 0x0110002FU)
    BAYER(GB, 0x0108000AU, 0x010A0054U, 0x010C0055U, 0x010E0107U, 0x01100030U)
    BAYER(BG, 0x0108000BU, 0x010A0052U, 0x010C0053U, 0x010E0108U, 0x01100031U)
#undef BAYER
    case FG_BICOLOR_RGBG8: layout = StandardPhysicalLayout{0x021000A5U, 16, bytes}; break;
    case FG_BICOLOR_RGBG10: layout = StandardPhysicalLayout{0x021400A8U, 20, bytes, lsb}; break;
    case FG_BICOLOR_RGBG12: layout = StandardPhysicalLayout{0x021800ACU, 24, bytes, lsb}; break;
    case FG_BICOLOR_BGRG8: layout = StandardPhysicalLayout{0x021000A6U, 16, bytes}; break;
    case FG_BICOLOR_BGRG10: layout = StandardPhysicalLayout{0x021400AAU, 20, bytes, lsb}; break;
    case FG_BICOLOR_BGRG12: layout = StandardPhysicalLayout{0x021800AEU, 24, bytes, lsb}; break;
    default: break;
    }
    if (!layout || layout->bits != actualBits
        || !GraphicsFormatRegistry::find(GraphicsFormatAuthority::Pfnc, layout->code)) return std::nullopt;
    return layout;
}

void noteAnomaly(
    FramegrabberDetail::FrameAnomalies* const anomalies,
    const FramegrabberDetail::FrameAnomalyReason reason,
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor) noexcept
{
    if (!anomalies) return;
    FramegrabberDetail::FrameAnomalyEvidence evidence;
    evidence.reason = reason;
    evidence.width = descriptor.width > 0 ? static_cast<std::uint32_t>(descriptor.width) : 0U;
    evidence.height = descriptor.height > 0 ? static_cast<std::uint32_t>(descriptor.height) : 0U;
    evidence.sourceStride = descriptor.stride > 0 ? static_cast<std::uint64_t>(descriptor.stride) : 0U;
    evidence.plannedBytes = evidence.sourceStride * evidence.height;
    evidence.readableBytes = descriptor.readableBytes;
    evidence.sourceFormat = descriptor.fgFormat;
    anomalies->add(evidence);
}

/** What the DMA wrote. Without a known arrangement of the samples the part stays opaque. */
[[nodiscard]] GraphicsSampleComponentLayout sourceLayout(
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor, FramegrabberDetail::FrameAnomalies* const anomalies)
{
    using Reason = FramegrabberDetail::FrameAnomalyReason;
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Vendor,
        static_cast<std::uint32_t>(descriptor.fgFormat), std::nullopt, "Basler Framegrabber FG_FORMAT"};
    layout.parts.resize(1U);
    auto& part = layout.parts.front();
    if (descriptor.reportedWidth > 0) part.source.reportedWidth = static_cast<std::uint64_t>(descriptor.reportedWidth);
    if (descriptor.reportedHeight > 0) part.source.reportedHeight = static_cast<std::uint64_t>(descriptor.reportedHeight);
    if (descriptor.pixelFormat == Framegrabber::PixelFormat::Jpeg)
    {
        part.kind = GraphicsSampleStorageKind::Encoded;
        part.encoding = layout.format;
    }
    auto format = nominalFormat(descriptor.pixelFormat);
    const bool unusedFourthSample = descriptor.documentedZeroFourthSample
        && ((descriptor.fgFormat == FG_RGBA8 && descriptor.pixelFormat == Framegrabber::PixelFormat::RGBA32)
            || (descriptor.fgFormat == FG_BGRA8 && descriptor.pixelFormat == Framegrabber::PixelFormat::BGRA32));
    if (unusedFourthSample)
        format = NominalFormat{descriptor.fgFormat == FG_RGBA8 ? "RGBX" : "BGRX", 8};
    const int step = format ? sampleStep(*format, descriptor.reportedPixelBits) : 0;
    if (step == 0)
    {
        noteAnomaly(anomalies, Reason::UnknownFormatRaw, descriptor);
        return layout;
    }
    if (descriptor.width <= 0 || descriptor.height <= 0 || descriptor.stride <= 0)
    {
        noteAnomaly(anomalies, Reason::InvalidGeometryRaw, descriptor);
        return layout;
    }

    // Only whole pixels, and for two-pixel groups whole groups, are part of the image.
    const auto groupBits = static_cast<std::int64_t>(format->samplesPerGroup()) * step;
    const auto rowGroups = static_cast<std::int64_t>(descriptor.stride) * 8 / groupBits;
    const std::int64_t groups = descriptor.width / format->pixels;
    if (descriptor.width % format->pixels != 0) noteAnomaly(anomalies, Reason::OddWidthTrimmed, descriptor);
    if (rowGroups < groups) noteAnomaly(anomalies, Reason::ShortRows, descriptor);
    const std::int64_t width = (std::min)(groups, rowGroups) * format->pixels;
    if (width == 0)
    {
        noteAnomaly(anomalies, Reason::InvalidGeometryRaw, descriptor);
        return layout;
    }

    part.kind = GraphicsSampleStorageKind::Raster;
    layout.extent = GraphicsSampleExtent{static_cast<std::uint64_t>(width), static_cast<std::uint64_t>(descriptor.height)};
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,
                                       static_cast<std::uint64_t>(descriptor.stride) * 8U};
    if (const auto known = unusedFourthSample ? std::nullopt : standardPhysicalLayout(descriptor))
    {
        layout.standardLayoutFormat = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, known->code, std::nullopt, {}};
        part.byteOrder = known->byteOrder;
        part.bitOrder = known->bitOrder;
    }
    else declareChannels(layout, *format, step, descriptor.stride);
    return layout;
}

GraphicsCaptureInfo captureMetadata(const FramegrabberDetail::CaptureFrameDescriptor& descriptor)
{
    GraphicsCaptureInfo capture;
    if (descriptor.captureFacts.timestampTicks)
    {
        capture.time.ticks = *descriptor.captureFacts.timestampTicks;
        capture.time.clock = GraphicsClock::Device;
    }
    if (descriptor.captureFacts.timestampFrequency)
        capture.time.ticksPerSecond = *descriptor.captureFacts.timestampFrequency;
    capture.camera.vendor = descriptor.camera.vendor;
    capture.camera.model = descriptor.camera.model;
    capture.camera.serialNumber = descriptor.camera.serialNumber;
    if (descriptor.camera.exposureTimeUs)
        capture.attributes.setReal(GraphicsAttributeName::ExposureTime, *descriptor.camera.exposureTimeUs, "us");
    return capture;
}

void fillFrameMetadata(GraphicsFrameBuilder& builder, const FramegrabberDetail::CaptureFrameDescriptor& descriptor)
{
    GraphicsFrameMetadata& metadata = builder.metadata();
    if (descriptor.captureFacts.frameId)
    {
        metadata.frameId = std::to_string(*descriptor.captureFacts.frameId);
        metadata.frameIndex = *descriptor.captureFacts.frameId;
    }
    if (descriptor.captureFacts.imageTag)
        metadata.attributes.setInteger("framegrabber.imageTag", static_cast<std::int64_t>(*descriptor.captureFacts.imageTag));
    metadata.attributes.setInteger("framegrabber.captureSequence", static_cast<std::int64_t>(descriptor.frameSeq));
}

/**
 * Says that bytes of the image are missing, with the attributes that the Plugin SDK defines for all plugins.
 *
 * An image that ends at the trigger can have fewer rows than configured. Only a row that is cut off shows that bytes of
 * it are missing, and how many were expected is not known.
 */
void markIncomplete(GraphicsCaptureInfo& capture, const FramegrabberDetail::CaptureFrameDescriptor& descriptor)
{
    const auto received = static_cast<std::uint64_t>(descriptor.readableBytes);
    const auto stride = static_cast<std::uint64_t>(descriptor.stride);
    const std::uint64_t expected = stride * static_cast<std::uint64_t>(descriptor.height);
    if (descriptor.heightIsMaximum ? received % stride == 0U : received >= expected) return;
    capture.attributes.setBoolean("incomplete", true);
    capture.attributes.setInteger("receivedBytes", static_cast<std::int64_t>(received), "B");
    if (!descriptor.heightIsMaximum)
        capture.attributes.setInteger("expectedBytes", static_cast<std::int64_t>(expected), "B");
}

using Outcome = FramegrabberGraphicsFrameAdapter::FrameBuildOutcome;

/** Adds the received bytes and, if their arrangement is known, the image of them. */
void addFrame(GraphicsFrameBuilder& builder, const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
              const std::uint8_t* const bytes, FramegrabberDetail::FrameAnomalies* const anomalies)
{
    const auto layout = sourceLayout(descriptor, anomalies);
    auto capture = captureMetadata(descriptor);
    // The configured size says nothing about compressed data or a format with an unknown arrangement.
    if (layout.extent) markIncomplete(capture, descriptor);
    const auto source = builder.addSourceComponent("dma-source", layout,
        {{bytes, descriptor.readableBytes}}, "DMA original");
    source.capture() = capture;
    if (descriptor.reportedPixelBits)
        source.capture().attributes.setInteger("framegrabber.reportedBitsPerPixel", *descriptor.reportedPixelBits);
    if (descriptor.reportedTransferBytes
        && *descriptor.reportedTransferBytes <= static_cast<std::size_t>((std::numeric_limits<std::int64_t>::max)()))
        source.capture().attributes.setInteger("framegrabber.reportedTransferBytes",
            static_cast<std::int64_t>(*descriptor.reportedTransferBytes));
    if (layout.extent)
    {
        const auto image = builder.addImage("image", source, "Image");
        if (descriptor.pixelFormat == Framegrabber::PixelFormat::Mono16 && descriptor.reportedPixelBits.value_or(16) < 16)
            image->significantBits = static_cast<std::uint8_t>(*descriptor.reportedPixelBits);
        // An unused fourth sample stays readable in the source, but is not an opacity channel.
        if (!layout.channels.empty() && layout.channels.back().role == Role::Unknown)
            image->channels[layout.channels.size() - 1U] = {};
        image.capture() = capture;
        if (isChannelOrderAssumed(descriptor.fgFormat))
        {
            source.capture().attributes.setBoolean("channelOrderAssumed", true);
            image.capture().attributes.setBoolean("channelOrderAssumed", true);
        }
    }
    fillFrameMetadata(builder, descriptor);
}

[[nodiscard]] Outcome unusable(std::string* const failureReason)
{
    if (failureReason) *failureReason = "The DMA frame has no readable source bytes.";
    return Outcome::Unusable;
}
} // namespace

namespace FramegrabberGraphicsFrameAdapter
{
FrameBuildOutcome buildFrame(
    GraphicsFrameBuilder& builder,
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    FramegrabberDetail::CaptureCopyGate& copyGate,
    std::string* const failureReason)
{
    if (descriptor.readableBytes == 0U) return unusable(failureReason);
    auto* const bytes = builder.reserve(descriptor.readableBytes);
    if (!bytes) return FrameBuildOutcome::StorageRefused;
    if (!copyGate.copyAndVerify(bytes, descriptor.readableBytes)) return FrameBuildOutcome::CopyDropped;
    addFrame(builder, descriptor, bytes, &copyGate.anomalies);
    return FrameBuildOutcome::Built;
}

FrameBuildOutcome buildFixedFrame(
    GraphicsFrameBuilder& builder,
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    const void* const bufferData,
    const std::size_t bufferBytes,
    const std::size_t readableBytes,
    FramegrabberDetail::FrameAnomalies* const anomalies,
    std::string* const failureReason)
{
    FramegrabberDetail::CaptureFrameDescriptor effective = descriptor;
    effective.readableBytes = (std::min)(readableBytes, bufferBytes);
    if (!bufferData || effective.readableBytes == 0U) return unusable(failureReason);
    addFrame(builder, effective, static_cast<const std::uint8_t*>(bufferData), anomalies);
    return FrameBuildOutcome::Built;
}
} // namespace FramegrabberGraphicsFrameAdapter
