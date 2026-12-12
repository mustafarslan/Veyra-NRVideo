// Local control API at the bridge: what each command does to a
// real bridge (no source open), the extended /control/state, the presets list,
// control.json (owner-only, written on enable, removed on disable, on teardown
// and when stale) and the start-up preference. HTTP framing and schema are
// covered by veyra_local_control_server_tests.
// usage: veyra_local_control_bridge_tests <absolute scratch dir that does not exist>
// The program runs itself once more from a copy in the scratch directory, beside
// empty files named like the FG and SR runtimes: availability looks only at their
// presence, so backend and SR changes can be accepted there. Nothing is loaded.
#include "../../src/ui/QmlPlayerBridge_p.h"
#include "veyra/ui/PlaybackServer.h"

#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QSignalSpy>
#include <QTcpSocket>
#include <QTimer>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <memory>

#include <windows.h>
#include <aclapi.h>
#include <sddl.h>

namespace {
int assertions = 0, failures = 0;
void check(bool ok, const char* label) {
    ++assertions;
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", label);
    if (!ok) ++failures;
}
QString lastNotice(QSignalSpy& spy) { return spy.isEmpty() ? QString() : spy.last().at(0).toString(); }
void pump(int ms) { QEventLoop loop; QTimer::singleShot(ms, &loop, &QEventLoop::quit); loop.exec(); }

QJsonObject readJson(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
}
bool writeFile(const QString& path, const QByteArray& bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(bytes) == bytes.size();
}

// Owner is this user; the DACL is protected and allows only this user and SYSTEM.
bool ownerOnlyFile(const QString& path) {
    PSID owner = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    const auto wide = QDir::toNativeSeparators(path).toStdWString();
    if (GetNamedSecurityInfoW(wide.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner,
                              nullptr, &dacl, nullptr, &sd) != ERROR_SUCCESS)
        return false;
    HANDLE token = nullptr;
    OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token);
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> user(size);
    GetTokenInformation(token, TokenUser, user.data(), size, &size);
    CloseHandle(token);
    const PSID me = reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid;
    PSID system = nullptr;
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    AllocateAndInitializeSid(&nt, 1, SECURITY_LOCAL_SYSTEM_RID, 0, 0, 0, 0, 0, 0, 0, &system);
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    bool ok = owner && EqualSid(owner, me) && dacl && dacl->AceCount == 2 &&
              GetSecurityDescriptorControl(sd, &control, &revision) && (control & SE_DACL_PROTECTED);
    for (DWORD i = 0; ok && i < dacl->AceCount; ++i) {
        void* ace = nullptr;
        ok = GetAce(dacl, i, &ace) && static_cast<ACE_HEADER*>(ace)->AceType == ACCESS_ALLOWED_ACE_TYPE;
        if (ok) {
            const PSID sid = &static_cast<ACCESS_ALLOWED_ACE*>(ace)->SidStart;
            ok = EqualSid(sid, me) || EqualSid(sid, system);
        }
    }
    FreeSid(system);
    LocalFree(sd);
    return ok;
}

QByteArray http(veyra::ui::PlaybackServer& server, const QByteArray& method, const QByteArray& path, const QByteArray& body = {}) {
    pump(330);  // past the read and write limiters
    QTcpSocket socket; QEventLoop loop; QByteArray reply;
    QByteArray bytes = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(server.serverPort()) +
                       "\r\nAuthorization: Bearer " + server.controlToken() + "\r\n";
    if (!body.isEmpty()) bytes += "Content-Type: application/json; charset=utf-8\r\n";
    bytes += "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body;
    QObject::connect(&socket, &QTcpSocket::connected, &loop, [&] { socket.write(bytes); });
    QObject::connect(&socket, &QTcpSocket::readyRead, &loop, [&] { reply += socket.readAll(); });
    QObject::connect(&socket, &QTcpSocket::disconnected, &loop, &QEventLoop::quit);
    QTimer::singleShot(3000, &loop, &QEventLoop::quit);
    socket.connectToHost("127.0.0.1", server.serverPort());
    loop.exec();
    return reply;
}
QJsonObject replyJson(const QByteArray& reply) { return QJsonDocument::fromJson(reply.mid(reply.indexOf("\r\n\r\n") + 4)).object(); }
}  // namespace

namespace veyra::ui {
struct LocalControlBridgeTest {
    using R = CaptureControlResult;
    static auto& state(QmlPlayerBridge& b) { return *b.impl_; }
    static ControlReply run(QmlPlayerBridge& b, ControlAction action, int value = 0, bool enabled = false, int index = -1,
                            const QString& name = {}) {
        ControlCommand c;
        c.action = action; c.value = value; c.enabled = enabled; c.index = index; c.name = name;
        return b.dispatchControlCommand(c);
    }
    static ControlReply setNr(QmlPlayerBridge& b, int index, const char* key, double number) {
        ControlCommand c;
        c.action = ControlAction::NrLayerSet; c.index = index; c.key = QString::fromLatin1(key); c.number = number;
        return b.dispatchControlCommand(c);
    }
    static void allOff(QmlPlayerBridge& bridge) {
        auto& s = state(bridge);
        for (uint32_t i = 0; i < s.chain.nodeCount; ++i) s.chain.nodes[i].enabled = false;
        s.revalidate(true);
    }

    static void stateKeys(QmlPlayerBridge& bridge) {
        const auto st = bridge.localCaptureControlState();
        bool original = true;
        for (const auto* k : {"recording", "recordingFailed", "replayEnabled", "replaySaving", "screenshotBusy", "screenshotSaved"})
            original &= st.value(QLatin1String(k)).isBool();
        check(original, "state keeps the 6 original boolean keys");
        bool added = true;
        for (const auto* k : {"preset", "fgEnabled", "fgMultiplier", "fgMultiplierChoices", "srEnabled", "nrEnabled", "compareMode",
                              "captureFps", "submitFps", "submitFpsSource"})
            added &= st.contains(QLatin1String(k));
        check(added && st.value("fgEnabled").isBool() && st.value("srEnabled").isBool() && st.value("nrEnabled").isBool() &&
                  st.value("fgMultiplier").isDouble() && st.value("compareMode").isDouble() && st.value("fgMultiplierChoices").isArray(),
              "state adds the enhancement keys with their types");
        bool ints = true;
        for (const auto& v : st.value("fgMultiplierChoices").toArray()) ints &= v.isDouble() && v.toInt() >= 2;
        check(ints, "fgMultiplierChoices are whole numbers from 2X");
        check(st.value("captureFps").isNull() && st.value("submitFps").isNull() && st.value("submitFpsSource").isNull(),
              "with nothing playing, captureFps and submitFps are null, not 0");
    }

