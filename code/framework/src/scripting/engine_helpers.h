/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <cerrno>

#include <v8.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace Framework::Scripting {

    // For native code that calls a script and may itself have been called by one of the same isolate. Its TryCatch also
    // catches the end of a script stopped from outside (process.exit(), a limit), and the caller would carry on: this
    // ends it as well, at the first function it calls or loop it turns once the native code is done. Declare it before
    // the TryCatch.
    class ScriptEnd final {
      public:
        explicit ScriptEnd(v8::Isolate *isolate): _isolate(isolate) {}

        ~ScriptEnd() {
            if (_ended) {
                _isolate->TerminateExecution();
            }
        }

        ScriptEnd(const ScriptEnd &)            = delete;
        ScriptEnd &operator=(const ScriptEnd &) = delete;

        // Call before `tryCatch` is reset or read again. Whether a script was stopped, now or at an earlier call.
        bool Caught(const v8::TryCatch &tryCatch) {
            _ended = _ended || tryCatch.HasTerminated();
            return _ended;
        }

      private:
        v8::Isolate *_isolate;
        bool _ended = false;
    };

    // What a thrown value reads as, empty if it has no text. That can run the script's own toString, and `end` is told
    // if the script was stopped in it, which String::Utf8Value would hide.
    inline std::string TextOf(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Value> value, ScriptEnd &end) {
        v8::TryCatch tryCatch(isolate);
        v8::Local<v8::String> text;
        if (value.IsEmpty() || !value->ToString(context).ToLocal(&text)) {
            static_cast<void>(end.Caught(tryCatch));
            return {};
        }
        const v8::String::Utf8Value utf8(isolate, text);
        return *utf8 != nullptr ? std::string(*utf8, utf8.length()) : std::string();
    }

    // Formats a V8 exception with stack trace for better error messages. `end`: the caller's, if it has one.
    inline std::string FormatV8Exception(v8::Isolate *isolate, v8::TryCatch &tryCatch, const char *fallbackMessage, ScriptEnd *end = nullptr) {
        // Ended from outside (process.exit(), a limit): there is no exception to read.
        if (tryCatch.HasTerminated()) {
            return "the script was stopped before it finished";
        }
        ScriptEnd ownEnd(isolate);
        ScriptEnd &scriptEnd = end != nullptr ? *end : ownEnd;

        v8::Local<v8::Context> context = isolate->GetCurrentContext();

        // Try to get the stack trace first (most informative)
        v8::Local<v8::Value> stackTrace;
        if (tryCatch.StackTrace(context).ToLocal(&stackTrace) && stackTrace->IsString()) {
            v8::String::Utf8Value stackStr(isolate, stackTrace);
            if (*stackStr && strlen(*stackStr) > 0) {
                return *stackStr;
            }
        }

        // Fall back to exception message with manual location info
        std::string result = TextOf(isolate, context, tryCatch.Exception(), scriptEnd);
        if (result.empty()) {
            result = fallbackMessage;
        }

        // Try to add location information from the message
        v8::Local<v8::Message> message = tryCatch.Message();
        if (!message.IsEmpty()) {
            v8::Local<v8::Value> resourceName = message->GetScriptResourceName();
            if (!resourceName.IsEmpty() && !resourceName->IsUndefined()) {
                v8::String::Utf8Value resourceNameStr(isolate, resourceName);
                if (*resourceNameStr) {
                    int lineNumber  = message->GetLineNumber(context).FromMaybe(-1);
                    int startColumn = message->GetStartColumn(context).FromMaybe(-1);

                    result += "\n    at ";
                    result += *resourceNameStr;
                    if (lineNumber >= 0) {
                        result += ":" + std::to_string(lineNumber);
                        if (startColumn >= 0) {
                            result += ":" + std::to_string(startColumn + 1);
                        }
                    }
                }
            }
        }

        return result;
    }

    // Throws a TypeError into the running script; a builtin returns right after.
    inline void ThrowTypeError(v8::Isolate *isolate, const char *message) {
        isolate->ThrowException(v8::Exception::TypeError(v8::String::NewFromUtf8(isolate, message).ToLocalChecked()));
    }

    inline void ThrowError(v8::Isolate *isolate, const char *message) {
        isolate->ThrowException(v8::Exception::Error(v8::String::NewFromUtf8(isolate, message).ToLocalChecked()));
    }

    // A string's UTF-8 into `out`, replacing its contents. One-byte ASCII is read in place; a string of at
    // most 4096 units skips the length pass. Lone surrogates are replaced, as String::Utf8Value does, unless
    // `flags` says otherwise (v8pp's conversion keeps them, for one).
    inline void WriteUtf8(v8::Isolate *isolate, v8::Local<v8::String> string, std::string &out, int flags = v8::String::WriteFlags::kReplaceInvalidUtf8) {
        constexpr size_t kSmallString = 4096;
        const size_t length           = static_cast<size_t>(string->Length());
        if (length == 0) {
            out.clear();
            return;
        }
        if (string->IsOneByte()) {
            // Latin-1, which is UTF-8 only where it is ASCII. The view is not kept: it forbids a collection while it lives.
            const v8::String::ValueView view(isolate, string);
            if (view.is_one_byte()) {
                const uint8_t *bytes = view.data8();
                uint8_t seen         = 0;
                for (size_t i = 0; i < length; ++i) {
                    seen |= bytes[i];
                }
                if (seen < 0x80U) {
                    out.assign(reinterpret_cast<const char *>(bytes), length);
                    return;
                }
            }
        }
        // A UTF-16 unit is at most three bytes of UTF-8.
        constexpr size_t kInlineUnits = 80;
        if (length <= kInlineUnits) {
            // Written here first, so a short string still fits std::string's own storage. Kept small: the copy that
            // calls this recurses.
            char buffer[kInlineUnits * 3];
            out.assign(buffer, string->WriteUtf8V2(isolate, buffer, sizeof(buffer), flags));
            return;
        }
        if (length <= kSmallString) {
            out.resize_and_overwrite(length * 3, [&](char *data, size_t capacity) {
                return string->WriteUtf8V2(isolate, data, capacity, flags);
            });
            return;
        }
        const size_t size = string->Utf8LengthV2(isolate);
        out.resize(size);
        string->WriteUtf8V2(isolate, out.data(), size, flags);
    }

    // Any value as UTF-8 text, the way String(value) would read; empty when even that throws.
    inline std::string ToUtf8(v8::Isolate *isolate, v8::Local<v8::Value> value) {
        std::string text;
        if (value.IsEmpty()) {
            return text;
        }
        if (value->IsString()) {
            WriteUtf8(isolate, value.As<v8::String>(), text);
            return text;
        }
        v8::HandleScope handleScope(isolate);
        v8::TryCatch tryCatch(isolate);
        v8::Local<v8::String> string;
        if (value->ToString(isolate->GetCurrentContext()).ToLocal(&string)) {
            WriteUtf8(isolate, string, text);
        }
        return text;
    }

} // namespace Framework::Scripting
