#include "FramegrabberGraphicsFrameAdapter.h"
#include "FramegrabberAppletOutput.h"
#include "FramegrabberImageLayout.h"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{

class TestCopyGate final : public FramegrabberDetail::CaptureCopyGate
{
public:
    explicit TestCopyGate(std::vector<std::uint8_t> source, const bool rejectOverwrite = false)
        : _source(std::move(source))
        , _rejectOverwrite(rejectOverwrite)
    {
    }

    bool copyAndVerify(std::uint8_t* destination, const std::size_t bytes) noexcept override
    {
        ++copyAttempts;
        lastDestination = destination;
        if (!destination || bytes == 0U || bytes > _source.size()) return false;
        std::copy_n(_source.data(), bytes, destination);
        return !_rejectOverwrite;
    }

    int copyAttempts = 0;
    const std::uint8_t* lastDestination = nullptr;

private:
    std::vector<std::uint8_t> _source;
    bool _rejectOverwrite = false;
};

using BuildOutcome = FramegrabberGraphicsFrameAdapter::FrameBuildOutcome;
using Anomaly = FramegrabberDetail::FrameAnomalyReason;

struct Built
{
    BuildOutcome outcome = BuildOutcome::CopyDropped;
    std::optional<GraphicsFrame> frame;
    std::string failure;
    int copyAttempts = 0;
    const std::uint8_t* originalDestination = nullptr;
    FramegrabberDetail::FrameAnomalies anomalies;
};

using Values = std::vector<std::optional<double>>;

/** The image must refer to the received bytes and hold these numbers, pixel by pixel, for each channel. */
void expectImage(const GraphicsFrame& frame, const int width, const int height, const std::vector<Values>& channels)
{
    assert(frame.images().size() == 1U && frame.sourceComponents().size() == 1U);
    const GraphicsImage& image = frame.firstImage()->payload;
    assert(image.width == width && image.height == height);
    for (std::size_t channel = 0U; channel < channels.size(); ++channel)
    {
        const auto samples = image.channels[channel];
        assert(samples.componentId == "dma-source");
        const auto reader = frame.read(samples);
        assert(reader.problem() == nullptr);
        assert(channels[channel].size() == static_cast<std::size_t>(reader.width()) * static_cast<std::size_t>(reader.height()));
        for (int row = 0; row < reader.height(); ++row)
            for (int column = 0; column < reader.width(); ++column)
                assert(reader.value(column, row)
                    == channels[channel][static_cast<std::size_t>(row * reader.width() + column)]);
    }
    assert(channels.size() == image.channels.size() || !image.channels[channels.size()]);
}

Built build(const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
            std::vector<std::uint8_t> source,
            const bool rejectOverwrite = false)
{
    Built result;
    GraphicsFrameBuilder builder;
    TestCopyGate gate(std::move(source), rejectOverwrite);
    result.outcome = FramegrabberGraphicsFrameAdapter::buildFrame(builder, descriptor, gate, &result.failure);
    result.copyAttempts = gate.copyAttempts;
    result.originalDestination = gate.lastDestination;
    result.anomalies = gate.anomalies;
    if (result.outcome == BuildOutcome::Built)
    {
        auto published = builder.publish();
        assert(published.hasValue());
        result.frame = std::move(published).value();
    }
    return result;
}

FramegrabberDetail::CaptureFrameDescriptor mono8Descriptor(const std::size_t size, const int width,
                                                           const int height, const int stride)
{
    FramegrabberDetail::CaptureFrameDescriptor descriptor;
    descriptor.size = size;
    descriptor.readableBytes = size;
    descriptor.reportedWidth = width;
    descriptor.reportedHeight = height;
    descriptor.width = width;
    descriptor.height = height;
    descriptor.stride = stride;
    descriptor.bitsPerPixel = 8;
    descriptor.reportedPixelBits = 8;
    descriptor.fgFormat = FG_GRAY;
    descriptor.pixelFormat = Framegrabber::PixelFormat::Mono8;
    descriptor.frameSeq = 9U;
    return descriptor;
}

class FixedTestSource final : public GraphicsFrameContextSource
{
public:
    explicit FixedTestSource(std::size_t cap) : m_storage(cap, 0xEEU), m_alloc(std::make_shared<Alloc>(m_storage.data(), cap)) {}
    std::uint8_t* data() noexcept { return m_storage.data(); }
    std::size_t size() const noexcept { return m_storage.size(); }
private:
    class Ref final : public graphics_frame_detail::GraphicsAllocation
    {
    public:
        Ref(std::byte* p, std::size_t n) noexcept
            : GraphicsAllocation(p, n, graphics_frame_detail::GraphicsAllocationOrigin::Managed, 0U,
                                 graphics_frame_detail::GraphicsAllocationState::Writable) {}
        void destroy() noexcept override { delete this; }
    };
    class Alloc final : public graphics_frame_detail::GraphicsFrameAllocator
    {
    public:
        Alloc(std::uint8_t* p, std::size_t n) noexcept : m_p(p), m_n(n) {}
        GraphicsResult<graphics_frame_detail::GraphicsAllocationSlice> allocate(std::size_t b, std::size_t) noexcept override
        {
            if (b > m_n) return GraphicsFrameError::Capacity;
            return graphics_frame_detail::GraphicsAllocationSlice{
                graphics_frame_detail::GraphicsAllocationRef::adoptNew(new Ref(reinterpret_cast<std::byte*>(m_p), m_n)), 0U, b};
        }
        std::uint8_t* m_p;
        std::size_t m_n;
    };
    GraphicsResult<graphics_frame_detail::GraphicsFrameContext> beginFrame(std::size_t b) noexcept override
    {
        return b <= m_storage.size()
            ? GraphicsResult<graphics_frame_detail::GraphicsFrameContext>(graphics_frame_detail::GraphicsFrameContext(m_alloc, m_pool))
            : GraphicsResult<graphics_frame_detail::GraphicsFrameContext>(GraphicsFrameError::Capacity);
    }
    std::shared_ptr<graphics_frame_detail::GraphicsFrameContentPool> contentPool() const noexcept override { return m_pool; }
    std::size_t fixedBufferBytes() const noexcept override { return m_storage.size(); }
    std::vector<std::uint8_t> m_storage;
    std::shared_ptr<Alloc> m_alloc;
    std::shared_ptr<graphics_frame_detail::GraphicsFrameContentPool> m_pool = graphics_frame_detail::GraphicsFrameContentPool::create(4U);
};