    static void savedPaths(QmlPlayerBridge& bridge) {
        const auto st = bridge.localCaptureControlState();
        check(st.value("recordingFinishing").isBool() && !st.value("recordingFinishing").toBool() && st.contains("recordingPath") &&
                  st.value("recordingPath").isNull() && st.contains("screenshotPath") && st.value("screenshotPath").isNull(),
              "with nothing saved, the saved-file paths are null");
        engine::RecordingStatus status;
        status.path = L"C:\\clips\\a.mp4";
        status.saved = 1;
        status.active = true;
        check(savedRecordingPath(status).isNull(), "no recording path while recording");
        status.active = false; status.finishing = true;
        check(savedRecordingPath(status).isNull(), "no recording path while the file is being finished");
        status.finishing = false;
        check(savedRecordingPath(status).toString() == "C:\\clips\\a.mp4", "the recording path once the file is closed");
        status.failed = true;
        check(savedRecordingPath(status).isNull(), "no recording path after a failed recording");
        // Stopped before its first picture: the recorder still names the file before it.
        status.failed = false;
        check(savedRecordingPath(status, 1).isNull(), "a recording that saved nothing does not report an older file");
        status.saved = 2;
        check(savedRecordingPath(status, 1).toString() == "C:\\clips\\a.mp4", "the next saved recording is reported");
    }

    static void metrics(QmlPlayerBridge& bridge) {
        auto& s = state(bridge);
        const auto idle = bridge.localControlMetrics();
        bool present = true;
        for (const auto* k : {"running", "capture", "image", "submitFps", "low1", "realPresented", "generatedPresented", "expired",
                              "skipped", "reduced", "evaluated", "candidates", "sourceAccepted", "mailboxOverwritten", "xessPresented",
                              "processingP95", "stepDown", "budgetLimited", "effectiveMultiplier", "contentFps", "gpu", "scanoutLow1Fps",
                              "applying", "sourceKind", "sourceFps", "displayRefreshHz", "captureDropped", "sampledAtMs"})
            present &= idle.contains(QLatin1String(k));
        check(present, "metrics have every documented key");
        bool unknown = true;
        for (const auto* k : {"submitFps", "low1", "processingP95", "contentFps", "scanoutLow1Fps", "sourceKind", "sourceFps"})
            unknown &= idle.value(QLatin1String(k)).isNull();
        check(unknown && !idle.value("running").toBool(), "with nothing playing, unmeasured values are null, not 0 or -1");
        check(idle.value("realPresented").isDouble() && idle.value("sampledAtMs").toDouble() > 0, "counters and the sample time are numbers");
        const double load = s.gpuUtil.load();
        s.gpuUtil = -1.0;
        check(bridge.localControlMetrics().value("gpu").isNull(), "an unavailable GPU counter is null");
        s.gpuUtil = 0.0;
        check(bridge.localControlMetrics().value("gpu").isDouble(), "a GPU load of 0 is a measurement");
        s.gpuUtil = load;
    }

    static void presets(QmlPlayerBridge& bridge) {
        auto& s = state(bridge);
        QSignalSpy notices(&bridge, &QmlPlayerBridge::notice);
        allOff(bridge);
        const int chainOnly = int(engine::presetContentMask(engine::PresetContent::Chain));
        for (const auto* name : {"LC-1", "LC-2", "LC-3"}) bridge.savePresetAs(QString::fromLatin1(name), chainOnly, false);
        bridge.savePresetAs(QString::fromUtf8("节点预设"), chainOnly, true);
        const auto list = bridge.localControlPresets();
        const auto items = list.value("items").toArray();
        bool names = items.size() == 3;
        for (int i = 0; names && i < items.size(); ++i)
            names = items[i].toObject().value("name").toString() == QStringLiteral("LC-%1").arg(i + 1) &&
                    items[i].toObject().value("label").toString() == QStringLiteral("LC-%1").arg(i + 1) &&
                    items[i].toObject().value("index").isDouble();
        check(names && list.value("mode").toString() == "list", "presets lists only this mode's presets with index, name and label");
        if (items.size() != 3) return;
        const int second = items[1].toObject().value("index").toInt();

        auto reply = run(bridge, ControlAction::PresetSelect, 0, false, second);
        check(reply.result == R::Accepted && s.lastAppliedPresetName == L"LC-2" &&
                  reply.message == QmlPlayerBridge::tr("预设：%1").arg("LC-2"),
              "select by index applies it, with the toast text as message");
        check(bridge.localControlPresets().value("current").toString() == "LC-2" && bridge.localCaptureControlState().value("preset").toString() == "LC-2",
              "current preset shows in presets and state");
        reply = run(bridge, ControlAction::PresetSelect, 0, false, -1, "LC-3");
        check(reply.result == R::Accepted && s.lastAppliedPresetName == L"LC-3", "select by name applies it");
        reply = run(bridge, ControlAction::PresetSelect, 0, false, -1, "LC-3");
        check(reply.result == R::Accepted && s.lastAppliedPresetName == L"LC-3", "selecting the live preset applies it again (a reset, as in the list)");
        reply = run(bridge, ControlAction::PresetSelect, 0, false, -1, QString::fromUtf8("节点预设"));
        check(reply.result == R::Invalid && reply.message == QmlPlayerBridge::tr("当前模式下没有这个预设") && s.lastAppliedPresetName == L"LC-3",
              "a node-mode preset cannot be selected in list mode");
        reply = run(bridge, ControlAction::PresetSelect, 0, false, 99999);
        check(reply.result == R::Invalid, "an index past the end is invalid");
        reply = run(bridge, ControlAction::PresetSelect, 0, false, -1, "lc-3");
        check(reply.result == R::Invalid, "names match exactly (case-sensitive)");
        reply = run(bridge, ControlAction::PresetNext);
        check(reply.result == R::Accepted && s.lastAppliedPresetName == L"LC-1", "next wraps from the last preset to the first");
        reply = run(bridge, ControlAction::PresetPrev);
        check(reply.result == R::Accepted && s.lastAppliedPresetName == L"LC-3", "prev goes back");
        // The presets are left for the HTTP check below.
    }

    static engine::ChainNode* fgNode(QmlPlayerBridge& bridge) {
        auto& c = state(bridge).chain;
        auto* fg = c.firstOf(engine::EffectType::FrameGeneration);
        if (!fg && c.nodeCount < c.nodes.size()) {
            fg = &c.nodes[c.nodeCount++];
            *fg = {};
            fg->type = engine::EffectType::FrameGeneration;
        }
        return fg;
    }

    static void frameGeneration(QmlPlayerBridge& bridge) {
        auto& s = state(bridge);
        QSignalSpy notices(&bridge, &QmlPlayerBridge::notice);
        allOff(bridge);
        if (!fgNode(bridge)) { check(false, "chain has a frame generation node"); return; }
        auto reply = run(bridge, ControlAction::FgMultiplierSet, 1);
        check(reply.result == R::Invalid && reply.message == QmlPlayerBridge::tr("当前补帧后端不提供 %1X").arg(1), "1X is never offered");
        reply = run(bridge, ControlAction::FgMultiplierSet, 16);
        check(reply.result == R::Invalid, "a multiplier the backend does not offer is invalid");
        const int offered = bridge.fgMultiplierChoices().value(0).toMap().value("id").toInt();
        reply = run(bridge, ControlAction::FgMultiplierSet, offered);
        check(reply.result == R::Refused && reply.message == QmlPlayerBridge::tr("补帧未开启") && !bridge.fgEnabled(),
              "setting the multiplier with FG off is refused and never turns FG on");
        reply = run(bridge, ControlAction::FgMultiplierNext);
        check(reply.result == R::Refused && !bridge.fgEnabled(), "multiplier next with FG off is refused");
        reply = run(bridge, ControlAction::FgSet, 0, false);
        check(reply.result == R::Unchanged && reply.message == QmlPlayerBridge::tr("补帧") + " · " + QmlPlayerBridge::tr("已关闭"),
              "fg off when off is unchanged");
        reply = run(bridge, ControlAction::FgSet, 0, true);
        if (reply.result == R::Accepted) {
            check(bridge.fgEnabled(), "fg on applies");
            const int current = int(s.chain.fgMultiplier);
            reply = run(bridge, ControlAction::FgMultiplierSet, current);
            check(reply.result == R::Unchanged, "the live multiplier is unchanged");
        } else {
            // No GPU runtime next to the test exe: the engine refuses FG on, with its reason.
            std::printf("  refusal (fg on): %s\n", reply.message.toUtf8().constData());
            check(reply.result == R::Refused && !reply.message.isEmpty() && !bridge.fgEnabled(),
                  "fg on refused on this machine: 409 with the reason, FG stays off");
        }
        allOff(bridge);
    }

