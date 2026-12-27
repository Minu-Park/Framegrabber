#include "FramegrabberCameraXml.h"
#include "FramegrabberCameraWrite.h"

#include <cassert>
#include <cstdio>
#include <string>
#include <string_view>
#include <tuple>

namespace
{

const FramegrabberCameraXml::Declaration* findByName(
    const std::vector<FramegrabberCameraXml::Declaration>& declarations, const std::string& name)
{
    for (const auto& declaration : declarations)
    {
        if (declaration.name == name) return &declaration;
    }
    return nullptr;
}

const char* const kCameraXml = R"XML(<?xml version="1.0" encoding="UTF-8"?>
<RegisterDescription>
  <Category Name="Root">
    <pFeature>ImageFormatControl</pFeature>
    <pFeature>AcquisitionControl</pFeature>
  </Category>
  <Category Name="ImageFormatControl">
    <DisplayName>Image Format Control</DisplayName>
    <pFeature>Width</pFeature>
    <pFeature>TriggerMode</pFeature>
    <pFeature>ExposureTime</pFeature>
    <pFeature>Gain</pFeature>
    <pFeature>DeviceTemperature</pFeature>
  </Category>
  <Category Name="AcquisitionControl">
    <pFeature>AcquisitionStart</pFeature>
  </Category>
  <IntReg Name="Width">
    <DisplayName>Width</DisplayName>
    <Description>Image width &amp; height</Description>
    <Unit>px</Unit>
    <pValue>WidthRaw</pValue>
    <pIsAvailable>WidthAvailable</pIsAvailable>
  </IntReg>
  <IntReg Name="WidthRaw">
    <DisplayName>Width Raw</DisplayName>
    <AccessMode>RW</AccessMode>
  </IntReg>
  <Enumeration Name="TriggerMode">
    <DisplayName>Trigger Mode</DisplayName>
    <Visibility>Guru</Visibility>
    <AccessMode>RW</AccessMode>
    <EnumEntry Name="Off"><DisplayName>Off</DisplayName></EnumEntry>
    <EnumEntry Name="On"><DisplayName>On</DisplayName></EnumEntry>
  </Enumeration>
  <Float Name="ExposureTime">
    <ToolTip>Exposure time in us</ToolTip>
    <Unit>us</Unit>
    <ImposedAccessMode>RW</ImposedAccessMode>
    <Visibility>Expert</Visibility>
    <pIsLocked>ExposureLocked</pIsLocked>
  </Float>
  <Integer Name="Gain">
    <AccessMode>WO</AccessMode>
    <pIsImplemented>GainImplemented</pIsImplemented>
  </Integer>
  <Float Name="DeviceTemperature">
    <Unit>C</Unit>
  </Float>
  <Command Name="AcquisitionStart">
    <AccessMode>WO</AccessMode>
  </Command>
</RegisterDescription>
)XML";

// Exercise the exact Playground-facing write policy with ordinary accepting
// synthetic camera setters, without invoking the vendor SDK or inventing a readback.
bool cameraWriteAcceptance()
{
    using playground::DeviceError;
    using playground::DeviceErrorKind;
    using playground::ParameterType;
    using CoreValue = Framegrabber::ParameterValue;

    int calls = 0;
    int strictReads = 0;
    double actualExposure = 100.0;
    bool acceptedExposure = false;
    try
    {
        FramegrabberCameraWrite::apply(ParameterType::Real, playground::ParameterValue{104.0},
            [&](const CoreValue& requested, bool verify) {
                ++calls;
                assert(std::get<double>(requested) == 104.0);
                actualExposure = 105.0; // The camera accepts and quantizes the requested exposure.
                if (verify) ++strictReads;
                return !verify || actualExposure == std::get<double>(requested);
            });
        acceptedExposure = true;
    }
    catch (const DeviceError&)
    {
        // A rejected accepted write is a normal functional test failure, not a crash.
    }

    // A valid write-only feature accepts the write but supplies no readable value.
    bool wroteGain = false;
    bool acceptedGain = false;
    try
    {
        FramegrabberCameraWrite::apply(ParameterType::Integer, playground::ParameterValue{std::int64_t{7}},
            [&](const CoreValue& requested, bool verify) {
                ++calls;
                wroteGain = std::get<std::int64_t>(requested) == 7;
                if (verify) ++strictReads;
                return wroteGain && !verify;
            });
        acceptedGain = true;
    }
    catch (const DeviceError&) {}

    // A genuine SDK write refusal remains an error; there is no retry or optimistic success.
    bool rejected = false;
    try
    {
        FramegrabberCameraWrite::apply(ParameterType::Real, playground::ParameterValue{120.0},
            [&](const CoreValue&, bool verify) {
                ++calls;
                if (verify) ++strictReads;
                return false;
            });
    }
    catch (const DeviceError& error)
    {
        rejected = error.kind() == DeviceErrorKind::Failed;
    }
    const bool passed = acceptedExposure && acceptedGain && wroteGain && rejected
        && calls == 3 && strictReads == 0 && actualExposure == 105.0;
    if (!passed)
        std::fprintf(stderr, "camera writes: exposure accepted=%d, write-only accepted=%d, strict reads=%d, refusal=%d, calls=%d\n",
                     static_cast<int>(acceptedExposure), static_cast<int>(acceptedGain),
                     strictReads, static_cast<int>(rejected), calls);
    return passed;
}

} // namespace