/** Expects the common marks of an incomplete frame, or none of them, on the original and on its image. */
void expectIncomplete(const GraphicsFrame& frame, const std::optional<std::int64_t> received,
                      const std::optional<std::int64_t> expected = std::nullopt)
{
    const auto check = [&](const GraphicsCaptureInfo& capture) {
        const auto* const mark = capture.attributes.find("incomplete");
        assert((mark != nullptr) == received.has_value());
        assert(!mark || (mark->type == GraphicsAttributeType::Boolean && mark->integer == 1));
        const auto count = [&](const char* const name, const std::optional<std::int64_t> value) {
            const auto* const found = capture.attributes.find(name);
            assert((found != nullptr) == value.has_value());
            assert(!found || (found->integer == *value && found->unit == "B"));
        };
        count("receivedBytes", received);
        count("expectedBytes", expected);
    };
    check(frame.firstSourceComponent()->descriptor.capture);
    for (const auto& image : frame.images()) check(image.descriptor.capture);
}

/** Complete and incomplete DMA transfers retain the independently reported grid. */
void normalGatedLineSources()
{
    using FramegrabberGraphicsFrameAdapter::buildFixedFrame;
    struct Scenario
    {
        bool gated;
        int width;
        std::size_t received;
        int expectedHeight;
        bool incomplete;
    };
    const std::vector<std::uint8_t> inputBytes{1U, 0U, 3U, 4U, 11U, 12U, 13U, 14U,
                                               21U, 22U, 23U, 24U, 31U, 32U, 33U, 34U};
    for (const auto scenario : {Scenario{false, 4, 16U, 4, false}, // full fixed area
                                Scenario{false, 4, 8U, 4, true},   // divisible short transfer
                                Scenario{false, 4, 10U, 4, true},  // partial row
                                Scenario{true, 4, 8U, 2, false},   // complete gated rows
                                Scenario{true, 4, 10U, 4, true},   // incomplete gated row
                                Scenario{true, 6, 8U, 4, true},    // gated short divisible by height, not stride
                                Scenario{false, 2, 8U, 4, false}}) // confirmed smaller ROI at capture start
    {
        const auto samples = std::vector<std::uint8_t>(inputBytes.begin(), inputBytes.begin() + scenario.received);
        FramegrabberDetail::PayloadInput input;
        input.transferKnown = true;
        input.transferLength = samples.size();
        input.height = 4;
        input.pixelBits = 8;
        input.configuredWidth = scenario.width;
        input.frameBytes = static_cast<std::size_t>(input.configuredWidth * input.height);
        input.sourceFormat = FG_GRAY;
        input.gatedLineRows = scenario.gated;
        FramegrabberDetail::FrameAnomalies layoutAnomalies;
        const auto layout = FramegrabberDetail::resolvePayloadLayout(input, layoutAnomalies);
        const int expectedWidth = scenario.width;
        const int expectedHeight = scenario.expectedHeight;
        const auto planned = static_cast<std::size_t>(expectedWidth * expectedHeight);
        assert(layout.hasData && layout.width == expectedWidth && layout.height == expectedHeight
            && layout.stride == static_cast<std::size_t>(expectedWidth)
            && layout.bytes == planned && layout.readable == samples.size());
        assert(layoutAnomalies.countOf(Anomaly::ShortTransfer) == (scenario.incomplete ? 1U : 0U));
        assert(layoutAnomalies.countOf(Anomaly::GeometryNarrowed) == 0U);

        auto descriptor = mono8Descriptor(layout.bytes, layout.width, layout.height,
                                         static_cast<int>(layout.stride));
        descriptor.readableBytes = layout.readable;
        descriptor.reportedTransferBytes = input.transferLength;
        descriptor.reportedWidth = input.configuredWidth;
        descriptor.reportedHeight = input.height;
        descriptor.heightIsMaximum = scenario.gated;
        const auto check = [&](const GraphicsFrame& frame, const std::uint8_t* originalAddress) {
            assert(frame.sourceComponents().size() == 1U);
            const auto& original = frame.firstSourceComponent()->payload;
            const auto& part = original.layout.parts[0];
            assert(original.layout.extent && original.layout.extent->width == static_cast<std::uint64_t>(expectedWidth)
                && original.layout.extent->height == static_cast<std::uint64_t>(expectedHeight));
            assert(part.extent && part.extent->width == static_cast<std::uint64_t>(expectedWidth)
                && part.extent->height == static_cast<std::uint64_t>(expectedHeight));
            assert(part.source.reportedWidth == static_cast<std::uint64_t>(scenario.width)
                && part.source.reportedHeight == 4U);
            assert(part.rowStartBit(1U) == static_cast<std::uint64_t>(expectedWidth) * 8U);
            assert(original.partBytes[0].data() == originalAddress
                && original.partBytes[0].size() == samples.size()
                && std::equal(samples.begin(), samples.end(), original.partBytes[0].begin()));
            Values values;
            for (const auto sample : samples) values.push_back(double(sample));
            values.resize(planned); // missing samples are null, while the reported zero remains valid
            expectImage(frame, expectedWidth, expectedHeight, {values});
            assert(frame.firstImage()->descriptor.derivedFromSources.empty());
            if (!scenario.incomplete) expectIncomplete(frame, std::nullopt);
            else if (scenario.gated) expectIncomplete(frame, static_cast<std::int64_t>(samples.size()));
            else expectIncomplete(frame, static_cast<std::int64_t>(samples.size()), static_cast<std::int64_t>(planned));
        };
        const auto copied = build(descriptor, samples);
        assert(copied.outcome == BuildOutcome::Built && copied.frame && copied.copyAttempts == 1);
        check(*copied.frame, copied.originalDestination);

        // Fixed DMA backing is still allocated for the configured maximum. Only the
        // reported live bytes take part in the frame; unwritten tail stays untouched.
        FixedTestSource fixed(input.frameBytes);
        std::copy(samples.begin(), samples.end(), fixed.data());
        GraphicsFrameBuilder builder(fixed);
        assert(buildFixedFrame(builder, descriptor, fixed.data(), fixed.size(), layout.readable)
            == BuildOutcome::Built);
        const auto result = builder.publish();
        assert(result);
        check(result.value(), fixed.data());
        assert(std::all_of(fixed.data() + samples.size(), fixed.data() + fixed.size(),
                           [](std::uint8_t b) { return b == 0xEEU; }));
    }
}