    static void toggles(QmlPlayerBridge& bridge) {
        allOff(bridge);
        auto reply = run(bridge, ControlAction::SrSet, 0, false);
        check(reply.result == R::Unchanged && !bridge.srEnabled(), "sr off when off is unchanged");
        reply = run(bridge, ControlAction::NrSet, 0, false);
        check(reply.result == R::Unchanged && !bridge.nrAnyEnabled(), "nr off when off is unchanged");
        reply = run(bridge, ControlAction::SrSet, 0, true);
        check((reply.result == R::Accepted && bridge.srEnabled()) || (reply.result == R::Refused && !reply.message.isEmpty() && !bridge.srEnabled()),
              "sr on either applies or is refused with the reason");
        allOff(bridge);
        bridge.setCompareMode(0);
        reply = run(bridge, ControlAction::CompareSet, 0);
        check(reply.result == R::Unchanged, "compare off when off is unchanged");
        reply = run(bridge, ControlAction::CompareSet, 2);
        check(reply.result == R::Accepted && bridge.compareMode() == 2 && reply.message.contains(QmlPlayerBridge::tr("分屏")), "compare split applies");
        reply = run(bridge, ControlAction::CompareToggle);
        check(reply.result == R::Accepted && bridge.compareMode() == 0, "compare toggle turns it off");
        reply = run(bridge, ControlAction::CompareToggle);
        check(reply.result == R::Accepted && bridge.compareMode() == 2, "compare toggle brings back the last view");
        bridge.setCompareMode(0);
    }

    static QJsonObject listed(const QJsonArray& items, const char* key, const QJsonValue& value) {
        for (const auto& item : items)
            if (item.toObject().value(QLatin1String(key)) == value) return item.toObject();
        return {};
    }
    // An NR layer (off) at the front of the chain.
    static int nrLayer(QmlPlayerBridge& bridge) {
        auto& s = state(bridge);
        auto& c = s.chain;
        for (uint32_t i = 0; i < c.nodeCount; ++i)
            if (c.nodes[i].type == engine::EffectType::NrEnhance) return int(i);
        for (uint32_t i = c.nodeCount++; i > 0; --i) c.nodes[i] = c.nodes[i - 1];
        c.nodes[0] = {};
        c.nodes[0].type = engine::EffectType::NrEnhance;
        c.nodes[0].enabled = false;
        return s.revalidate(true) ? 0 : -1;
    }

    static void settingsShape(QmlPlayerBridge& bridge) {
        nrLayer(bridge);
        const auto all = bridge.localControlSettings();
        const auto fg = all.value("fg").toObject(), sr = all.value("sr").toObject(), nr = all.value("nr").toObject();
        const auto recording = all.value("recording").toObject();
        check(fg.value("enabled").isBool() && fg.value("multiplier").isDouble() && fg.value("multiplierChoices").isArray() &&
                  fg.value("backend").isString() && fg.value("quality").isDouble() && all.value("contentRate").isDouble() &&
                  sr.value("enabled").isBool() && sr.value("quality").isDouble() && nr.value("enabled").isBool() &&
                  all.value("vfgAutoRegulate").isBool() && all.value("fgSmooth").isBool() && all.value("nodeMode").isBool() &&
                  recording.value("fpsLimit").isDouble() && recording.value("overlays").isBool(),
              "settings have every documented key with its type");
        bool rows = fg.value("backends").toArray().size() == 8 && sr.value("levels").toArray().size() > 8;
        for (const auto& v : fg.value("backends").toArray()) {
            const auto row = v.toObject();
            rows &= row.value("name").isString() && row.value("available").isBool() && row.value("downloadable").isBool() && row.value("reason").isString();
        }
        for (const auto& v : sr.value("levels").toArray()) {
            const auto row = v.toObject();
            rows &= row.value("value").isDouble() && row.value("available").isBool() && row.value("reason").isString();
        }
        check(rows, "backends and SR levels have availability and a reason");
        check(!listed(fg.value("backends").toArray(), "name", fg.value("backend")).isEmpty() &&
                  !listed(sr.value("levels").toArray(), "value", sr.value("quality")).isEmpty(),
              "the current backend and SR level are listed");
        const auto layer = nr.value("layers").toArray().at(0).toObject();
        check(layer.value("index").isDouble() && layer.value("enabled").isBool() && layer.value("intensity").isDouble() &&
                  layer.value("tone").isDouble() && layer.value("structure").isDouble() && layer.value("skin").toDouble() == -1,
              "NR layers have their index and the four keys");
    }

    static void backends(QmlPlayerBridge& bridge) {
        auto& s = state(bridge);
        QSignalSpy anr(&bridge, &QmlPlayerBridge::anrDownloadChanged), rife(&bridge, &QmlPlayerBridge::rifeDownloadChanged);
        const auto rows = [&] { return bridge.localControlSettings().value("fg").toObject().value("backends").toArray(); };
        const QString before = bridge.fgBackendName();
        auto reply = run(bridge, ControlAction::FgBackendSet, 0, false, -1, before);
        check(reply.result == R::Unchanged && reply.settings.value("fg").toObject().value("backend").toString() == before,
              "the current backend is unchanged, with the settings in the reply");
        for (const auto* name : {"amdvfg", "VFG", "none"}) {
            reply = run(bridge, ControlAction::FgBackendSet, 0, false, -1, QString::fromLatin1(name));
            check(reply.result == R::Invalid && bridge.fgBackendName() == before, "a name that is not listed is invalid");
        }
        bool refused = true;
        int downloads = 0;
        for (const auto& v : rows()) {
            const auto row = v.toObject();
            if (row.value("available").toBool() || row.value("name").toString() == before) continue;
            downloads += row.value("downloadable").toBool();
            reply = run(bridge, ControlAction::FgBackendSet, 0, false, -1, row.value("name").toString());
            refused &= reply.result == R::Refused && !reply.message.isEmpty() && bridge.fgBackendName() == before &&
                       (row.value("downloadable").toBool() || reply.message == row.value("reason").toString());
        }
        check(refused, "a backend that is not available is refused with the reason and the old one stays");
        std::printf("  downloadable backends tried: %d\n", downloads);
        check(!s.anrInstaller && !s.rifeInstaller && anr.isEmpty() && rife.isEmpty(), "a downloadable backend starts no download");
    }