int main(int argc, char** argv)
{
    if (!cameraWriteAcceptance()) return 1;
    if (argc == 2 && std::string_view(argv[1]) == "--camera-write-acceptance") return 0;
    const auto declarations = FramegrabberCameraXml::parseDeclarations(kCameraXml);
    assert(declarations.size() == 6U);
    assert(declarations.front().name == "Width");
    assert(declarations.back().name == "AcquisitionStart");

    const auto* const width = findByName(declarations, "Width");
    assert(width != nullptr);
    assert(width->tag == "IntReg");
    assert(width->displayName == "Width");
    assert(width->description == "Image width & height");
    assert(width->unit == "px");
    assert(width->accessMode == "RW"); // resolved through pValue
    assert(width->availableFeature == "WidthAvailable");
    assert(width->categoryPath == std::vector<std::string>{"Image Format Control"});

    const auto* const triggerMode = findByName(declarations, "TriggerMode");
    assert(triggerMode != nullptr);
    assert(triggerMode->visibility == "Guru");
    assert(triggerMode->enumEntries == std::vector<std::string>({"Off", "On"}));

    const auto* const exposure = findByName(declarations, "ExposureTime");
    assert(exposure != nullptr);
    assert(exposure->description == "Exposure time in us");
    assert(exposure->unit == "us");
    assert(exposure->accessMode == "RW");
    assert(exposure->visibility == "Expert");
    assert(exposure->lockedFeature == "ExposureLocked");

    const auto* const gain = findByName(declarations, "Gain");
    assert(gain != nullptr);
    assert(gain->accessMode == "WO");
    assert(gain->implementedFeature == "GainImplemented");

    const auto* const start = findByName(declarations, "AcquisitionStart");
    assert(start != nullptr);
    assert(start->tag == "Command");
    assert(start->categoryPath == std::vector<std::string>{"AcquisitionControl"});

    // A UTF-8 byte order mark changes nothing; one that is not at the start is not XML.
    const std::string mark = "\xEF\xBB\xBF";
    const auto marked = FramegrabberCameraXml::parseDeclarations(mark + kCameraXml);
    assert(marked.size() == declarations.size());
    for (std::size_t i = 0; i < marked.size(); ++i)
    {
        const auto fields = [](const FramegrabberCameraXml::Declaration& value) {
            return std::tie(value.name, value.tag, value.displayName, value.description, value.unit,
                value.accessMode, value.visibility, value.implementedFeature, value.lockedFeature,
                value.availableFeature, value.categoryPath, value.enumEntries);
        };
        assert(fields(marked[i]) == fields(declarations[i]));
    }
    assert(FramegrabberCameraXml::parseDeclarations(mark).empty());
    assert(FramegrabberCameraXml::parseDeclarations(" " + mark + kCameraXml).empty());

    // A category that references itself terminates and still yields its features once.
    const char* const cyclic = R"XML(<RegisterDescription>
  <Category Name="Root"><pFeature>Loop</pFeature></Category>
  <Category Name="Loop">
    <pFeature>Loop</pFeature>
    <pFeature>Width</pFeature>
  </Category>
  <Integer Name="Width"><AccessMode>RW</AccessMode></Integer>
</RegisterDescription>)XML";
    const auto cyclicDeclarations = FramegrabberCameraXml::parseDeclarations(cyclic);
    assert(cyclicDeclarations.size() == 1U);
    assert(cyclicDeclarations.front().name == "Width");

    // Top-level categories without a Root category are all walked.
    const char* const noRoot = R"XML(<RegisterDescription>
  <Categories>
    <Category Name="Root"><pFeature>Width</pFeature></Category>
  </Categories>
  <Integer Name="Width"><AccessMode>RO</AccessMode></Integer>
</RegisterDescription>)XML";
    const auto noRootDeclarations = FramegrabberCameraXml::parseDeclarations(noRoot);
    assert(noRootDeclarations.size() == 1U);
    assert(noRootDeclarations.front().accessMode == "RO");

    assert(FramegrabberCameraXml::parseDeclarations("").empty());
    assert(FramegrabberCameraXml::parseDeclarations("not xml at all").empty());
    assert(FramegrabberCameraXml::parseDeclarations("<RegisterDescription>").empty());
}