/** An incomplete transfer is shown and says so. What is not known to be missing is not reported. */
void incompleteTransfersSayWhatIsMissing()
{
    const auto built = [](const FramegrabberDetail::CaptureFrameDescriptor& descriptor) {
        auto result = build(descriptor, std::vector<std::uint8_t>(descriptor.readableBytes, 7U));
        assert(result.outcome == BuildOutcome::Built && result.frame);
        return std::move(*result.frame);
    };
    auto descriptor = mono8Descriptor(16U, 4, 4, 4);
    descriptor.readableBytes = 16U;
    expectIncomplete(built(descriptor), std::nullopt);
    descriptor.readableBytes = 10U;
    expectIncomplete(built(descriptor), 10, 16);

    // The board ends the image at the trigger: a cut row is missing something, whole rows are not.
    descriptor.heightIsMaximum = true;
    expectIncomplete(built(descriptor), 10);
    descriptor.readableBytes = 8U;
    expectIncomplete(built(descriptor), std::nullopt);

    // Compressed data and a format with an unknown arrangement have no expected size.
    descriptor.heightIsMaximum = false;
    descriptor.readableBytes = 10U;
    for (const auto format : {Framegrabber::PixelFormat::Jpeg, Framegrabber::PixelFormat::Raw}) {
        descriptor.pixelFormat = format;
        expectIncomplete(built(descriptor), std::nullopt);
    }
}