    static void details(QmlPlayerBridge& bridge) {
        allOff(bridge);
        const auto now = [&] { return bridge.localControlSettings(); };
        auto reply = run(bridge, ControlAction::FgQualitySet, 1);
        reply = run(bridge, ControlAction::FgQualitySet, 2);  // 1 and 2 exist on every card
        check(reply.result == R::Accepted && bridge.vfgQuality() == 2 && reply.settings.value("fg").toObject().value("quality").toInt() == 2,
              "fg quality applies and the reply has it");
        check(run(bridge, ControlAction::FgQualitySet, 2).result == R::Unchanged, "the same fg quality is unchanged");

        run(bridge, ControlAction::ContentRateSet, 0);
        reply = run(bridge, ControlAction::ContentRateSet, 6);
        check(reply.result == R::Accepted && now().value("contentRate").toInt() == 6 && reply.settings == now(), "content rate applies");
        check(run(bridge, ControlAction::ContentRateSet, 6).result == R::Unchanged, "the same content rate is unchanged");
        reply = run(bridge, ControlAction::ContentRateSet, 3);
        check(reply.result == R::Accepted && reply.settings.value("contentRate").toInt() == 1, "a retired content rate becomes automatic");
        check(run(bridge, ControlAction::ContentRateSet, 4).result == R::Unchanged, "another retired content rate is then unchanged");
        bridge.setFgSmooth(true);
        check(now().value("fgSmooth").toBool() && now().value("contentRate").toInt() == 5, "smooth FG is on with 60 to 30");
        reply = run(bridge, ControlAction::ContentRateSet, 0);
        check(reply.result == R::Accepted && !reply.settings.value("fgSmooth").toBool(true), "the reply shows that the content rate cleared smooth FG");

        const int level = now().value("sr").toObject().value("quality").toInt();
        check(run(bridge, ControlAction::SrQualitySet, level).result == R::Unchanged, "the current SR level is unchanged");
        for (const int gap : {7, 22, 29}) check(run(bridge, ControlAction::SrQualitySet, gap).result == R::Invalid, "an SR level that does not exist is invalid");
        bool levels = true;
        for (const auto& v : now().value("sr").toObject().value("levels").toArray()) {
            const auto row = v.toObject();
            const int value = row.value("value").toInt(), before = now().value("sr").toObject().value("quality").toInt();
            if (value == before) continue;
            reply = run(bridge, ControlAction::SrQualitySet, value);
            const int after = now().value("sr").toObject().value("quality").toInt();
            levels &= row.value("available").toBool() ? reply.result == R::Accepted && after == value
                                                      : reply.result == R::Refused && after == before && reply.message == row.value("reason").toString();
        }
        check(levels, "each SR level applies if available, else is refused with the reason and the old one stays");

        const int nr = nrLayer(bridge);
        const auto layer = [&] { return listed(now().value("nr").toObject().value("layers").toArray(), "index", nr); };
        for (const auto* key : {"intensity", "tone", "structure", "skin"}) {
            reply = setNr(bridge, nr, key, 0.35);
            check(reply.result == R::Accepted && std::abs(layer().value(QLatin1String(key)).toDouble() - 0.35) < 1e-6 && reply.settings == now(),
                  "an NR layer value applies");
            check(setNr(bridge, nr, key, 0.35).result == R::Unchanged, "the same NR value is unchanged");
        }
        check(setNr(bridge, nr, "skin", -1).result == R::Accepted && layer().value("skin").toDouble() == -1, "skin goes back to automatic");
        const auto kept = layer();
        check(setNr(bridge, nr, "intensity", 1.5).result == R::Refused && layer() == kept, "a value the application refuses leaves the old one");
        check(setNr(bridge, nr, "runtime", 3).result == R::Invalid && layer() == kept, "only the four NR keys can be set");
        check(setNr(bridge, 99, "tone", 1).result == R::Invalid, "an index past the chain is invalid");
        check(fgNode(bridge) && setNr(bridge, int(fgNode(bridge) - state(bridge).chain.nodes.data()), "tone", 1).result == R::Invalid,
              "the index of another effect is invalid");
        // A residual layer runs no model: the interface hides these controls.
        auto& node = state(bridge).chain.nodes[size_t(nr)];
        node.nr.residualStack = true;
        check(layer().isEmpty() && setNr(bridge, nr, "tone", 1).result == R::Invalid, "a residual layer is not offered");
        node.nr.residualStack = false;
        setNr(bridge, nr, "intensity", 1); setNr(bridge, nr, "tone", 1); setNr(bridge, nr, "structure", 1);
    }

    static void options(QmlPlayerBridge& bridge) {
        const auto items = [&] { return bridge.localControlOptions().value("items").toArray(); };
        const auto option = [&](const char* name) { return listed(items(), "name", QString::fromLatin1(name)); };
        const auto value = [&](const char* name) { return option(name).value("value"); };
        const auto set = [&](const char* name, const QJsonValue& to) {
            ControlCommand c;
            c.action = ControlAction::OptionSet; c.name = QString::fromLatin1(name); c.option = to;
            return bridge.dispatchControlCommand(c);
        };
        bool shape = items().size() > 70;
        QStringList names, groups;
        for (const auto& v : items()) {
            const auto item = v.toObject();
            const auto type = item.value("type").toString();
            const auto now = item.value("value");
            names << item.value("name").toString(); groups << item.value("group").toString();
            const bool ok = (type == "bool" && now.isBool()) || ((type == "int" || type == "number") && now.isDouble()) || (type == "string" && now.isString());
            if (!ok) std::printf("  option %s has type %s\n", qPrintable(names.last()), qPrintable(type));
            shape &= ok && item.value("reconnect").isBool() && (type != "string" || item.value("choices").isArray());
        }
        check(shape && names.size() == QSet<QString>(names.begin(), names.end()).size(), "each option is listed once with a value of its type");
        for (const auto* group : {"sharpness", "sr", "nr", "fg", "color", "hdr", "audio", "display", "capture"})
            check(groups.contains(QLatin1String(group)), "every group of settings has options");

        // setProperty on a name the bridge does not have would "work" and change nothing.
        bool real = true;
        for (const auto& name : names) {
            if (name.startsWith("color.") || name == "audioOutput") continue;
            const int index = bridge.metaObject()->indexOfProperty(name.toLatin1().constData());
            const bool ok = index >= 0 && bridge.metaObject()->property(index).isWritable();
            if (!ok) std::printf("  option %s is not a writable property\n", qPrintable(name));
            real &= ok;
        }
        check(real, "every option is a writable property of the bridge");

        // Every bool and number option goes to another value and back, or is refused and stays.
        int accepted = 0;
        for (const auto& v : items()) {
            const auto item = v.toObject();
            const auto name = item.value("name").toString().toLatin1();
            const auto type = item.value("type").toString();
            if (type == "string" || item.contains("choices")) continue;
            const auto before = value(name);  // not from the list: an option before this one may have moved it
            const double low = item.value("min").toDouble(), high = item.value("max").toDouble();
            const QJsonValue other = type == "bool" ? QJsonValue(!before.toBool()) : QJsonValue(before.toDouble() == high ? low : high);
            const auto reply = set(name, other);
            const bool honest = reply.result == R::Accepted ? value(name) == reply.settings.value(QLatin1String(name)) && value(name) != before
                                                            : reply.result == R::Refused && !reply.message.isEmpty() && value(name) == before;
            check(honest, ("option " + name + " changes or says why not").constData());
            accepted += reply.result == R::Accepted;
            if (reply.result == R::Accepted) set(name, before);
            check(value(name) == before, ("option " + name + " goes back").constData());
            if (type != "bool") {
                check(set(name, high + 1).result == R::Invalid && set(name, low - 1).result == R::Invalid && value(name) == before,
                      ("option " + name + " has limits").constData());
                check(set(name, true).result == R::Invalid, ("option " + name + " takes only a number").constData());
            } else {
                check(set(name, 1).result == R::Invalid, ("option " + name + " takes only true or false").constData());
            }
            check(set(name, before).result == R::Unchanged, ("option " + name + " unchanged").constData());
        }
        std::printf("  options changed and put back: %d\n", accepted);
        check(accepted > 45, "most options can be changed here");
        linkedOptions(bridge);
        check(set("displaySync", 0.5).result == R::Invalid, "a whole-number option refuses a fraction");
        check(set("audioOutput", "no such device").result == R::Invalid && value("audioOutput").toString().isEmpty(), "only a listed choice is accepted");
        for (const auto* name : {"remotePlayPin", "captureDeviceId", "objectName", "currentPage", "color.nothing", "exportHevc"})
            check(option(name).isEmpty() && set(name, "x").result == R::Invalid, "what is not listed cannot be set");
        check(run(bridge, ControlAction::CaptureReconnect).result == R::Refused, "no capture source: nothing to reconnect");

        // Smart SR runs with a standard RTX Video SR level only.
        const auto before = bridge.settings();
        auto s = before;
        s.videoSrQuality = 14;
        check(state(bridge).commit(s), "a deblur level is set");
        auto reply = set("smartSr", true);
        check(reply.result == R::Refused && !reply.message.isEmpty() && !bridge.smartSr(), "Smart SR is refused with another SR level, with the reason");
        s = bridge.settings();
        s.videoSrQuality = 4;
        check(state(bridge).commit(s) && set("smartSr", true).result == R::Accepted && bridge.smartSr(), "Smart SR switches on with a standard level");
        check(state(bridge).commit(before), "the SR level is put back");
    }

