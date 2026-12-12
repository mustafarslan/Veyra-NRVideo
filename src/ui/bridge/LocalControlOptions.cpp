// QML bridge: GET /control/options and POST /control/option (docs/LOCAL_CAPTURE_CONTROL.md).
// One table of the picture, frame generation, color, HDR, audio, display and
// capture settings a local tool may change, each through the property setter the
// interface uses. What is not in the table cannot be reached: no credentials,
// file paths, exports, windows or the control switch itself.
#include "../QmlPlayerBridge_p.h"
#include "veyra/engine/PreviewView.h"
#include "veyra/sink/AudioGain.h"
#include "veyra/ui/PlaybackServer.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QMetaProperty>

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <limits>
#include <optional>

namespace veyra::ui {
namespace {
struct Option {
    const char* name;               // the bridge property
    const char* group;
    double low = 0, high = 0;       // limits of a number
    const char* choices = nullptr;  // the property that lists what can be chosen
    bool reconnect = false;         // takes effect when the capture card is connected again
};
constexpr Option kOptions[] = {
    {"antiAliasEnabled", "sharpness"},
    {"nrHoldStrength", "sharpness", 0, 1},
    {"nrHoldTolerance", "sharpness", 0, 1},
    {"videoDenoiseEnabled", "sharpness"},
    {"smartSr", "sr"},
    {"srTargetIndex", "sr", 1, 6},
    {"srTargetFollowDisplay", "sr"},
    {"srOutput", "sr", 0, 6},
    {"srPrescale", "sr", 0, 190},
    {"dualSrEnabled", "sr"},
    {"dualSrTargetIndex", "sr", 1, 6},
    {"dualSrQuality", "sr", 0, 28},
    {"dlssSrModel", "sr", 0, 2},
    {"vsrStrength", "sr", 0, 100},
    {"nisSharpness", "sr", 0, 100},
    {"fsrSrSharpness", "sr", 0, 100},
    {"fsrSrVersion", "sr", 0, 2},
    {"srMotionSource", "sr", 0, 1},
    {"nrReuseMode", "nr", 0, 4},
    {"nrMotionSource", "nr", 0, 1},
    {"lowLatency", "nr"},
    {"fgSmooth", "fg"},
    {"fgAdaptive", "fg"},
    {"fgStrict", "fg"},
    {"fgAntiFlicker", "fg"},
    {"edgeAegis", "fg"},
    {"edgeRepair", "fg"},
    {"pacingRepair", "fg"},
    {"dlssgLite", "fg"},
    {"vfgAutoRegulate", "fg"},
    {"vfgPerfOptimized", "fg"},
    {"vfgFlowResolution", "fg", 540, 1080},
    {"vfgHighFlowResolution", "fg", 384, 540},
    {"fgMotionSource", "fg", 0, 1},
    {"flowQuality", "fg", 0, 2},
    {"nvidiaFlowGrid", "fg", 1, 4},
    {"hudProtect", "fg", 0, 2},
    {"hudLock", "fg"},
    {"dynamicHud", "fg"},
    {"hudAllEffects", "fg"},
    {"subtitleHold", "fg"},
    {"colorEnabled", "color"},
    {"videoHdr", "hdr"},
    {"hdrOutputMode", "hdr", 0, 1},
    {"hdrCurve", "hdr"},
    {"hdrCurveStrength", "hdr", 0, 200},
    {"hdrDisplayPeakNits", "hdr", 0, 10000},
    {"hdrMetadataEnabled", "hdr"},
    {"volume", "audio", 0, sink::kMaxAudioGain},
    {"muted", "audio"},
    {"audioSyncMode", "audio", 0, 2},
    {"audioOffsetMs", "audio", -250, 250},
    {"displaySync", "display", 0, 2},
    {"variableRefresh", "display"},
    {"outputRateMode", "display", 0, 2},
    {"outputCustomFps", "display", 1, 1000},
    {"fgLowQueue", "display"},
    {"nvidiaLowLatency", "display", 0, 1},
    {"latencyProfile", "display", 0, 2},
    {"aspectMode", "display", 0, engine::PreviewView::kAdaptiveWideMode},
    {"adaptivePreservation", "display", 0, 100},
    {"adaptiveZoom", "display", 0, 15},
    {"captureColorSpace", "capture", 0, 3, nullptr, true},
    {"captureColorRange", "capture", 0, 2, nullptr, true},
    {"captureForceSdr", "capture"},
    {"captureFlipVertical", "capture"},
    {"captureResolutionId", "capture", 0, 0, "captureResolutionOptions", true},
    {"captureFrameRateId", "capture", 0, 0, "captureFrameRateOptions", true},
    {"capturePixelId", "capture", 0, 0, "capturePixelOptions", true},
    {"captureRequestedFps", "capture", 0, 1000, nullptr, true},
    {"captureBufferMode", "capture", 0, 2, nullptr, true},
    {"captureAudioChoice", "capture", 0, 0, "captureAudioInputs", true},
    {"captureAudioChannels", "capture", 0, 0, "captureAudioLayouts", true},
    {"captureAudioIngress", "capture", 0, 2, nullptr, true},
};
constexpr QLatin1String colorPrefix("color."), audioOutput("audioOutput"), contentRateKey("contentRate");
constexpr int automaticCaptureAudio = std::numeric_limits<int>::min();  // 自动 in captureAudioInputs()

// 0.35f as 0.35; everything else as it is.
QJsonValue json(const QVariant& value) {
    if (value.typeId() == QMetaType::Double || value.typeId() == QMetaType::Float) return std::round(value.toDouble() * 1e4) / 1e4;
    return QJsonValue::fromVariant(value);
}
const char* typeName(const QVariant& value) {
    switch (value.typeId()) {
    case QMetaType::Bool: return "bool";
    case QMetaType::Int: return "int";
    case QMetaType::QString: return "string";
    default: return "number";
    }
}
// setProperty on another name would add a dynamic property and change nothing.
bool writable(const QObject& bridge, const char* name) {
    const int index = bridge.metaObject()->indexOfProperty(name);
    return index >= 0 && bridge.metaObject()->property(index).isWritable();
}
bool takes(const QVariantList& choices, const QString& value) {
    return std::any_of(choices.begin(), choices.end(), [&](const QVariant& entry) {
        const auto choice = entry.toMap();
        return choice.value("id").toString() == value && !choice.value("disabled").toBool() && !choice.value("missing").toBool();
    });
}
// `value` as the type of `current`, or nothing when it does not fit it.
std::optional<QVariant> fitted(const QJsonValue& value, const QVariant& current, const QVariantList* choices, double low, double high) {
    switch (current.typeId()) {
    case QMetaType::Bool: return value.isBool() ? std::optional<QVariant>(value.toBool()) : std::nullopt;
    case QMetaType::QString: if (!value.isString()) return std::nullopt; break;
    default:
        if (!value.isDouble() || !std::isfinite(value.toDouble())) return std::nullopt;
        if (current.typeId() == QMetaType::Int && (std::trunc(value.toDouble()) != value.toDouble() || value.toDouble() < -2147483648.0 || value.toDouble() > 2147483647.0)) return std::nullopt;
    }
    QVariant result = current.typeId() == QMetaType::QString ? QVariant(value.toString())
                      : current.typeId() == QMetaType::Int ? QVariant(int(value.toDouble())) : QVariant(value.toDouble());
    if (result == current) return result;  // also a saved device that is not connected now
    if (choices ? !takes(*choices, result.toString()) : value.toDouble() < low || value.toDouble() > high) return std::nullopt;
    return result;
}
}  // namespace

QJsonObject QmlPlayerBridge::localControlOptions() {
    refreshAudioDevices();  // otherwise read only when the audio dialog opens
    QJsonArray items;
    const auto add = [&](const QString& name, const char* group, const QVariant& value, const QVariantList* choices, double low, double high, bool reconnect) {
        QJsonObject item{{"name", name}, {"group", QLatin1String(group)}, {"type", QLatin1String(typeName(value))}, {"value", json(value)}, {"reconnect", reconnect}};
        if (choices) {
            QJsonArray list;
            for (const auto& entry : *choices) {
                const auto choice = entry.toMap();
                if (takes(*choices, choice.value("id").toString()))
                    list.append(QJsonObject{{"id", value.typeId() == QMetaType::Int ? QJsonValue(choice.value("id").toInt()) : QJsonValue(choice.value("id").toString())},
                                            {"label", choice.value("label").toString()}});
            }
            item.insert("choices", list);
        } else if (value.typeId() != QMetaType::Bool) {
            item.insert("min", low);
            item.insert("max", high);
        }
        items.append(item);
    };
    for (const auto& option : kOptions) {
        if (!writable(*this, option.name)) continue;
        const auto list = option.choices ? property(option.choices).toList() : QVariantList{};
        add(QLatin1String(option.name), option.group, property(option.name), option.choices ? &list : nullptr, option.low, option.high, option.reconnect);
    }
    for (const auto& entry : colourParameters()) {
        const auto parameter = entry.toMap();
        const auto name = parameter.value("name").toString();
        add(colorPrefix + name, "color", colourParameter(name), nullptr, parameter.value("min").toDouble(), parameter.value("max").toDouble(), false);
    }
    const auto outputs = audioDevices();
    add(audioOutput, "audio", impl_->prefString("audioDevice"), &outputs, 0, 0, false);
    // What the interface says beside these settings, in its language; empty when it says nothing.
    return {{"items", items},
            {"status", QJsonObject{{"smartSr", smartSrStatus()}, {"sr", srStageNote()}, {"audioOutput", audioOutputStatus()}, {"capture", captureStatus()}}}};
}

// Called by dispatchControlCommand, which collects the notices a setter shows.
ControlReply QmlPlayerBridge::setLocalControlOption(const QString& name, const QJsonValue& value) {
    const auto* option = std::find_if(std::begin(kOptions), std::end(kOptions), [&](const Option& o) { return name == QLatin1String(o.name) && writable(*this, o.name); });
    const QString color = name.startsWith(colorPrefix) ? name.mid(colorPrefix.size()) : QString();
    const bool output = name == audioOutput;
    double low = 0, high = 0;
    QVariantList choices;
    if (option != std::end(kOptions)) {
        low = option->low; high = option->high;
        if (option->choices) choices = property(option->choices).toList();
    } else if (output) {
        refreshAudioDevices();
        choices = audioDevices();
    } else {
        const auto all = colourParameters();
        const auto found = std::find_if(all.begin(), all.end(), [&](const QVariant& p) { return p.toMap().value("name").toString() == color; });
        if (color.isEmpty() || found == all.end()) return {CaptureControlResult::Invalid, QStringLiteral("unknown option")};
        low = found->toMap().value("min").toDouble(); high = found->toMap().value("max").toDouble();
    }
    const bool listed = output || (option != std::end(kOptions) && option->choices);
    const auto current = [&]() -> QVariant {
        return output ? QVariant(impl_->prefString("audioDevice")) : color.isEmpty() ? property(option->name) : QVariant(colourParameter(color));
    };
    const auto target = fitted(value, current(), listed ? &choices : nullptr, low, high);
    if (!target) return {CaptureControlResult::Invalid, QStringLiteral("the value does not fit this option")};
    // Every value, so that the reply can name what this one moved: smooth FG sets the
    // content rate, a capture resolution clears the pixel format.
    const auto all = [&] {
        QJsonObject values{{contentRateKey, contentRate()}, {audioOutput, impl_->prefString("audioDevice")}};
        for (const auto& o : kOptions)
            if (writable(*this, o.name)) values.insert(QLatin1String(o.name), json(property(o.name)));
        for (const auto& entry : colourParameters()) {
            const auto parameter = entry.toMap().value("name").toString();
            values.insert(colorPrefix + parameter, json(colourParameter(parameter)));
        }
        return values;
    };
    const auto before = all();
    const auto reply = [&](CaptureControlResult result, const QString& message = {}) {
        const auto after = all();
        QJsonObject changed{{name, after.value(name)}};
        for (auto it = after.begin(); it != after.end(); ++it)
            if (it.value() != before.value(it.key())) changed.insert(it.key(), it.value());
        return ControlReply{result, message, changed};
    };
    const auto wanted = json(*target);
    // Following the display would set the target back: choosing one ends it, as in the interface.
    const bool unfollow = name == QLatin1String("srTargetIndex") && srTargetFollowDisplay();
    if (!unfollow && wanted == before.value(name)) return reply(CaptureControlResult::Unchanged);
    // What the interface greys out. The first two can always be switched off; the third is greyed out both ways.
    if (name == QLatin1String("dlssgLite") && target->toBool() && !dlssgLiteAvailable()) return reply(CaptureControlResult::Refused, dlssgLiteHint());
    if (name == QLatin1String("variableRefresh") && target->toBool() && vrrState() < 2) return reply(CaptureControlResult::Refused, vrrHint());
    if (name == QLatin1String("vfgPerfOptimized") && (vfgPerfOptimizedLocked() || !vfgPerfOptimizedAvailable())) return reply(CaptureControlResult::Refused);
    // These backends estimate motion themselves; the setter would store a value nobody sees.
    if (name == QLatin1String("fgMotionSource") && !engine::motionUsesFlow(engine::MotionSource::OpticalFlow, settings().frameGenerationBackend))
        return reply(CaptureControlResult::Refused);
    if (unfollow) {
        setSrTargetFollowDisplay(false);
        if (srTargetFollowDisplay()) return reply(CaptureControlResult::Refused);
    }
    if (output) setPreference(QStringLiteral("audioDevice"), *target);
    else if (color.isEmpty()) setProperty(option->name, *target);
    else setColourParameter(color, target->toDouble());
    // A setter may settle on a nearby value; the reply has the one in effect. 自动 settles on
    // the input it found, which can be the one already in use.
    const auto now = json(current());
    const bool automatic = name == QLatin1String("captureAudioChoice") && target->toInt() == automaticCaptureAudio;
    if (now == before.value(name) && now != wanted) {
        if (!automatic) return reply(CaptureControlResult::Refused);
        auto result = reply(CaptureControlResult::Unchanged);
        if (result.settings.size() > 1) result.result = CaptureControlResult::Accepted;
        return result;
    }
    veyra::log::info("local-control", std::format("option {}", name.toStdString()));
    return reply(CaptureControlResult::Accepted);
}
}  // namespace veyra::ui