/** Proof of the actual normal DMA transaction and fixed source, without hardware or fabricated SDK values. */
void canonicalNormalSources()
{
    using FramegrabberGraphicsFrameAdapter::buildFixedFrame;
    using Format = Framegrabber::PixelFormat;
    const auto sourceOf = [](const GraphicsFrame& frame) -> const GraphicsSampleComponentResource& {
        assert(frame.sourceComponents().size() == 1U && frame.firstSourceComponent()->descriptor.id == "dma-source");
        return *frame.firstSourceComponent();
    };
    const auto vendorIs = [](const GraphicsSampleComponentLayout& layout, const int code) {
        return layout.format && layout.format->authority == GraphicsFormatAuthority::Vendor
            && layout.format->vendorAuthority == "Basler Framegrabber FG_FORMAT"
            && layout.format->code == static_cast<std::uint32_t>(code) && !layout.format->namespaceCode;
    };
    const auto standardIs = [](const GraphicsSampleComponentLayout& layout, const std::uint64_t code) {
        return layout.standardLayoutFormat && layout.standardLayoutFormat->authority == GraphicsFormatAuthority::Pfnc
            && layout.standardLayoutFormat->code == code && !layout.standardLayoutFormat->namespaceCode;
    };
    auto mono = mono8Descriptor(8U, 2, 2, 4);
    mono.reportedTransferBytes = 8U;
    mono.captureFacts.timestampTicks = 0x20000000000001ULL;
    const std::vector<std::uint8_t> padded{1, 2, 0xAB, 0xCD, 3, 4, 0xEF, 0x01};
    const auto copied = build(mono, padded);
    assert(copied.outcome == BuildOutcome::Built && copied.copyAttempts == 1 && copied.frame);
    assert(copied.anomalies.total() == 0U);
    const auto& source = sourceOf(*copied.frame);
    assert(vendorIs(source.payload.layout, FG_GRAY) && standardIs(source.payload.layout, 0x01080001U));
    assert(source.payload.layout.parts[0].source.reportedWidth == 2U);
    assert(source.payload.layout.parts[0].rowStartBit(1U) == 32U);
    assert(source.descriptor.capture.time.ticks == 0x20000000000001ULL);
    assert(source.payload.partBytes[0].data() == copied.originalDestination);
    assert(source.payload.partBytes[0].size() == padded.size()
        && std::equal(padded.begin(), padded.end(), source.payload.partBytes[0].begin()));
    expectImage(*copied.frame, 2, 2, {{1, 2, 3, 4}});

    auto packed = mono8Descriptor(12U, 4, 2, 6);
    packed.fgFormat = FG_GRAY12;
    packed.bitsPerPixel = 12;
    packed.reportedPixelBits = 12;
    packed.pixelFormat = Format::Mono12;
    FixedTestSource slot(12U);
    for (std::size_t i = 0U; i < 12U; ++i) slot.data()[i] = static_cast<std::uint8_t>(0x30U + i);
    GraphicsFrameBuilder builder(slot);
    assert(buildFixedFrame(builder, packed, slot.data(), slot.size(), 12U) == BuildOutcome::Built);
    const auto fixedFrame = builder.publish();
    assert(fixedFrame);
    const auto& original = sourceOf(fixedFrame.value()).payload;
    assert(vendorIs(original.layout, FG_GRAY12) && standardIs(original.layout, 0x010C0047U));
    assert(original.partBytes[0].data() == slot.data() && original.partBytes[0].size() == 12U);
    // Mono12p: the low bits of a sample come first.
    expectImage(fixedFrame.value(), 4, 2, {{0x130, 0x323, 0x433, 0x353, 0x736, 0x383, 0xA39, 0x3B3}});
    assert(!sourceOf(fixedFrame.value()).descriptor.capture.attributes.find("framegrabber.reportedTransferBytes"));

    auto rgb = mono8Descriptor(30U, 4, 2, 15);
    rgb.fgFormat = FG_RGB10;
    rgb.bitsPerPixel = 30;
    rgb.reportedPixelBits = 30;
    rgb.pixelFormat = Format::RGB10;
    std::vector<std::uint8_t> colors(30U);
    for (std::size_t i = 0U; i < colors.size(); ++i) colors[i] = static_cast<std::uint8_t>(i + 1U);
    const auto packedRgb = build(rgb, colors);
    assert(packedRgb.frame && packedRgb.copyAttempts == 1);
    const auto& rawRgb = sourceOf(*packedRgb.frame).payload;
    assert(vendorIs(rawRgb.layout, FG_RGB10) && standardIs(rawRgb.layout, 0x021E005CU));
    assert(rawRgb.layout.parts[0].bitOrder == GraphicsSampleBitOrder::LeastSignificantFirst);
    assert(rawRgb.layout.parts[0].firstBitOffset == 0U);
    assert(rawRgb.layout.parts[0].source.reportedWidth == 4U);
    assert(rawRgb.layout.parts[0].rowStartBit(1U) == 120U);
    assert(rawRgb.partBytes[0].data() == packedRgb.originalDestination);
    assert(rawRgb.partBytes[0].size() == colors.size()
        && std::equal(colors.begin(), colors.end(), rawRgb.partBytes[0].begin()));
    const auto bits = [&](const std::size_t row, const std::size_t sample) {
        std::uint32_t value = 0U;
        for (std::size_t bit = 0U; bit < 10U; ++bit)
        {
            const std::size_t at = row * 120U + sample * 10U + bit;
            value |= static_cast<std::uint32_t>(colors[at / 8U] >> (at % 8U) & 1U) << bit;
        }
        return double(value);
    };
    std::vector<Values> packedValues(3U);
    for (std::size_t row = 0U; row < 2U; ++row)
        for (std::size_t sample = 0U; sample < 12U; ++sample)
            packedValues[sample % 3U].push_back(bits(row, sample));
    expectImage(*packedRgb.frame, 4, 2, packedValues);
    assert(packedRgb.frame->firstImage()->descriptor.derivedFromSources.empty());

    rgb.size = rgb.readableBytes = 24U;
    rgb.stride = 12;
    rgb.width = rgb.reportedWidth = 2;
    rgb.bitsPerPixel = 48;
    rgb.reportedPixelBits = 48;
    const auto words = build(rgb, std::vector<std::uint8_t>(24U, 0x02U));
    assert(words.frame && standardIs(sourceOf(*words.frame).payload.layout, 0x02300018U));
    const Values word(4U, 0x202);
    expectImage(*words.frame, 2, 2, {word, word, word});

    // FG_RGB10 is packed or lies in 16-bit words. If the SDK does not report the depth, nothing tells
    // where a sample lies: only the received bytes and their identity stay.
    rgb.reportedPixelBits.reset();
    for (const int planned : {30, 48})
    {
        rgb.bitsPerPixel = planned;
        const auto unknown = build(rgb, std::vector<std::uint8_t>(24U, 0x02U));
        assert(unknown.frame && !unknown.frame->hasImage());
        assert(unknown.anomalies.total() == 1U && unknown.anomalies.countOf(Anomaly::UnknownFormatRaw) == 1U);
        const auto& unknownSource = sourceOf(*unknown.frame);
        assert(vendorIs(unknownSource.payload.layout, FG_RGB10));
        assert(!unknownSource.payload.layout.standardLayoutFormat && unknownSource.payload.layout.channels.empty());
        assert(unknownSource.payload.layout.parts[0].kind == GraphicsSampleStorageKind::Opaque);
        assert(unknownSource.payload.partBytes[0].size() == 24U);
        assert(!unknownSource.descriptor.capture.attributes.find("framegrabber.reportedBitsPerPixel"));
    }

    auto raw = mono8Descriptor(4U, 2, 2, 2);
    raw.fgFormat = FG_RAW;
    raw.pixelFormat = Format::Raw;
    const auto opaque = build(raw, {9U, 8U, 7U, 6U});
    assert(opaque.frame && !opaque.frame->hasImage() && opaque.copyAttempts == 1);
    assert(opaque.anomalies.total() == 1U && opaque.anomalies.countOf(Anomaly::UnknownFormatRaw) == 1U);
    const auto& rawOnly = sourceOf(*opaque.frame).payload;
    assert(vendorIs(rawOnly.layout, FG_RAW) && !rawOnly.layout.standardLayoutFormat);
    assert(rawOnly.layout.parts[0].kind == GraphicsSampleStorageKind::Opaque);
    assert(!rawOnly.layout.parts[0].raster && rawOnly.partBytes[0].data() == opaque.originalDestination
        && rawOnly.partBytes[0][3] == 6U);
}