    // Options that are more than one value going to one setter.
    static void linkedOptions(QmlPlayerBridge& bridge) {
        auto& s = state(bridge);
        const auto option = [&](const char* name) { return listed(bridge.localControlOptions().value("items").toArray(), "name", QString::fromLatin1(name)); };
        const auto set = [&](const char* name, const QJsonValue& to) {
            ControlCommand c;
            c.action = ControlAction::OptionSet; c.name = QString::fromLatin1(name); c.option = to;
            return bridge.dispatchControlCommand(c);
        };
        const auto before = bridge.settings();

        // A fixed SR target ends following the display, which would set it back.
        bridge.setSrTargetFollowDisplay(true);
        const int followed = bridge.srTargetIndex();
        auto reply = set("srTargetIndex", followed);
        check(reply.result == R::Accepted && !bridge.srTargetFollowDisplay() && bridge.srTargetIndex() == followed &&
                  reply.settings.value("srTargetFollowDisplay") == QJsonValue(false),
              "choosing the size the display gave keeps it, and says that following is off");
        bridge.setSrTargetFollowDisplay(true);
        const int other = followed == 1 ? 2 : 1;
        reply = set("srTargetIndex", other);
        bridge.applyDisplaySrTarget();  // what the display timer does
        check(reply.result == R::Accepted && bridge.srTargetIndex() == other, "an SR target stays after the next display check");
        bridge.setSrTargetFollowDisplay(true);
        check(set("srTargetIndex", 9).result == R::Invalid && bridge.srTargetFollowDisplay(), "a refused target leaves following on");
        bridge.setSrTargetFollowDisplay(false);

        // A backend that estimates motion itself ignores the source: nothing is stored behind its back.
        auto e = bridge.settings();
        e.frameGenerationBackend = engine::FrameGenerationBackend::Vfg;
        e.fgMotion = engine::MotionSource::Zero;
        check(s.commit(e), "VFG with zero motion is set");
        reply = set("fgMotionSource", 1);
        check(reply.result == R::Refused && !reply.message.isEmpty() && bridge.settings().fgMotion == engine::MotionSource::Zero,
              "a motion source the backend ignores is refused and not stored");
        check(s.commit(before), "the settings are put back");

        // What another option moves is in the reply.
        run(bridge, ControlAction::ContentRateSet, 0);
        set("fgSmooth", false);
        reply = set("fgSmooth", true);
        const bool moved = bridge.contentRate() != 0;
        std::printf("  smooth FG moved the content rate: %d\n", moved);
        check(reply.result == R::Accepted && reply.settings.value("fgSmooth") == QJsonValue(true) &&
                  reply.settings.contains("contentRate") == moved && (!moved || reply.settings.value("contentRate").toInt() == bridge.contentRate()),
              "a change of the content rate is in the reply");
        set("fgSmooth", false);
        run(bridge, ControlAction::ContentRateSet, 0);
        set("hudAllEffects", false); set("hudLock", false);
        reply = set("hudAllEffects", true);
        check(reply.result == R::Accepted && bridge.property("hudLock").toBool() == reply.settings.value("hudLock").toBool(),
              "an option that switches another one says so");
        set("hudAllEffects", false); set("hudLock", false);
        check(s.commit(before), "the settings are put back again");

        // What the interface greys out cannot be switched on, but always off.
        const int vrr = s.vrrState;
        set("variableRefresh", false);
        s.vrrState = 1;
        reply = set("variableRefresh", true);
        check(reply.result == R::Refused && reply.message == bridge.vrrHint() && !bridge.variableRefresh(), "VRR is refused on a display without it, with the reason");
        s.vrrState = 2;
        check(set("variableRefresh", true).result == R::Accepted, "VRR switches on where the interface allows it");
        s.vrrState = 1;
        check(set("variableRefresh", false).result == R::Accepted && !bridge.variableRefresh(), "VRR can always be switched off");
        s.vrrState = vrr;
        if (!bridge.dlssgLiteAvailable()) {
            reply = set("dlssgLite", true);
            check(reply.result == R::Refused && reply.message == bridge.dlssgLiteHint() && !bridge.dlssgLite(), "DLSS performance mode needs its runtime");
        }

        // The audio outputs are read for the request: nobody opened the audio dialog here.
        s.audioEndpoints.clear();
        const auto outputs = option("audioOutput").value("choices").toArray();
        check(outputs.size() == int(s.audioEndpoints.size()) + 1 && s.audioEndpoints.size() == sink::enumerateRenderEndpoints().size(),
              "every connected audio output is a choice");
        if (outputs.size() > 1) {
            const auto id = outputs[1].toObject().value("id").toString();
            check(set("audioOutput", id).result == R::Accepted, "an audio output can be chosen");
            s.audioEndpoints.clear();
            check(set("audioOutput", "").result == R::Accepted, "the default audio output can be chosen");
            s.audioEndpoints.clear();
            check(set("audioOutput", id).result == R::Accepted, "and the output before it again");
            set("audioOutput", "");
        }
        bridge.setPreference("audioDevice", "unplugged");
        check(set("audioOutput", "unplugged").result == R::Unchanged, "the saved output is accepted while it is not connected");
        bridge.setPreference("audioDevice", "");

        // 自动 has the lowest int as its id.
        source::CaptureDevice card, sound;
        card.name = L"card"; card.path = L"card-path"; card.hasEmbeddedAudio = true;
        const auto video = s.captureVideo; const auto audio = s.captureAudio;
        const auto device = s.captureDevice; const int choice = s.captureAudioChoice; const unsigned channels = s.captureAudioChannels;
        s.captureVideo = {card}; s.captureAudio.clear(); s.captureDevice = card.path;
        const auto inputs = option("captureAudioChoice").value("choices").toArray();
        const int automatic = std::numeric_limits<int>::min();
        bool offered = false;
        for (const auto& entry : inputs) offered |= entry.toObject().value("id").toInt() == automatic;
        std::printf("  automatic capture audio offered: %d\n", offered);
        check(offered, "the automatic capture audio input is offered");
        check(set("captureAudioChoice", automatic).result != R::Invalid, "the automatic capture audio input is accepted");
        check(set("captureAudioChoice", automatic).result == R::Unchanged, "choosing it again changes nothing");
        s.captureVideo = video; s.captureAudio = audio; s.captureDevice = device; s.captureAudioChoice = choice; s.captureAudioChannels = channels;

        s.openingSource = true;
        check(run(bridge, ControlAction::CaptureReconnect).result == R::Busy, "no reconnect while a source is opening");
        s.openingSource = false;
    }

