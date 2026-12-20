/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "color.h"
#include "../scripting_catalog.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace Framework::Scripting::Builtins {

    std::string Color::toHex(std::optional<bool> includeAlpha) const {
        int r = static_cast<int>(std::round(_color.r * 255.0f));
        int g = static_cast<int>(std::round(_color.g * 255.0f));
        int b = static_cast<int>(std::round(_color.b * 255.0f));
        int a = static_cast<int>(std::round(_color.a * 255.0f));

        r = std::max(0, std::min(255, r));
        g = std::max(0, std::min(255, g));
        b = std::max(0, std::min(255, b));
        a = std::max(0, std::min(255, a));

        std::ostringstream ss;
        ss << "#" << std::hex << std::setfill('0');
        ss << std::setw(2) << r << std::setw(2) << g << std::setw(2) << b;
        if (includeAlpha.value_or(false)) {
            ss << std::setw(2) << a;
        }
        return ss.str();
    }

    namespace {
        uint32_t colorByte(float v) {
            return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
        }
    } // namespace

    uint32_t Color::toRGBA() const {
        return (colorByte(_color.r) << 24) | (colorByte(_color.g) << 16) | (colorByte(_color.b) << 8) | colorByte(_color.a);
    }

    uint32_t Color::toARGB() const {
        return (colorByte(_color.a) << 24) | (colorByte(_color.r) << 16) | (colorByte(_color.g) << 8) | colorByte(_color.b);
    }

    std::string Color::toString() const {
        std::ostringstream ss;
        ss << "Color(" << _color.r << ", " << _color.g << ", " << _color.b << ", " << _color.a << ")";
        return ss.str();
    }

    Color Color::fromHex(std::string_view hexInput) {
        std::string hex(hexInput);

        // Remove # prefix if present
        if (!hex.empty() && hex[0] == '#') {
            hex = hex.substr(1);
        }

        float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;

        if (hex.length() != 6 && hex.length() != 8) {
            return Color(r, g, b, a);
        }
        try {
            r = static_cast<float>(std::stoi(hex.substr(0, 2), nullptr, 16)) / 255.0f;
            g = static_cast<float>(std::stoi(hex.substr(2, 2), nullptr, 16)) / 255.0f;
            b = static_cast<float>(std::stoi(hex.substr(4, 2), nullptr, 16)) / 255.0f;
            if (hex.length() == 8) {
                a = static_cast<float>(std::stoi(hex.substr(6, 2), nullptr, 16)) / 255.0f;
            }
        }
        catch (...) {
            // Invalid hex, use defaults
        }

        return Color(r, g, b, a);
    }

    Color Color::fromRGB(float r, float g, float b, std::optional<float> a) {
        return Color(r / 255.0f, g / 255.0f, b / 255.0f, a.value_or(255.0f) / 255.0f);
    }

    void Color::Declare(v8pp::metadata::registry &catalog) {
        v8pp::metadata::symbol &symbol = catalog.constructor("Color", "Mutable RGBA color, with components stored from 0 to 1.");
        symbol.constructor             = v8pp::metadata::function_of<void (*)(float, float, float, std::optional<float>)>("constructor", v8pp::metadata::docs("void",
                                                                                                                                             {
                                                                                                                                                 v8pp::metadata::param("r", "number", false, "Initial red component from 0 to 1."),
                                                                                                                                                 v8pp::metadata::param("g", "number", false, "Initial green component from 0 to 1."),
                                                                                                                                                 v8pp::metadata::param("b", "number", false, "Initial blue component from 0 to 1."),
                                                                                                                                                 v8pp::metadata::param("a", "number", true, "Optional alpha component from 0 to 1; defaults to 1."),
                                                                                                                                             },
                                                                                                                                             "Creates a color from normalized RGBA components."));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("lerp",
            v8pp::metadata::docs("this", {v8pp::metadata::param("target", "Color", false, "Destination color."), v8pp::metadata::param("t", "number", false, "Interpolation factor; 0 keeps this color and 1 reaches target.")},
                "Linearly interpolates every component toward a target in place.", "This mutated color for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("set", v8pp::metadata::docs("this",
                                                                                   {v8pp::metadata::param("r", "number", false, "Replacement red component from 0 to 1."), v8pp::metadata::param("g", "number", false, "Replacement green component from 0 to 1."),
                                                                                       v8pp::metadata::param("b", "number", false, "Replacement blue component from 0 to 1."), v8pp::metadata::param("a", "number", true, "Optional replacement alpha; defaults to 1 when omitted.")},
                                                                                   "Replaces this color's normalized components in place.", "This mutated color for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("clone", v8pp::metadata::docs("Color", {}, "Creates an independent copy of this color.", "New color with the same components.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("toHex",
            v8pp::metadata::docs("string", {v8pp::metadata::param("includeAlpha", "boolean", true, "Whether to append the alpha byte; defaults to false.")}, "Converts normalized components to a hexadecimal CSS-style string.", "Lowercase #rrggbb or #rrggbbaa string.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("toString", v8pp::metadata::docs("string", {}, "Formats this color for logging and debugging.", "Text in Color(r, g, b, a) form.")));
        symbol.add_property("r", std::string("number"), "Mutable normalized red component.", false);
        symbol.add_property("g", std::string("number"), "Mutable normalized green component.", false);
        symbol.add_property("b", std::string("number"), "Mutable normalized blue component.", false);
        symbol.add_property("a", std::string("number"), "Mutable normalized alpha component.", false);
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("toJSON", v8pp::metadata::docs("{ r: number; g: number; b: number; a: number }", {}, "Converts this color to a plain object for JSON.stringify.", "Object containing the current normalized components.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("fromHex",
            v8pp::metadata::docs("Color", {v8pp::metadata::param("hex", "string", false, "Hexadecimal color in #RRGGBB or #RRGGBBAA form; the leading # is optional. Three- and four-digit shorthands are not supported.")}, "Parses a hexadecimal color string.",
                "Parsed color, or opaque white when the input is invalid."),
            true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("fromRGB",
            v8pp::metadata::docs("Color",
                {v8pp::metadata::param("r", "number", false, "Red byte from 0 to 255."), v8pp::metadata::param("g", "number", false, "Green byte from 0 to 255."), v8pp::metadata::param("b", "number", false, "Blue byte from 0 to 255."),
                    v8pp::metadata::param("a", "number", true, "Optional alpha byte from 0 to 255; defaults to 255.")},
                "Creates a normalized color from byte components.", "New normalized color."),
            true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("white", v8pp::metadata::docs("Color", {}, "Creates opaque white.", "New Color(1, 1, 1, 1)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("black", v8pp::metadata::docs("Color", {}, "Creates opaque black.", "New Color(0, 0, 0, 1)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("red", v8pp::metadata::docs("Color", {}, "Creates opaque red.", "New Color(1, 0, 0, 1)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("green", v8pp::metadata::docs("Color", {}, "Creates opaque green.", "New Color(0, 1, 0, 1)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("blue", v8pp::metadata::docs("Color", {}, "Creates opaque blue.", "New Color(0, 0, 1, 1)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("yellow", v8pp::metadata::docs("Color", {}, "Creates opaque yellow.", "New Color(1, 1, 0, 1)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("cyan", v8pp::metadata::docs("Color", {}, "Creates opaque cyan.", "New Color(0, 1, 1, 1)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("magenta", v8pp::metadata::docs("Color", {}, "Creates opaque magenta.", "New Color(1, 0, 1, 1)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("transparent", v8pp::metadata::docs("Color", {}, "Creates fully transparent black.", "New Color(0, 0, 0, 0)."), true));
    }

    void Color::Register(v8::Isolate *isolate, v8::Local<v8::Object> global) {
        ValueClasses::Publish(isolate, global, ValueClasses::Kind::Color);
    }

    v8::Local<v8::Object> Color::NewInstance(v8::Isolate *isolate, const glm::vec4 &value) {
        const double components[] = {value.r, value.g, value.b, value.a};
        return ValueClasses::New(isolate, ValueClasses::Kind::Color, components);
    }

} // namespace Framework::Scripting::Builtins