/** An exact documented applet can emit RGB with an unused fourth byte; zero alone is not evidence. */
void documentedUnusedFourthSample()
{
    using FramegrabberDetail::hasDocumentedZeroFourthSample;
    using Format = Framegrabber::PixelFormat;
    using FramegrabberGraphicsFrameAdapter::buildFixedFrame;
    const int area = PN_MICROENABLE6_CXP12_IC_4C;
    const int penta = PN_MICROENABLE6_IMAFLEX_CXP12_PENTA;
    const auto areaApplet = "Acq_SingleCXP12Area";
    const auto lineApplet = "Acq_PentaCXP12Line";
    assert(hasDocumentedZeroFourthSample(area, areaApplet, "2.5.8.0"));
    assert(hasDocumentedZeroFourthSample(penta, lineApplet, "1.1.3.0"));
    assert(!hasDocumentedZeroFourthSample(area, areaApplet, "2.5.8.1"));
    assert(!hasDocumentedZeroFourthSample(area, areaApplet, ""));
    assert(!hasDocumentedZeroFourthSample(area, "", "2.5.8.0"));
    assert(!hasDocumentedZeroFourthSample(area, lineApplet, "1.1.3.0"));
    assert(!hasDocumentedZeroFourthSample(penta, areaApplet, "2.5.8.0"));
    assert(!hasDocumentedZeroFourthSample(PN_MICROENABLE6_CXP12_IC_2C, areaApplet, "2.5.8.0"));
    assert(!hasDocumentedZeroFourthSample(PN_MICROENABLE6_IMAFLEX_CXP12_PENTA_10G, lineApplet, "1.1.3.0"));
    assert(!hasDocumentedZeroFourthSample(-1, areaApplet, "2.5.8.0"));

    for (const bool isArea : {false, true})
    for (const bool isBgr : {false, true})
    for (const bool qualified : {false, true})
    {
        auto desc = mono8Descriptor(12U, 2, 1, 12);
        desc.fgFormat = isBgr ? FG_BGRA8 : FG_RGBA8;
        desc.pixelFormat = isBgr ? Format::BGRA32 : Format::RGBA32;
        desc.bitsPerPixel = 32;
        desc.reportedPixelBits = 32;
        desc.documentedZeroFourthSample = hasDocumentedZeroFourthSample(isArea ? area : penta,
            isArea ? areaApplet : lineApplet,
            qualified ? (isArea ? "2.5.8.0" : "1.1.3.0") : "unverified");
        // One true-zero alpha sample and one nonzero for the unqualified control.
        const std::vector<std::uint8_t> bytes{200, 50, 10, 0, 8, 9, 100,
            static_cast<std::uint8_t>(qualified ? 0 : 128), 0xAA, 0xBB, 0xCC, 0xDD};
        const auto checkFrame = [&](const GraphicsFrame& frame, const std::uint8_t* original) {
            const auto& component = frame.firstSourceComponent()->payload;
            const auto& layout = component.layout;
            assert(layout.format && layout.format->authority == GraphicsFormatAuthority::Vendor
                && layout.format->code == static_cast<std::uint32_t>(desc.fgFormat));
            assert(component.partBytes[0].data() == original && component.partBytes[0].size() == bytes.size());
            assert(std::equal(bytes.begin(), bytes.end(), component.partBytes[0].begin()));
            const auto& image = frame.firstImage()->payload;
            if (qualified)
            {
                assert(!layout.standardLayoutFormat && layout.channels.size() == 4U);
                assert(layout.channels[0].role == (isBgr ? GraphicsChannelRole::Blue : GraphicsChannelRole::Red));
                assert(layout.channels[2].role == (isBgr ? GraphicsChannelRole::Red : GraphicsChannelRole::Blue));
                assert(layout.channels[3].role == GraphicsChannelRole::Unknown);
                expectImage(frame, 2, 1, {{200, 8}, {50, 9}, {10, 100}});
                assert(!image.channels[3]);
            }
            else
            {
                assert(layout.standardLayoutFormat && layout.standardLayoutFormat->code == (isBgr ? 0x02200017U : 0x02200016U));
                expectImage(frame, 2, 1, {{200, 8}, {50, 9}, {10, 100}, {0, 128}});
                assert(image.channels[3]);
            }
            const auto raw = frame.read(GraphicsChannelRef{"dma-source", 3U});
            assert(raw.problem() == nullptr && raw.value(0, 0) == 0.0 && raw.value(1, 0) == (qualified ? 0.0 : 128.0));
        };

        const auto copied = build(desc, bytes);
        assert(copied.outcome == BuildOutcome::Built && copied.frame && copied.copyAttempts == 1);
        checkFrame(*copied.frame, copied.originalDestination);
        FixedTestSource fixed(bytes.size());
        std::copy(bytes.begin(), bytes.end(), fixed.data());
        GraphicsFrameBuilder builder(fixed);
        assert(buildFixedFrame(builder, desc, fixed.data(), fixed.size(), bytes.size()) == BuildOutcome::Built);
        const auto frame = builder.publish();
        assert(frame);
        checkFrame(frame.value(), fixed.data());
    }

    // A qualified applet must not change the semantics of a different vendor format.
    auto col32 = mono8Descriptor(4U, 1, 1, 4);
    col32.pixelFormat = Format::RGBA32;
    col32.fgFormat = FG_COL32;
    col32.bitsPerPixel = 32;
    col32.reportedPixelBits = 32;
    col32.documentedZeroFourthSample = true;
    const auto ordinary = build(col32, {200, 50, 10, 128});
    assert(ordinary.frame && ordinary.frame->firstSourceComponent()->payload.layout.channels[3].role == GraphicsChannelRole::Alpha);
    expectImage(*ordinary.frame, 1, 1, {{200}, {50}, {10}, {128}});
}