    static bool hasPreset(QmlPlayerBridge& bridge, const QString& name) {
        for (const auto& entry : state(bridge).facade.presets().entries())
            if (QString::fromStdWString(entry.name) == name) return true;
        return false;
    }

    // Saves a backup, changes settings, applies the backup: all of them return.
    static void backupRoundTrip(QmlPlayerBridge& bridge, const QString& name, int multiplier, int otherMultiplier) {
        auto& s = state(bridge);
        const int nr = nrLayer(bridge);
        // The multiplier kept while FG is off travels too; with FG on it is the live one.
        const auto setMultiplier = [&](int value) {
            if (bridge.fgEnabled()) run(bridge, ControlAction::FgMultiplierSet, value);
            else { s.chain.fgMultiplier = uint32_t(value); s.revalidate(true); }
        };
        setMultiplier(multiplier);
        run(bridge, ControlAction::SrQualitySet, 24);  // both SR levels exist beside the runtime files
        run(bridge, ControlAction::FgQualitySet, 2);
        run(bridge, ControlAction::ContentRateSet, 6);
        setNr(bridge, nr, "intensity", 0.7);
        setNr(bridge, nr, "skin", 1.2);
        const auto before = bridge.localControlSettings();
        const auto chain = s.chain;
        check(int(chain.fgMultiplier) == multiplier && before.value("contentRate").toInt() == 6, "the settings to back up are in place");
        auto reply = run(bridge, ControlAction::PresetSave, 0, false, -1, name);
        check(reply.result == R::Accepted && hasPreset(bridge, name) && bridge.localControlSettings() == before, "a backup preset is saved and changes nothing");
        setMultiplier(otherMultiplier);
        const bool srChanged = run(bridge, ControlAction::SrQualitySet, 5).result == R::Accepted;
        std::printf("  SR level changed before the restore: %d\n", srChanged);
        run(bridge, ControlAction::FgQualitySet, 1);
        run(bridge, ControlAction::ContentRateSet, 0);
        setNr(bridge, nr, "intensity", 0.2);
        setNr(bridge, nr, "skin", -1);
        const auto changed = bridge.localControlSettings();
        check(int(s.chain.fgMultiplier) == otherMultiplier && changed.value("contentRate").toInt() == 0 && bridge.vfgQuality() == 1 &&
                  changed.value("nr") != before.value("nr"),
              "the settings are changed");
        reply = run(bridge, ControlAction::PresetSave, 0, false, -1, name);
        check(reply.result == R::Refused && !reply.message.isEmpty(), "saving onto an existing name is refused");
        reply = run(bridge, ControlAction::PresetSelect, 0, false, -1, name);
        check(reply.result == R::Accepted && bridge.localControlSettings() == before && s.chain == chain,
              "applying the backup brings every setting back, so the refused save did not overwrite it");
    }

    static void backups(QmlPlayerBridge& bridge) {
        allOff(bridge);
        const auto count = [&] { return state(bridge).facade.presets().entries().size(); };
        backupRoundTrip(bridge, "api-backup first", 3, 2);
        const auto before = count();
        // The bridge refuses these on its own, whatever the server let through.
        for (const auto* name : {"LC-1", "LC-2", "api-backup ", "api-backup", ""}) {
            check(run(bridge, ControlAction::PresetDelete, 0, false, -1, QString::fromLatin1(name)).result == R::Invalid &&
                      run(bridge, ControlAction::PresetSave, 0, false, -1, QString::fromLatin1(name)).result == R::Invalid && count() == before,
                  "a preset without the backup prefix can be neither deleted nor saved");
        }
        check(hasPreset(bridge, "LC-1") && hasPreset(bridge, "LC-2"), "the user's presets are still there");
        check(run(bridge, ControlAction::PresetDelete, 0, false, -1, "api-backup none").result == R::Invalid && count() == before,
              "a backup that does not exist is invalid");
        check(run(bridge, ControlAction::PresetDelete, 0, false, -1, "api-backup first").result == R::Accepted &&
                  !hasPreset(bridge, "api-backup first") && count() == before - 1,
              "a backup is deleted, and only that one");
        check(run(bridge, ControlAction::PresetSave, 0, false, -1, "api-backup earlier run").result == R::Accepted, "a backup is left for the next run");

        // Node mode has presets of its own; a backup is saved and found there too.
        bridge.setNodeMode(1);
        check(bridge.localControlSettings().value("nodeMode").toBool(), "node mode is on");
        check(run(bridge, ControlAction::PresetSave, 0, false, -1, "api-backup node").result == R::Accepted, "a backup is saved in node mode");
        const auto saved = bridge.localControlSettings();
        check(run(bridge, ControlAction::FgQualitySet, bridge.vfgQuality() == 1 ? 2 : 1).result == R::Accepted &&
                  run(bridge, ControlAction::ContentRateSet, bridge.contentRate() == 6 ? 0 : 6).result == R::Accepted &&
                  bridge.localControlSettings() != saved,
              "fg quality and content rate apply in node mode");
        check(run(bridge, ControlAction::PresetSelect, 0, false, -1, "api-backup node").result == R::Accepted && bridge.localControlSettings() == saved,
              "and the backup brings them back");
        bridge.setNodeMode(0);
        check(run(bridge, ControlAction::PresetDelete, 0, false, -1, "api-backup node").result == R::Accepted && !hasPreset(bridge, "api-backup node"),
              "a backup of the other mode can be deleted");
    }

