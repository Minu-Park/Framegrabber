#pragma once

#include <Playground/DevicePlugin.h>
#include "Framegrabber.h"

#include <cstdint>
#include <string>
#include <utility>
#include <variant>

namespace FramegrabberCameraWrite
{

/** @brief Apply a parameter write after the caller checks the camera access gates.
 * The SDK's write result reports acceptance. Playground's parameter table asks the
 * normal read callback for the actual value afterwards; that value may be rounded
 * by the camera, or absent for a write-only feature. Do not require the core's
 * optional strict equality readback for this one Playground-facing path.
 */
template<class Setter>
void apply(const playground::ParameterType type, const playground::ParameterValue& value, Setter&& setter)
{
    Framegrabber::ParameterValue sdkValue = std::int64_t{0};
    const auto require = [](const bool condition, const char* message) {
        if (!condition) throw playground::DeviceError(message, playground::DeviceErrorKind::InvalidValue);
    };
    switch (type)
    {
    case playground::ParameterType::Integer:
        require(std::holds_alternative<std::int64_t>(value), "The value is not an integer.");
        sdkValue = std::get<std::int64_t>(value);
        break;
    case playground::ParameterType::Boolean:
        require(std::holds_alternative<bool>(value), "The value is not a boolean.");
        sdkValue = std::int64_t(std::get<bool>(value) ? 1 : 0);
        break;
    case playground::ParameterType::Real:
        require(std::holds_alternative<double>(value), "The value is not a number.");
        sdkValue = std::get<double>(value);
        break;
    case playground::ParameterType::Text:
    case playground::ParameterType::Choice:
        require(std::holds_alternative<std::string>(value), "The value is not text.");
        sdkValue = std::get<std::string>(value);
        break;
    }
    if (!std::forward<Setter>(setter)(sdkValue, false))
        throw playground::DeviceError("The SDK rejected the camera write.", playground::DeviceErrorKind::Failed);
}

} // namespace FramegrabberCameraWrite