/** Formats that no standard code describes: the channels lie where the applet tables put them. */
void declaredFormats()
{
    using Format = Framegrabber::PixelFormat;
    struct Case { Format format; int fgFormat; int bits; int width; std::vector<std::uint8_t> row; std::vector<Values> channels; };
    const std::vector<Case> cases{
        {Format::RGBX32, FG_RGBX32, 32, 2, {1, 2, 3, 4, 5, 6, 7, 8}, {{1, 5}, {2, 6}, {3, 7}}},
        {Format::RGBA32, FG_COL32, 32, 2, {1, 2, 3, 4, 5, 6, 7, 8}, {{1, 5}, {2, 6}, {3, 7}, {4, 8}}},
        {Format::BGRA32, FG_BGRA8, 0, 1, {1, 2, 3, 4}, {{1}, {2}, {3}, {4}}},
        {Format::YCbCr422_8, FG_YUV422_8, 16, 4, {1, 2, 3, 4, 5, 6, 7, 8}, {{1, 3, 5, 7}, {2, 2, 6, 6}, {4, 4, 8, 8}}},
        {Format::YCbCr422_8_CbYCrY, FG_YCBCR422_8, 16, 4, {1, 2, 3, 4, 5, 6, 7, 8}, {{1, 1, 5, 5}, {2, 4, 6, 8}, {3, 3, 7, 7}}},
        {Format::BiColorGRGB8, FG_BICOLOR_GRGB8, 16, 4, {1, 2, 3, 4, 5, 6, 7, 8}, {{1, 3, 5, 7}, {2, 2, 6, 6}, {4, 4, 8, 8}}},
        {Format::BiColorGBGR10, FG_BICOLOR_GBGR10, 20, 2, {0x01, 0x08, 0x30, 0x00, 0x01}, {{1, 3}, {2, 2}, {4, 4}}},
        {Format::Mono32, FG_GRAY32, 32, 2, {1, 0, 0, 0x80, 2, 0, 0, 0}, {{2147483649.0, 2}}},
        {Format::Binary, FG_BINARY, 1, 8, {0x05}, {{1, 0, 1, 0, 0, 0, 0, 0}}},
        {Format::Mono10, FG_GRAY10, 16, 2, {0xFF, 0x03, 0x01, 0x02}, {{1023, 513}}},
        {Format::RGB14, FG_RGB14, 42, 1, {0x01, 0x80, 0x00, 0x30, 0x00, 0x00}, {{1}, {2}, {3}}},
    };
    for (const auto& item : cases)
    {
        auto descriptor = mono8Descriptor(item.row.size(), item.width, 1, static_cast<int>(item.row.size()));
        descriptor.pixelFormat = item.format;
        descriptor.fgFormat = item.fgFormat;
        descriptor.bitsPerPixel = item.bits;
        descriptor.reportedPixelBits.reset();
        if (item.bits != 0) descriptor.reportedPixelBits = item.bits;
        const auto built = build(descriptor, item.row);
        assert(built.frame && built.anomalies.total() == 0U);
        const auto& source = *built.frame->firstSourceComponent();
        const auto& layout = source.payload.layout;
        const bool unusedSample = item.fgFormat == FG_RGBX32;
        assert(!layout.standardLayoutFormat && layout.channels.size() == item.channels.size() + (unusedSample ? 1U : 0U));
        expectImage(*built.frame, item.width, 1, item.channels);
        if (unusedSample)
        {
            // It is no opacity, but it was received and can be read.
            assert(layout.channels[3].role == GraphicsChannelRole::Unknown);
            const auto reader = built.frame->read(GraphicsChannelRef{"dma-source", 3U});
            assert(reader.problem() == nullptr && reader.value(0, 0) == 4.0 && reader.value(1, 0) == 8.0);
        }
        // The SDK does not say in which order the samples of these formats lie.
        const bool assumed = item.fgFormat == FG_COL32 || item.fgFormat == FG_YUV422_8 || item.fgFormat == FG_YCBCR422_8;
        for (const auto* const capture : {&source.descriptor.capture, &built.frame->firstImage()->descriptor.capture})
        {
            const auto* const mark = capture->attributes.find("channelOrderAssumed");
            assert(assumed ? mark && mark->type == GraphicsAttributeType::Boolean && mark->integer == 1 : !mark);
        }
    }

    auto bayer = mono8Descriptor(4U, 2, 2, 2);
    bayer.pixelFormat = Format::BayerGB8;
    bayer.fgFormat = FG_BAYERGB8;
    bayer.reportedPixelBits.reset();
    const auto mosaic = build(bayer, {1, 2, 3, 4});
    expectImage(*mosaic.frame, 2, 2, {{1, 2, 3, 4}});
    const auto channels = graphicsChannelLayout(mosaic.frame->firstSourceComponent()->payload.layout);
    using Role = GraphicsChannelRole;
    assert(channels.channels.front().role == Role::Mosaic && channels.mosaic);
    assert(channels.mosaic->at(0U, 0U) == Role::Green && channels.mosaic->at(1U, 0U) == Role::Blue
        && channels.mosaic->at(0U, 1U) == Role::Red && channels.mosaic->at(1U, 1U) == Role::Green);
}

} // namespace