    static void earlierBackup(QmlPlayerBridge& bridge) {
        check(hasPreset(bridge, "api-backup earlier run"), "a backup survives a restart");
        check(run(bridge, ControlAction::PresetDelete, 0, false, -1, "api-backup earlier run").result == R::Accepted &&
                  !hasPreset(bridge, "api-backup earlier run") && hasPreset(bridge, "LC-1"),
              "a backup from an earlier run can be deleted");
    }

    // In the copy beside runtime files: changes that need an available backend.
    static void withRuntimes(QmlPlayerBridge& bridge) {
        const auto fg = [&] { return bridge.localControlSettings().value("fg").toObject(); };
        const auto rows = fg().value("backends").toArray();
        if (!listed(rows, "name", "anr").value("available").toBool() || !listed(rows, "name", "fsr3").value("available").toBool()) {
            std::printf("  skipped: no graphics card that runs these backends\n");
            return;
        }
        fgNode(bridge);
        allOff(bridge);
        run(bridge, ControlAction::FgBackendSet, 0, false, -1, "anr");
        check(fg().value("backend").toString() == "anr", "an available backend applies");
        check(run(bridge, ControlAction::FgSet, 0, true).result == R::Accepted, "fg on applies");
        check(run(bridge, ControlAction::FgMultiplierSet, 4).result == R::Accepted && fg().value("multiplier").toInt() == 4, "4X applies");
        const auto reply = run(bridge, ControlAction::FgBackendSet, 0, false, -1, "fsr3");
        const auto effective = reply.settings.value("fg").toObject();
        check(reply.result == R::Accepted && effective.value("backend").toString() == "fsr3" && effective.value("multiplier").toInt() == 2 &&
                  effective.value("multiplierChoices").toArray() == QJsonArray{2},
              "a backend change that lowers the multiplier says so in its reply");
        check(reply.message == QmlPlayerBridge::tr("所选补帧后端的倍率已调整为 %1X").arg(2), "with the application's notice");
        details(bridge);
        run(bridge, ControlAction::FgBackendSet, 0, false, -1, "anr");
        check(run(bridge, ControlAction::FgSet, 0, true).result == R::Accepted, "fg on for the backup");
        backupRoundTrip(bridge, "api-backup fg on", 4, 3);
        check(bridge.fgEnabled() && bridge.fgMultiplier() == 4, "the live multiplier is back");
        // A backend change after the backup also goes back, with its multiplier.
        run(bridge, ControlAction::FgBackendSet, 0, false, -1, "fsr3");
        check(bridge.fgMultiplier() == 2, "the other backend lowered the multiplier");
        check(run(bridge, ControlAction::PresetSelect, 0, false, -1, "api-backup fg on").result == R::Accepted &&
                  bridge.fgBackendName() == "anr" && bridge.fgMultiplier() == 4,
              "the backup brings the backend and its multiplier back");
        allOff(bridge);
    }

    static void overHttp(QmlPlayerBridge& bridge, PlaybackServer& server) {
        check(server.setControlEnabled(true), "control enabled for the HTTP checks");
        auto reply = http(server, "GET", "/control/state");
        const auto st = replyJson(reply);
        check(reply.startsWith("HTTP/1.1 200 ") && st.value("ok").toBool() && st.contains("recording") && st.contains("fgMultiplierChoices"),
              "GET /control/state through the bridge has old and new keys");
        reply = http(server, "GET", "/control/presets");
        check(reply.startsWith("HTTP/1.1 200 ") && replyJson(reply).value("items").toArray().size() == 3, "GET /control/presets through the bridge");
        reply = http(server, "GET", "/control/metrics");
        check(reply.startsWith("HTTP/1.1 200 ") && replyJson(reply).contains("effectiveMultiplier"), "GET /control/metrics through the bridge");
        reply = http(server, "GET", "/control/settings");
        check(reply.startsWith("HTTP/1.1 200 ") && replyJson(reply).value("fg").toObject().contains("backends"), "GET /control/settings through the bridge");
        const int rate = bridge.contentRate() == 6 ? 0 : 6;
        reply = http(server, "POST", "/control/content-rate", "{\"value\":" + QByteArray::number(rate) + "}");
        check(reply.startsWith("HTTP/1.1 202 ") && replyJson(reply).value("settings").toObject().value("contentRate").toInt() == rate,
              "POST /control/content-rate replies with the settings in effect");
        reply = http(server, "POST", "/control/fg/backend", R"({"name":"none"})");
        check(reply.startsWith("HTTP/1.1 400 ") && replyJson(reply).value("error").toString() == "invalid", "an unknown backend is 400");
        reply = http(server, "POST", "/control/preset/save", R"({"name":"api-backup http"})");
        check(reply.startsWith("HTTP/1.1 202 ") && hasPreset(bridge, "api-backup http"), "POST /control/preset/save");
        reply = http(server, "POST", "/control/preset/save", R"({"name":"api-backup http"})");
        check(reply.startsWith("HTTP/1.1 409 ") && replyJson(reply).value("error").toString() == "refused" &&
                  !replyJson(reply).value("message").toString().isEmpty(),
              "saving onto an existing backup is 409 with the reason");
        reply = http(server, "POST", "/control/preset/delete", R"({"name":"LC-1"})");
        check(reply.startsWith("HTTP/1.1 400 ") && hasPreset(bridge, "LC-1"), "deleting a user's preset is 400");
        reply = http(server, "POST", "/control/preset/delete", R"({"name":"api-backup http"})");
        check(reply.startsWith("HTTP/1.1 202 ") && !hasPreset(bridge, "api-backup http"), "POST /control/preset/delete");
        reply = http(server, "POST", "/control/preset", R"({"name":"LC-1"})");
        check(reply.startsWith("HTTP/1.1 202 ") && state(bridge).lastAppliedPresetName == L"LC-1" && !replyJson(reply).contains("settings"),
              "POST /control/preset by name");
        reply = http(server, "POST", "/control/fg/multiplier", R"({"value":1})");
        check(reply.startsWith("HTTP/1.1 400 ") && replyJson(reply).value("error").toString() == "invalid" &&
                  !replyJson(reply).value("message").toString().isEmpty(),
              "an unoffered multiplier is 400 invalid with the reason");
        reply = http(server, "POST", "/control/compare", R"({"mode":1})");
        check(reply.startsWith("HTTP/1.1 202 ") && bridge.compareMode() == 1, "POST /control/compare");
        reply = http(server, "POST", "/control/compare/toggle", "{}");
        check(reply.startsWith("HTTP/1.1 202 ") && bridge.compareMode() == 0, "POST /control/compare/toggle with {}");
        reply = http(server, "POST", "/control/screenshot");
        check(reply.contains(R"({"ok":false,"error":"capture unavailable"})") || reply.contains(R"({"ok":false,"error":"capture busy"})") ||
                  reply.startsWith("HTTP/1.1 202 "),
              "a capture route still answers with its original literal");
        server.setControlEnabled(false);
    }