int main(int argc, char** argv)
{
    normalGatedLineSources();
    if (argc == 2 && std::string(argv[1]) == "--line-gated-layout") return 0;
    incompleteTransfersSayWhatIsMissing();
    canonicalNormalSources();
    documentedUnusedFourthSample();
    if (argc == 2 && std::string(argv[1]) == "--canonical") return 0;
    declaredFormats();
    {
        using FramegrabberDetail::exposureIsFixed;
        const std::string both = R"(<Float Name="ExposureTime"/><Enumeration Name="ExposureMode"/><Enumeration Name="ExposureAuto"/>)";
        const std::string neither = R"(<Float Name="ExposureTime"/>)";
        assert(exposureIsFixed("Timed", "Off", both));
        assert(!exposureIsFixed("Timed", "Continuous", both));
        assert(!exposureIsFixed("TriggerWidth", "Off", both));
        // A camera without the features exposes as ExposureTime says.
        assert(exposureIsFixed(std::nullopt, std::nullopt, neither));
        // A read that fails now does not mean that the camera has no automatic exposure.
        for (const std::string& description : {both,
                 std::string("<Float Name='ExposureTime'/><Enumeration Name='ExposureMode'/>"
                             "<Enumeration Name='ExposureAuto'/>"),
                 std::string("<Float Name = \"ExposureTime\"/><Enumeration NameSpace=\"Standard\"\n  Name = "
                             "\"ExposureMode\"/><Enumeration Name\t=\t'ExposureAuto'></Enumeration>")})
        {
            assert(exposureIsFixed("Timed", "Off", description));
            assert(!exposureIsFixed("Timed", "Continuous", description));
            assert(!exposureIsFixed("Timed", std::nullopt, description));
            assert(!exposureIsFixed(std::nullopt, "Off", description));
        }
        // A description that is missing or cannot be searched proves nothing.
        assert(!exposureIsFixed("Timed", std::nullopt, {}));
        assert(!exposureIsFixed("Timed", std::nullopt, std::string("<\0F\0l\0o\0a\0t\0", 12)));
    }

    {
        auto descriptor = mono8Descriptor(4U, 2, 2, 2);
        descriptor.fgFormat = FG_GRAY;
        descriptor.captureFacts.frameId = 123U;
        descriptor.captureFacts.timestampTicks = 999U;
        descriptor.captureFacts.timestampFrequency = 1000U;
        descriptor.captureFacts.imageTag = 7U;
        descriptor.camera.vendor = "Vendor";
        descriptor.camera.model = "Model";
        descriptor.camera.serialNumber = "24012345";
        descriptor.camera.exposureTimeUs = 250.5;

        const Built built = build(descriptor, {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built);
        assert(built.copyAttempts == 1);
        assert(built.frame.has_value() && built.frame->isValid());
        const GraphicsImageResource* const resource = built.frame->firstImage();
        assert(resource != nullptr);
        expectImage(*built.frame, 2, 2, {{1, 2, 3, 4}});
        assert(resource->descriptor.capture.time.ticks == 999U);
        assert(resource->descriptor.capture.time.ticksPerSecond == 1000U);
        assert(resource->descriptor.capture.time.clock == GraphicsClock::Device);
        assert(resource->descriptor.capture.camera.vendor == "Vendor");
        assert(resource->descriptor.capture.camera.model == "Model");
        assert(resource->descriptor.capture.camera.serialNumber == "24012345");
        const auto* const exposure =
            resource->descriptor.capture.attributes.find(GraphicsAttributeName::ExposureTime);
        assert(exposure != nullptr && exposure->real == 250.5 && exposure->unit == "us");
        assert(built.frame->metadata().frameId == "123" && built.frame->metadata().frameIndex == std::uint64_t{123});
        const auto* const tag = built.frame->metadata().attributes.find("framegrabber.imageTag");
        assert(tag != nullptr && tag->integer == 7);
        const auto* const sequence = built.frame->metadata().attributes.find("framegrabber.captureSequence");
        assert(sequence != nullptr && sequence->integer == 9);
    }

    {
        // What a transfer lacks is invalid; the image keeps its declared size.
        const Built built = build(mono8Descriptor(3U, 2, 2, 2), {1U, 2U, 3U});
        assert(built.outcome == BuildOutcome::Built);
        expectImage(*built.frame, 2, 2, {{1, 2, 3, std::nullopt}});
        expectIncomplete(*built.frame, 3, 4);
        // So are whole rows.
        const Built oneRow = build(mono8Descriptor(2U, 2, 3, 2), {1U, 2U});
        expectImage(*oneRow.frame, 2, 3, {{1, 2, std::nullopt, std::nullopt, std::nullopt, std::nullopt}});
        expectIncomplete(*oneRow.frame, 2, 6);
    }

    {
        const Built built = build(mono8Descriptor(4U, 2, 2, 2), {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built);
        // No capture facts were sampled: nothing is invented.
        assert(built.frame->metadata().frameId.empty() && !built.frame->metadata().frameIndex);
        assert(built.frame->firstImage()->descriptor.capture.time.clock == GraphicsClock::NoClock);
        assert(built.frame->firstImage()->descriptor.capture.camera.model.empty());
        assert(built.frame->firstImage()->descriptor.capture.attributes.empty());
        assert(built.frame->metadata().attributes.find("framegrabber.imageTag") == nullptr);
    }

    {
        const Built built = build(mono8Descriptor(0U, 2, 2, 2), {});
        assert(built.outcome == BuildOutcome::Unusable);
        assert(!built.failure.empty());
        assert(built.copyAttempts == 0);
    }

    {
        // A zero stride retains the readable bytes without inventing rows.
        const Built built = build(mono8Descriptor(4U, 2, 2, 0), {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built && !built.frame->hasImage());
        const auto& bytes = built.frame->firstSourceComponent()->payload.partBytes[0];
        assert(bytes.size() == 4U && bytes[3] == 4U);
        assert(built.anomalies.total() == 1U
            && built.anomalies.countOf(Anomaly::InvalidGeometryRaw) == 1U);
    }

    {
        // An unknown reported vendor format remains original raw data, not Mono8.
        auto descriptor = mono8Descriptor(4U, 2, 2, 2);
        descriptor.pixelFormat = Framegrabber::PixelFormat::Unknown;
        descriptor.fgFormat = 0x7FFF;
        const Built built = build(descriptor, {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built && !built.frame->hasImage());
        const auto& original = built.frame->firstSourceComponent()->payload;
        assert(original.layout.format && original.layout.format->code == 0x7FFFU && !original.layout.standardLayoutFormat);
        assert(built.anomalies.total() == 1U
            && built.anomalies.countOf(Anomaly::UnknownFormatRaw) == 1U);
    }

    {
        // An odd YCbCr 4:2:2 width loses its last column.
        FramegrabberDetail::CaptureFrameDescriptor descriptor;
        descriptor.size = descriptor.readableBytes = 4U;
        descriptor.fgFormat = FG_YUV422_8;
        descriptor.width = 3;
        descriptor.height = 1;
        descriptor.stride = 4;
        descriptor.bitsPerPixel = 16;
        descriptor.reportedPixelBits = 16;
        descriptor.pixelFormat = Framegrabber::PixelFormat::YCbCr422_8;
        descriptor.frameSeq = 3U;
        const Built built = build(descriptor, {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built);
        expectImage(*built.frame, 2, 1, {{1, 3}, {2, 2}, {4, 4}});
        assert(built.anomalies.total() == 1U
            && built.anomalies.countOf(Anomaly::OddWidthTrimmed) == 1U);
    }

    {
        // Pixels that do not fit between two rows are not part of the image.
        FramegrabberDetail::CaptureFrameDescriptor descriptor;
        descriptor.size = descriptor.readableBytes = 4U;
        descriptor.fgFormat = FG_GRAY16;
        descriptor.width = 2;
        descriptor.height = 2;
        descriptor.stride = 2;
        descriptor.bitsPerPixel = 16;
        descriptor.reportedPixelBits = 16;
        descriptor.pixelFormat = Framegrabber::PixelFormat::Mono16;
        descriptor.frameSeq = 4U;
        const Built built = build(descriptor, {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built);
        expectImage(*built.frame, 1, 2, {{0x201, 0x403}});
        assert(built.anomalies.total() == 1U && built.anomalies.countOf(Anomaly::ShortRows) == 1U);
    }

    {
        // Padded DMA rows stay as they are.
        const Built built = build(mono8Descriptor(8U, 2, 2, 4), {1U, 2U, 9U, 9U, 5U, 6U, 9U, 9U});
        assert(built.outcome == BuildOutcome::Built);
        expectImage(*built.frame, 2, 2, {{1, 2, 5, 6}});
    }

    {
        // A copy the gate rejects (the DMA buffer was overwritten) builds no frame.
        const Built built = build(mono8Descriptor(4U, 2, 2, 2), {1U, 2U, 3U, 4U}, true);
        assert(built.outcome == BuildOutcome::CopyDropped);
        assert(built.copyAttempts == 1);
        assert(!built.frame.has_value());
    }

    {
        // Short DMA data keeps only the readable bytes, in place.
        using FramegrabberGraphicsFrameAdapter::buildFixedFrame;

        GraphicsFrameBuilder builder;
        std::uint8_t* const reserved = builder.reserve(16U);
        assert(reserved != nullptr);
        std::memset(reserved, 0xCD, 16U);
        reserved[0] = 0x11U;
        reserved[1] = 0x02U;
        reserved[2] = 0x22U;
        reserved[3] = 0x03U;
        reserved[4] = 0x33U;
        reserved[5] = 0x04U;

        FramegrabberDetail::CaptureFrameDescriptor desc;
        desc.size = 8U;
        desc.width = 2;
        desc.height = 2;
        desc.stride = 4;
        desc.bitsPerPixel = 12;
        desc.reportedPixelBits = 12;
        desc.fgFormat = FG_GRAY16;
        desc.pixelFormat = Framegrabber::PixelFormat::Mono16;
        desc.frameSeq = 42U;
        desc.captureFacts.frameId = 555U;
        desc.captureFacts.timestampTicks = 4242U;
        desc.captureFacts.timestampFrequency = 2000U;
        desc.captureFacts.imageTag = 11U;
        desc.camera.vendor = "Vendor";
        desc.camera.model = "Model";
        desc.camera.serialNumber = "S1";
        desc.camera.exposureTimeUs = 125.25;

        std::string reason;
        const auto outcome = buildFixedFrame(builder, desc, reserved, 16U, 6U, nullptr, &reason);
        assert(outcome == BuildOutcome::Built);
        const auto published = builder.publish();
        assert(published);
        assert(published.value().firstImage()->payload.significantBits == 12U);
        assert(published.value().firstSourceComponent()->payload.partBytes[0].data() == reserved);
        assert(published.value().firstSourceComponent()->payload.partBytes[0].size() == 6U);
        expectImage(published.value(), 2, 2, {{0x211, 0x322, 0x433, std::nullopt}});
        expectIncomplete(published.value(), 6, 8);
        // The fixed path gives the same capture metadata as the copied path.
        const auto& capture = published.value().firstImage()->descriptor.capture;
        assert(capture.time.ticks == 4242U && capture.time.ticksPerSecond == 2000U);
        assert(capture.time.clock == GraphicsClock::Device);
        assert(capture.camera.vendor == "Vendor" && capture.camera.model == "Model");
        assert(capture.camera.serialNumber == "S1");
        const auto* const fixedExposure = capture.attributes.find(GraphicsAttributeName::ExposureTime);
        assert(fixedExposure != nullptr && fixedExposure->real == 125.25 && fixedExposure->unit == "us");
        assert(published.value().metadata().frameId == "555");
        assert(published.value().metadata().frameIndex == std::uint64_t{555});
        const auto* const fixedTag = published.value().metadata().attributes.find("framegrabber.imageTag");
        assert(fixedTag != nullptr && fixedTag->integer == 11);
        const auto* const fixedSequence =
            published.value().metadata().attributes.find("framegrabber.captureSequence");
        assert(fixedSequence != nullptr && fixedSequence->integer == 42);

        // An incomplete packed transfer.
        FixedTestSource packedSource(64U);
        for (std::size_t i = 0U; i < 9U; ++i) packedSource.data()[i] = static_cast<std::uint8_t>(0x30U + i);
        FramegrabberDetail::CaptureFrameDescriptor packedDesc;
        packedDesc.size = 10U;
        packedDesc.width = 4;
        packedDesc.height = 2;
        packedDesc.stride = 5;
        packedDesc.bitsPerPixel = 10;
        packedDesc.reportedPixelBits = 10;
        packedDesc.fgFormat = FG_GRAY10;
        packedDesc.pixelFormat = Framegrabber::PixelFormat::Mono10;
        packedDesc.frameSeq = 43U;
        GraphicsFrameBuilder packedBuilder(packedSource);
        const auto packedOutcome = buildFixedFrame(
            packedBuilder, packedDesc, packedSource.data(), packedSource.size(), 9U, nullptr, &reason);
        assert(packedOutcome == BuildOutcome::Built);
        const auto packedFrame = packedBuilder.publish();
        assert(packedFrame);
        assert(packedFrame.value().firstSourceComponent()->payload.partBytes[0].data() == packedSource.data());
        assert(packedFrame.value().firstSourceComponent()->payload.partBytes[0].size() == 9U);
        expectImage(packedFrame.value(), 4, 2, {{0x130, 0x8c, 0x333, 0xd0, 0x235, 0x1cd, 0x383, std::nullopt}});
        expectIncomplete(packedFrame.value(), 9, 10);

        // Rows without room for their last pixel.
        FixedTestSource fittedSource(64U);
        for (std::size_t i = 0U; i < 8U; ++i) fittedSource.data()[i] = static_cast<std::uint8_t>(0x40U + i);
        packedDesc.size = 8U;
        packedDesc.stride = 4;
        GraphicsFrameBuilder fittedBuilder(fittedSource);
        assert(buildFixedFrame(fittedBuilder, packedDesc, fittedSource.data(), fittedSource.size(), 8U, nullptr, &reason)
               == BuildOutcome::Built);
        const auto fittedFrame = fittedBuilder.publish();
        assert(fittedFrame);
        assert(fittedFrame.value().firstSourceComponent()->payload.partBytes[0].data() == fittedSource.data());
        expectImage(fittedFrame.value(), 3, 2, {{0x140, 0x90, 0x34, 0x144, 0x191, 0x74}});
        expectIncomplete(fittedFrame.value(), std::nullopt);
    }
}