    static void controlFile(QmlPlayerBridge& bridge, PlaybackServer& server, const QString& profile) {
        const QString path = profile + "/control.json";
        check(!QFile::exists(path), "no control.json while control is off");
        check(server.setControlEnabled(true), "enable");
        const auto first = readJson(path);
        check(first.value("token").toString().toLatin1() == server.controlToken() &&
                  first.value("endpoint").toString() == QStringLiteral("http://127.0.0.1:%1/control/").arg(server.serverPort()) &&
                  first.value("pid").toInteger() == qint64(GetCurrentProcessId()) && !first.value("started").toString().isEmpty() &&
                  first.value("version").toInt() == 1,
              "enable writes control.json {endpoint, token, pid, started, version}");
        check(ownerOnlyFile(path), "control.json is owned by this user with a protected user+SYSTEM DACL");
        const bool noTemp = QDir(profile).entryList({"control.*.tmp"}, QDir::Files).isEmpty();
        check(noTemp, "no temporary file is left behind");
        check(server.setControlEnabled(false) && !QFile::exists(path), "disable removes control.json");
        server.setControlEnabled(true);
        const auto second = readJson(path);
        check(second.value("token").toString() != first.value("token").toString() &&
                  second.value("token").toString().toLatin1() == server.controlToken(),
              "re-enable writes the new token");
        // Someone else's file in its place is never removed by our disable.
        const QByteArray foreign = R"({"endpoint":"http://127.0.0.1:1/control/","token":"x","pid":4,"started":"1","version":1})";
        QFile::remove(path);
        writeFile(path, foreign);
        server.setControlEnabled(false);
        check(QFile::exists(path), "disable leaves a control.json this run did not write");
        QFile::remove(path);
        (void)bridge;
    }
};
}  // namespace veyra::ui

// Runs a copy of this program beside empty runtime files; its exit code.
int runBesideRuntimes(const QString& root) {
    const QString folder = root + "/with-runtimes";
    for (const auto* file : {"runtime_local/nvidia/anr/nvngx_dlssg.dll", "runtime_local/amd/fidelityfx/amd_fidelityfx_loader_dx12.dll",
                             "runtime_local/amd/fidelityfx/amd_fidelityfx_framegeneration_dx12.dll",
                             "runtime_local/amd/fidelityfx/amd_fidelityfx_upscaler_dx12.dll", "shaders/NisSdr.dxil", "shaders/NisHdr.dxil"}) {
        const QString path = folder + "/" + QString::fromLatin1(file);
        if (!QDir().mkpath(QFileInfo(path).path()) || !writeFile(path, {})) return -1;
    }
    const QString program = folder + "/local_control_with_runtimes.exe";
    if (!QFile::copy(QCoreApplication::applicationFilePath(), program)) return -1;
    std::fflush(stdout);
    QProcess process;
    process.setProcessChannelMode(QProcess::ForwardedChannels);
    process.start(program, {folder + "/scratch", "--with-runtimes"});
    return process.waitForFinished(120000) && process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
}

int main(int argc, char** argv) {
    const bool withRuntimes = argc == 3 && qstrcmp(argv[2], "--with-runtimes") == 0;
    if (argc != 2 && !withRuntimes) return 2;
    char disableUpdate[] = "--portable-update-probe";
    char* appArgs[] = {argv[0], argv[1], disableUpdate, nullptr};
    int appArgCount = 3;
    QApplication app(appArgCount, appArgs);
    const auto root = QString::fromLocal8Bit(argv[1]);
    if (!QDir::isAbsolutePath(root) || QDir(root).exists() || !QDir().mkpath(root)) return 2;
    const QString profile = root + "/profile";
    QDir().mkpath(profile);
    const std::filesystem::path dataDir(profile.toStdWString());
    auto engine = std::make_unique<veyra::engine::EngineController>();
    using T = veyra::ui::LocalControlBridgeTest;
    using veyra::ui::QmlPlayerBridge;
    if (withRuntimes) {
        QmlPlayerBridge bridge(*engine, dataDir);
        T::withRuntimes(bridge);
        std::printf("  with runtimes: assertions=%d failures=%d\n", assertions, failures);
        return failures ? 1 : 0;
    }
    check(runBesideRuntimes(root) == 0, "changes that need a runtime (run beside empty runtime files)");
    {
        veyra::ui::PlaybackServer server([](const QString&) {});
        QmlPlayerBridge bridge(*engine, dataDir);
        check(server.listen(0), "server listens");
        bridge.attachLocalCaptureControl(server);
        pump(10);
        check(!server.controlEnabled(), "control is off at launch by default");
        T::stateKeys(bridge);
        T::savedPaths(bridge);
        T::metrics(bridge);
        T::presets(bridge);
        T::frameGeneration(bridge);
        T::toggles(bridge);
        T::settingsShape(bridge);
        T::backends(bridge);
        T::details(bridge);
        T::options(bridge);
        T::overHttp(bridge, server);
        T::backups(bridge);
        T::controlFile(bridge, server, profile);
        // Teardown removes the file (here the bridge goes first; the next block reverses it).
        server.setControlEnabled(true);
        check(QFile::exists(profile + "/control.json"), "file present before teardown");
        check(bridge.setPreference("localControlAtStartup", true), "the start-up preference is accepted by setPreference");
    }
    check(!QFile::exists(profile + "/control.json"), "control.json is removed when the bridge goes away");
    {
        // A file left by a crashed run (dead pid) is removed at attach; the preference turns control on.
        writeFile(profile + "/control.json", R"({"endpoint":"http://127.0.0.1:1/control/","token":"dead","pid":4294967290,"started":"1","version":1})");
        auto server = std::make_unique<veyra::ui::PlaybackServer>([](const QString&) {});
        QmlPlayerBridge bridge(*engine, dataDir);
        check(bridge.preferences().value("localControlAtStartup").toBool(), "the start-up preference survives a restart");
        T::earlierBackup(bridge);
        server->listen(0);
        bridge.attachLocalCaptureControl(*server);
        check(!QFile::exists(profile + "/control.json") && !server->controlEnabled(),
              "a stale control.json is removed at attach, before control turns on");
        pump(20);
        check(server->controlEnabled() && readJson(profile + "/control.json").value("token").toString().toLatin1() == server->controlToken(),
              "with the preference on, control turns on after start-up with a new token and control.json");
        server.reset();  // server first, as in main.cpp
    }
    check(!QFile::exists(profile + "/control.json"), "teardown after the server is gone still removes control.json");
    {
        // A file from a live run (this process, same start time) is not stale.
        auto server = std::make_unique<veyra::ui::PlaybackServer>([](const QString&) {});
        FILETIME created{}, a{}, b{}, c{};
        GetProcessTimes(GetCurrentProcess(), &created, &a, &b, &c);
        const auto started = (quint64(created.dwHighDateTime) << 32) | created.dwLowDateTime;
        const auto live = QStringLiteral(R"({"endpoint":"http://127.0.0.1:1/control/","token":"live","pid":%1,"started":"%2","version":1})")
                              .arg(GetCurrentProcessId()).arg(started).toUtf8();
        writeFile(profile + "/control.json", live);
        QmlPlayerBridge bridge(*engine, dataDir);
        bridge.setPreference("localControlAtStartup", false);
        bridge.attachLocalCaptureControl(*server);
        check(QFile::exists(profile + "/control.json"), "a control.json whose writer is still running is kept");
        QFile::remove(profile + "/control.json");
    }
    std::printf("%s local control bridge assertions=%d failures=%d\n", failures ? "FAIL" : "PASS", assertions, failures);
    return failures ? 1 : 0;
}
