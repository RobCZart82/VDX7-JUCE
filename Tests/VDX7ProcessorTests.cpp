#include "PluginEditor.h"
#include "VDX7AboutPanel.h"
#include "VDX7Sysex.h"
#include "VDX7InitVoice.h"
#include "VDX7MechanicalDrawing.h"
#include <iostream>
#include <memory>
#include <cmath>
#include <stdexcept>
#include <bit>
#include <cstdint>

// Processor fixtures are heap-owned: several live instances (including nested
// helpers) exceed the default Windows stack. References keep assertions intact.
static void require(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

static float value(VDX7AudioProcessor& p, const juce::String& id)
{
    return p.parameters().getRawParameterValue(id)->load();
}

static void testInvalidCombinedRomDiagnostic()
{
    auto processor = std::make_unique<VDX7AudioProcessor>(false);
    const juce::TemporaryFile fixture(".bin");
    std::vector<uint8_t> bytes(VDX7Engine::kCombinedRomSize, 0);
    bytes[VDX7Engine::kFirmwareSize + 255 * 128 + 12] = 15 << 3;
    auto engine = std::make_unique<VDX7Engine>();
    VDX7Engine::RomLoadDiagnostic detail;
    require(!engine->loadRomImage(bytes.data(), bytes.size(), nullptr, 0, &detail),
        "direct engine rejects invalid combined data");
    require(detail.code == VDX7Engine::RomLoadDiagnostic::Code::invalidFactoryData
        && detail.voice.voice == 255 && detail.voice.byte == 12 && !engine->isLoaded(),
        "direct engine reports final-bank field before firmware mutation");
    require(!engine->loadRomImage(nullptr, 0, nullptr, 0, &detail)
        && detail.code == VDX7Engine::RomLoadDiagnostic::Code::invalidInput
        && detail.voice.ok(), "new failure clears stale voice diagnostic");
    require(fixture.getFile().replaceWithData(bytes.data(), bytes.size()), "write synthetic invalid combined image");
    juce::String error;
    require(!processor->loadRomFromFile(fixture.getFile(), &error), "invalid combined ROM rejected before boot");
    require(error.contains("Bank 8, voice 32, byte 12") && error.contains("detune encoding")
        && error.contains("allowed 0..14"), "combined ROM exposes detailed final-bank diagnostic");
    require(!processor->isRomLoaded(), "invalid combined ROM does not load firmware");
    require(!error.contains(fixture.getFile().getFullPathName()), "diagnostic omits personal path");

    const juce::TemporaryFile missing(".bin");
    require(!missing.getFile().exists(), "missing fixture is absent");
    error = "stale error";
    require(!processor->loadRomFromFile(missing.getFile(), &error)
        && error.contains("Could not read ROM file") && error.contains("DX7 Mk I v1.8") && !error.contains("Bank"),
        "missing file replaces stale semantic diagnostic with read error");
    require(!error.contains(missing.getFile().getFullPathName()), "read error omits personal path");

    for (const auto size : {VDX7Engine::kFactoryVoicesSize, std::size_t(4104)})
    {
        bytes.assign(size, 0);
        require(fixture.getFile().replaceWithData(bytes.data(), bytes.size()), "write bank-sized fixture");
        require(!processor->loadRomFromFile(fixture.getFile(), &error)
            && error.contains("Invalid ROM size") && error.contains("DX7 Mk I v1.8")
            && error.contains("voice bank") && !processor->isRomLoaded(),
            "bank-sized input explains the firmware requirement without identifying the file");
    }
    bytes.assign(1, 0);
    require(fixture.getFile().replaceWithData(bytes.data(), bytes.size()), "write wrong-size fixture");
    require(!processor->loadRomFromFile(fixture.getFile(), &error)
        && error.contains("Invalid ROM size") && !error.contains("Could not read"),
        "readable wrong-size ROM reports size rather than read failure");

    bytes.assign(VDX7Engine::kCombinedRomSize + 1, 0);
    require(fixture.getFile().replaceWithData(bytes.data(), bytes.size()), "write oversized fixture");
    require(!processor->loadRomFromFile(fixture.getFile(), &error)
        && error.contains("exceeds the 49152-byte limit") && !error.contains("Bank"),
        "oversized ROM reports bounded-read limit rather than semantic failure");
    require(!processor->isRomLoaded() && !error.contains(fixture.getFile().getFullPathName()),
        "file failures remain unloaded and disclose no personal path");
    for (uint8_t fill : {uint8_t(0), uint8_t(255)})
    {
        bytes.assign(VDX7Engine::kFirmwareSize, fill);
        require(fixture.getFile().replaceWithData(bytes.data(), bytes.size()), "write blank firmware fixture");
        require(!processor->loadRomFromFile(fixture.getFile(), &error)
            && error.contains("rejected") && error.contains("DX7 Mk I v1.8") && !processor->isRomLoaded(),
            "processor exposes blank firmware rejection rather than success or size error");
    }
    bytes.assign(VDX7Engine::kFirmwareSize, 0);
    bytes[0] = 1; // Non-uniform input bypasses the blank-image guard.
    bytes[bytes.size() - 2] = 0xbf;
    bytes[bytes.size() - 1] = 0xff;
    require(fixture.getFile().replaceWithData(bytes.data(), bytes.size()), "write invalid reset-vector fixture");
    require(!processor->loadRomFromFile(fixture.getFile(), &error)
        && error.contains("rejected") && error.contains("DX7 Mk I v1.8") && !processor->isRomLoaded(),
        "processor exposes reset-vector rejection before boot");
}

static void set(VDX7AudioProcessor& p, const juce::String& id, float v)
{
    auto* parameter = p.parameters().getParameter(id);
    require(parameter != nullptr, "missing host parameter");
    parameter->setValueNotifyingHost(parameter->convertTo0to1(v));
}

static juce::MemoryBlock save(VDX7AudioProcessor& p)
{
    juce::MemoryBlock data;
    p.getStateInformation(data);
    return data;
}

static juce::MemoryBlock ram(const juce::MemoryBlock& state)
{
    auto xml = juce::AudioProcessor::getXmlFromBinary(state.getData(), int(state.getSize()));
    require(xml != nullptr, "state XML");
    juce::MemoryBlock result;
    require(result.fromBase64Encoding(juce::ValueTree::fromXml(*xml)["ram"].toString()),
            "state RAM decoding");
    return result;
}

struct VDX7RegressionAccess
{
    static auto restoreGeneration(VDX7AudioProcessor& p)
    {
        std::scoped_lock lock(p.engineMutex_);
        return std::array<uint64_t, 6> {p.midiTimelineEpoch_.load(), p.importedBankRevision_,
            p.operatorParameterDirty_[0].load(), p.operatorParameterDirty_[1].load(),
            p.voiceParameterDirty_.load(), uint64_t(p.pendingProjectEdits_.load())};
    }
    static bool knownFirmware(const juce::MemoryBlock& image)
    {
        return image.getSize() == VDX7Engine::kFirmwareSize
            && VDX7Engine::isReleaseRetirementFirmware(
                static_cast<const uint8_t*>(image.getData()), image.getSize());
    }
    static void showInit(VDX7AudioProcessorEditor& editor) { editor.showInitPresetConfirmation(); }
    static void installSyntheticCatalog(VDX7AudioProcessor& p)
    {
        std::scoped_lock lock(p.engineMutex_);
        const auto seed = vdx7InitVoice();
        VDX7FactoryBanks::Snapshot banks;
        banks.mask = 255;
        for (int i = 0; i < 256; ++i) banks.image.insert(banks.image.end(), seed.begin(), seed.end());
        require(p.engine_.installFactoryBanks(banks.image, banks.mask), "synthetic factory catalog fixture");
        p.updateEngineSnapshot();
    }
};

// Actual public XML/binary restore boundary, not the standalone codec/owner.
// Valid Clean is covered by the processor owner/ROM recall integration tests.
static void testSoundModeAdmission(const juce::File& rom = {})
{
    const auto feedback = VDX7ParameterIDs::voiceParameter(VDX7VoiceData::VoiceParameter::feedback);
    const auto decode = [](const juce::MemoryBlock& bytes) {
        const auto xml = juce::AudioProcessor::getXmlFromBinary(bytes.getData(), int(bytes.getSize()));
        require(xml != nullptr, "sound-mode state XML");
        return juce::ValueTree::fromXml(*xml);
    };
    const auto encode = [](const juce::ValueTree& tree) {
        juce::MemoryBlock bytes;
        juce::AudioProcessor::copyXmlToBinary(*tree.createXml(), bytes);
        return bytes;
    };
    const auto restore = [&](VDX7AudioProcessor& p, const juce::ValueTree& tree) {
        const auto bytes = encode(tree);
        p.setStateInformation(bytes.getData(), int(bytes.getSize()));
    };
    auto source = std::make_unique<VDX7AudioProcessor>(false);
    require(source->setMidiInputChannelFromUi(13), "distinct incoming channel");
    set(*source, feedback, 2);
    auto incoming = decode(save(*source));
    require(!incoming.hasProperty("soundModeVersion") && !incoming.hasProperty("soundMode"),
        "pre-renderer saves retain legacy format (no advertised Clean support)");

    // Positive controls: legacy and explicit Classic both reach the real restore.
    for (bool explicitClassic : {false, true})
    {
        auto control = std::make_unique<VDX7AudioProcessor>(false);
        auto tree = incoming.createCopy();
        if (explicitClassic)
        {
            tree.setProperty("soundModeVersion", 1, nullptr);
            tree.setProperty("soundMode", 0, nullptr);
        }
        restore(*control, tree);
        require(control->getMidiInputChannel() == 13 && value(*control, feedback) == 2,
            "legacy/explicit Classic positive control restores payload");
    }
    std::cout << "PASS: legacy and explicit Classic restore positive controls\n";

    // ROM-free: first-load deferred edits and preserved pending project.
    // Optional private run adds a fully loaded original-v1.8 instance.
    for (int context = 0; context < (rom == juce::File() ? 2 : 3); ++context)
    {
        auto p = std::make_unique<VDX7AudioProcessor>(false);
        if (context == 1)
        {
            auto pending = incoming.createCopy();
            juce::MemoryBlock memory(VDX7Engine::kRamStateSize, true);
            const auto seed = vdx7InitVoice();
            VDX7FactoryBanks::Snapshot banks;
            banks.mask = 255;
            for (int i = 0; i < 256; ++i) banks.image.insert(banks.image.end(), seed.begin(), seed.end());
            for (int i = 0; i < 32; ++i)
                std::memcpy(static_cast<uint8_t*>(memory.getData()) + i * 128, seed.data(), seed.size());
            pending.setProperty("ram", memory.toBase64Encoding(), nullptr);
            pending.setProperty("romIdentity", "synthetic-missing-rom-identity", nullptr);
            VDX7FactoryBanks::writeState(pending, banks);
            restore(*p, pending);
            require(!p->isProjectReady() && ram(save(*p)) == memory,
                "pending control retains a real packed RAM/catalog snapshot without firmware");
        }
        if (context == 2) require(p->loadRomFromFile(rom), "private loaded admission fixture");
        require(p->setMidiInputChannelFromUi(3), "preserved channel");
        require(p->setMonoCorrectionFromUi(true), "preserved mono policy");
        set(*p, feedback, 6);
        const auto before = save(*p);
        const auto generation = VDX7RegressionAccess::restoreGeneration(*p);
        const auto mono = p->getMonoCorrectionStatus();
        std::vector<float> parameters;
        for (auto* parameter : p->getParameters()) parameters.push_back(parameter->getValue());
        require(parameters.size() == 148, "admission does not add host parameters");

        const std::array<std::pair<const char*, const char*>, 12> rejected {{
            {"1", nullptr}, {nullptr, "0"}, {"0", "0"}, {"2", "0"}, {"01", "0"},
            {"1", "2"}, {"1", "-1"}, {"1", "01"}, {"1", "+1"}, {"1", "1x"},
            {"1", "true"}, {"1", "1.0"}
        }};
        for (const auto& [version, mode] : rejected)
        {
            auto candidate = incoming.createCopy();
            if (version != nullptr) candidate.setProperty("soundModeVersion", version, nullptr);
            if (mode != nullptr) candidate.setProperty("soundMode", mode, nullptr);
            // Otherwise valid, distinctly different payload must never get installed.
            candidate.setProperty("monoNoteZeroCorrection", false, nullptr);
            restore(*p, candidate);
            require(VDX7RegressionAccess::restoreGeneration(*p) == generation,
                "rejected sound-mode restore preserves MIDI/catalog/dirty/pending generations");
            require(p->getMidiInputChannel() == 3 && p->isRomLoaded() == (context == 2),
                "rejected sound-mode restore preserves routing and firmware readiness");
            const auto afterMono = p->getMonoCorrectionStatus();
            require(afterMono.requested == mono.requested && afterMono.active == mono.active
                && afterMono.loaded == mono.loaded, "rejection precedes mono-policy mutation");
            for (int i = 0; i < p->getParameters().size(); ++i)
                require(p->getParameters()[i]->getValue() == parameters[static_cast<size_t>(i)],
                    "rejected sound-mode restore preserves every host parameter");
            require(save(*p) == before, "rejected sound-mode restore preserves complete saved payload");
        }
        // Preserve pending data on subsequent source-free recall as well.
        auto reopened = std::make_unique<VDX7AudioProcessor>(false);
        auto preserved = decode(before);
        preserved.setProperty("romPath", "", nullptr);
        restore(*reopened, preserved);
        require(reopened->getMidiInputChannel() == 3 && reopened->getMonoCorrectionStatus().requested,
            "rejected candidate did not poison the next saved project");
        std::cout << "PASS: sound-mode admission context " << context << " (12 malformed-schema rejections)\n";
    }
}

// Opt-in dependency comparison: writes only to the explicitly supplied private
// output folder, never runs on public CI and never opens an audio device.
static void compatibilityFingerprint(const juce::File& rom, const juce::File& output)
{
    juce::MemoryBlock firmware;
    require(rom.loadFileAsData(firmware) && VDX7RegressionAccess::knownFirmware(firmware),
        "comparison requires the verified original v1.8 firmware-only fixture");
    require(!output.exists() && output.createDirectory().wasOk(), "fresh private output directory required");
    const auto emptyBanks = output.getChildFile("empty-banks");
    require(emptyBanks.createDirectory().wasOk(), "isolated empty bank folder");
    juce::Array<juce::var> cases;
    for (bool corrected : {false, true})
        for (int rate : {44100, 48000, 96000})
            for (int size : {64, 128, 256, 512, 1024})
            {
                auto p = std::make_unique<VDX7AudioProcessor>(false, emptyBanks, emptyBanks);
                require(p->loadRomFromFile(rom), "comparison firmware load");
                VDX7RegressionAccess::installSyntheticCatalog(*p);
                require(p->selectFactoryBank(0), "comparison synthetic factory selection");
                require(p->setMonoCorrectionFromUi(corrected), "comparison mono policy");
                require(p->setPlaySettingFromUi(0, 1), "comparison MONO setting");
                p->prepareToPlay(rate, size);
                juce::AudioBuffer<float> audio(2, size);
                juce::MidiBuffer midi;
                std::vector<uint8_t> bytes;
                double squared = 0.0, peak = 0.0;
                int silentBlocks = 0;
                const auto render = [&](VDX7AudioProcessor& current, double seconds)
                {
                    double stagePeak = 0.0;
                    for (int b = 0; b < int(std::ceil(seconds * rate / size)); ++b)
                    {
                        current.processBlock(audio, midi);
                        midi.clear();
                        bool silent = true;
                        for (int sample = 0; sample < size; ++sample)
                            for (int ch = 0; ch < 2; ++ch)
                            {
                                const float f = audio.getSample(ch, sample);
                                require(std::isfinite(f), "comparison nonfinite output");
                                const auto bits = std::bit_cast<uint32_t>(f);
                                for (int shift : {0, 8, 16, 24}) bytes.push_back(uint8_t(bits >> shift));
                                squared += double(f) * f;
                                peak = std::max(peak, std::abs(double(f)));
                                stagePeak = std::max(stagePeak, std::abs(double(f)));
                                silent &= f == 0.0f;
                            }
                        silentBlocks += silent ? 1 : 0;
                    }
                    return stagePeak;
                };
                render(*p, 0.10);
                midi.addEvent(juce::MidiMessage::noteOn(1, 60, uint8_t(100)), size / 2);
                require(render(*p, 0.20) > 0.0001, "comparison has non-silent first note");
                midi.addEvent(juce::MidiMessage::controllerEvent(1, 64, 127), 0);
                midi.addEvent(juce::MidiMessage::noteOn(1, 67, uint8_t(90)), size - 1);
                render(*p, 0.10);
                midi.addEvent(juce::MidiMessage::noteOff(1, 60), 0);
                midi.addEvent(juce::MidiMessage::noteOff(1, 67), size / 2);
                render(*p, 0.10);
                p->reset();
                render(*p, 0.10);
                midi.addEvent(juce::MidiMessage::noteOn(1, 72, uint8_t(105)), 0);
                require(render(*p, 0.20) > 0.0001, "comparison recovers after host reset");
                midi.addEvent(juce::MidiMessage::allNotesOff(1), 0);
                midi.addEvent(juce::MidiMessage::controllerEvent(1, 64, 0), 0);
                render(*p, 0.10);
                const auto state = save(*p);
                auto savedXml = juce::AudioProcessor::getXmlFromBinary(state.getData(), int(state.getSize()));
                require(savedXml != nullptr, "comparison project XML");
                auto missingRomState = juce::ValueTree::fromXml(*savedXml);
                missingRomState.setProperty("romPath", "", nullptr); // Keep identity, remove automatic file reload.
                juce::MemoryBlock missingRomData;
                juce::AudioProcessor::copyXmlToBinary(*missingRomState.createXml(), missingRomData);
                auto pending = std::make_unique<VDX7AudioProcessor>(false, emptyBanks, emptyBanks);
                pending->setStateInformation(missingRomData.getData(), int(missingRomData.getSize()));
                require(!pending->isProjectReady(), "comparison recall is pending without firmware");
                set(*pending, VDX7ParameterIDs::voiceParameter(VDX7VoiceData::VoiceParameter::feedback), 3);
                require(pending->loadRomFromFile(rom) && pending->isProjectReady(), "comparison pending completion");
                const auto recalled = save(*pending);
                pending->prepareToPlay(rate, size);
                render(*pending, 0.10);
                midi.addEvent(juce::MidiMessage::noteOn(1, 64, uint8_t(100)), size / 2);
                require(render(*pending, 0.20) > 0.0001, "comparison recalled project has non-silent output");
                require(pending->loadRomFromFile(rom), "comparison direct reload");
                // A firmware-only file contains no voices. Reinstall the
                // owned synthetic seed; don't assert factory-data preservation.
                VDX7RegressionAccess::installSyntheticCatalog(*pending);
                require(pending->selectFactoryBank(0) && pending->setPlaySettingFromUi(0, 1),
                    "comparison reselection after firmware-only reload");
                render(*pending, 0.10);
                midi.addEvent(juce::MidiMessage::noteOn(1, 69, uint8_t(90)), 0);
                require(render(*pending, 0.20) > 0.0001, "comparison recovers after direct reload");
                const auto name = juce::String(rate) + "-" + juce::String(size)
                    + (corrected ? "-corrected" : "-native") + ".f32";
                require(output.getChildFile(name).replaceWithData(bytes.data(), bytes.size()), "private PCM output");
                auto row = std::make_unique<juce::DynamicObject>();
                row->setProperty("file", name);
                row->setProperty("rate", rate);
                row->setProperty("block", size);
                row->setProperty("corrected", corrected);
                row->setProperty("samples", int(bytes.size() / 4));
                row->setProperty("sha256", juce::SHA256(bytes.data(), bytes.size()).toHexString());
                row->setProperty("stateSha256", juce::SHA256(state).toHexString());
                row->setProperty("recallSha256", juce::SHA256(recalled).toHexString());
                row->setProperty("peak", peak);
                row->setProperty("rms", std::sqrt(squared / double(bytes.size() / 4)));
                row->setProperty("silentBlocks", silentBlocks);
                cases.add(juce::var(row.release()));
            }
    require(output.getChildFile("fingerprint.json").replaceWithText(juce::JSON::toString(juce::var(cases))),
        "private fingerprint output");
    std::cout << "PASS: 30 private dependency comparison cases; finite non-silent controls, reset/reload/pending and both mono policies\n";
}

static VDX7FactoryBanks::Snapshot catalog(const juce::MemoryBlock& state)
{
    auto xml = juce::AudioProcessor::getXmlFromBinary(state.getData(), int(state.getSize()));
    VDX7FactoryBanks::Snapshot banks;
    bool present = false;
    require(VDX7FactoryBanks::readState(juce::ValueTree::fromXml(*xml), banks, present) && present,
            "catalog snapshot exists");
    return banks;
}

static void testInitUnavailable()
{
    auto p = std::make_unique<VDX7AudioProcessor>(false);
    const auto before = save(*p);
    juce::String error;
    VDX7AudioProcessor::WorkingVoiceSnapshot unavailable;
    require(!p->captureWorkingVoiceSnapshot(unavailable, error) && error.isNotEmpty(),
            "init confirmation snapshot requires ready firmware");
    require(!p->initialiseVoiceFromUi(vdx7InitVoice(), 0, p->getOperatorVoiceRevision(), error) && error.isNotEmpty(),
            "init requires a ready firmware/project");
    require(save(*p) == before, "unavailable init preserves no-ROM state");
    auto xml = juce::AudioProcessor::getXmlFromBinary(before.getData(), int(before.getSize()));
    const auto tree = juce::ValueTree::fromXml(*xml);
    for (const auto bad : {"-1", "4294967296", "1junk", "", "true"})
    {
        auto invalid = tree.createCopy();
        invalid.setProperty("initVoices", bad, nullptr);
        juce::MemoryBlock data;
        juce::AudioProcessor::copyXmlToBinary(*invalid.createXml(), data);
        p->setStateInformation(data.getData(), int(data.getSize()));
        require(save(*p) == before, "invalid init provenance cannot replace state");
    }
}

static void testInitPreset(const juce::File& romFile)
{
    auto p = std::make_unique<VDX7AudioProcessor>(false);
    auto other = std::make_unique<VDX7AudioProcessor>(false);
    require(p->loadRomFromFile(romFile) && other->loadRomFromFile(romFile), "init local firmware");
    VDX7RegressionAccess::installSyntheticCatalog(*p);
    VDX7RegressionAccess::installSyntheticCatalog(*other);
    require(other->selectFactoryBank(0), "init identical-voice synthetic selection");
    // Identical bytes do not make a changed program selection safe to replace.
    VDX7AudioProcessor::WorkingVoiceSnapshot selection;
    juce::String selectionError;
    other->selectProgramFromUi(0);
    require(other->captureWorkingVoiceSnapshot(selection, selectionError)
        && selection.program == 0 && selection.revision == other->getOperatorVoiceRevision(),
            "init capture has coherent program and revision");
    other->selectProgramFromUi(1);
    VDX7AudioProcessor::WorkingVoiceSnapshot identical;
    require(other->captureWorkingVoiceSnapshot(identical, selectionError)
        && identical.voice == selection.voice && identical.program == 1,
            "init identical-byte different-program control");
    const auto switched = save(*other);
    require(!other->initialiseVoiceFromUi(selection.voice, selection.program, selection.revision, selectionError)
        && save(*other) == switched, "init rejects changed selection even with identical bytes");
    other->selectProgramFromUi(0);
    const auto switchedBack = save(*other);
    require(!other->initialiseVoiceFromUi(selection.voice, selection.program, selection.revision, selectionError)
        && save(*other) == switchedBack, "init rejects selection round trip with identical voice bytes");
    const auto otherBefore = save(*other);
    // Use a synthetic bank and an isolated USER file, never the real user's library.
    const auto seed = vdx7InitVoice();
    VDX7UserBank::Snapshot user;
    const juce::TemporaryFile userFile(".vub");
    require(VDX7UserBank::savePatch(userFile.getFile(), user, 0, seed, "SOURCE", false).wasOk(),
            "init isolated USER source");
    juce::String error;
    require(p->loadUserBank(userFile.getFile(), error), "init loads USER working copy");
    p->selectProgramFromUi(1);
    require(p->renameVoice("OTHER EDIT"), "other slot dirty positive control");
    p->selectProgramFromUi(0);
    juce::MemoryBlock diskBefore, diskAfter;
    require(userFile.getFile().loadFileAsData(diskBefore), "capture isolated USER bytes");
    require(p->setControllerSettingFromUi(0, 0, 42) && p->setMasterTuneFromUi(7)
        && p->setMidiInputChannelFromUi(3), "init globals positive control");
    const auto before = save(*p);
    const auto beforeRam = ram(before);
    const auto controllers = p->getControllerSettings();
    const auto play = p->getPlaySettings();
    const auto bend = p->getPitchBendSettings();
    VDX7AudioProcessor::WorkingVoiceSnapshot confirmation;
    require(p->captureWorkingVoiceSnapshot(confirmation, error), "capture init confirmation");
    const int program = confirmation.program;
    require(save(*p) == before, "capture without confirmation changes nothing");
    require(p->renameVoice("NEW EDIT"), "edit while init dialog open");
    const auto edited = save(*p);
    require(!p->initialiseVoiceFromUi(confirmation.voice, confirmation.program, confirmation.revision, error) && save(*p) == edited,
            "stale init confirmation cannot discard later edits");
    require(p->captureWorkingVoiceSnapshot(confirmation, error)
        && p->initialiseVoiceFromUi(confirmation.voice, confirmation.program, confirmation.revision, error),
            "confirmed init installs working seed");
    VDX7UserBank::Voice captured;
    VDX7UserBank::Voice actual;
    require(p->captureUserPatch(actual, error) && actual == seed, "init parameters and stored name exact");
    const auto initState = save(*p);
    const auto initXml = juce::AudioProcessor::getXmlFromBinary(initState.getData(), int(initState.getSize()));
    require((juce::ValueTree::fromXml(*initXml)["modifiedVoices"].toString().getLargeIntValue() & 2) != 0,
            "init retains the other slot's dirty marker");
    require(p->getCurrentPatchName() == "Init Preset" && p->isCurrentVoiceModified()
        && p->hasUnexportedEdits() && p->getCurrentBank() == -1, "init display provenance and dirty CUSTOM state");
    const auto after = save(*p);
    const auto afterRam = ram(after);
    require(catalog(before).image == catalog(after).image && catalog(before).mask == catalog(after).mask,
            "init preserves all eight factory catalog banks");
    require(std::memcmp(static_cast<const uint8_t*>(beforeRam.getData()) + 128,
                        static_cast<const uint8_t*>(afterRam.getData()) + 128, 4096 - 128) == 0,
            "init keeps all other working slots");
    require(p->getControllerSettings() == controllers && p->getPlaySettings() == play
        && p->getPitchBendSettings() == bend && p->getMasterTune() == 7 && p->getMidiInputChannel() == 3,
            "init does not reset PERFORMANCE or SETTINGS");
    p->prepareToPlay(48000, 512);
    juce::AudioBuffer<float> audio(2, 512);
    juce::MidiBuffer midi;
    for (int i = 0; i < 96; ++i) p->processBlock(audio, midi); // settle firmware/control queues
    midi.addEvent(juce::MidiMessage::noteOn(3, 60, juce::uint8(100)), 0);
    float peak = 0;
    for (int i = 0; i < 96; ++i)
    {
        p->processBlock(audio, midi);
        for (int ch = 0; ch < 2; ++ch)
            for (int sample = 0; sample < audio.getNumSamples(); ++sample)
            {
                const auto value = audio.getSample(ch, sample);
                require(std::isfinite(value), "init produces finite stereo samples");
                peak = std::max(peak, std::abs(value));
            }
    }
    require(peak > 0.0001f, "init note-on produces measurable audio");
    midi.addEvent(juce::MidiMessage::noteOff(3, 60), 0);
    for (int i = 0; i < 192; ++i) p->processBlock(audio, midi);
    require(audio.getMagnitude(0, 0, audio.getNumSamples()) < 0.0001f
        && audio.getMagnitude(1, 0, audio.getNumSamples()) < 0.0001f, "init note-off retires sound");
    require(userFile.getFile().loadFileAsData(diskAfter) && diskAfter == diskBefore,
            "init does not write saved USER bank");
    require(save(*other) == otherBefore, "init is instance isolated");
    auto reopened = std::make_unique<VDX7AudioProcessor>(false);
    reopened->setStateInformation(after.getData(), int(after.getSize()));
    require(reopened->captureUserPatch(actual, error) && actual == seed
        && reopened->getCurrentPatchName() == "Init Preset" && reopened->isCurrentVoiceModified(),
            "init and dirty provenance survive project recall");
    set(*reopened, VDX7ParameterIDs::voiceParameter(VDX7VoiceData::VoiceParameter::feedback), 6);
    const auto editedInit = save(*reopened);
    reopened->setStateInformation(editedInit.getData(), int(editedInit.getSize()));
    require(reopened->captureUserPatch(actual, error)
        && VDX7VoiceData::getVoiceParameter(actual.data(), actual.size(), VDX7VoiceData::VoiceParameter::feedback) == 6
        && reopened->getCurrentPatchName() == "Init Preset" && reopened->isCurrentVoiceModified(),
            "edited init values and friendly dirty title survive recall");
    // Missing firmware: init is rejected; resave preserves sound and display provenance.
    auto xml = juce::AudioProcessor::getXmlFromBinary(after.getData(), int(after.getSize()));
    auto pendingTree = juce::ValueTree::fromXml(*xml);
    pendingTree.setProperty("romPath", "/missing-vdx7-init-fixture.rom", nullptr);
    juce::MemoryBlock pendingData;
    juce::AudioProcessor::copyXmlToBinary(*pendingTree.createXml(), pendingData);
    auto pending = std::make_unique<VDX7AudioProcessor>(false);
    pending->setStateInformation(pendingData.getData(), int(pendingData.getSize()));
    const auto pendingBefore = save(*pending);
    require(!pending->initialiseVoiceFromUi(seed, program, pending->getOperatorVoiceRevision(), error)
        && save(*pending) == pendingBefore,
            "pending project cannot be initialised");
    require(pending->loadRomFromFile(romFile) && pending->getCurrentPatchName() == "Init Preset"
        && pending->isCurrentVoiceModified(), "matching ROM recalls pending init provenance");
    auto blocked = std::make_unique<VDX7AudioProcessor>(false);
    require(blocked->loadRomFromFile(romFile), "loaded pending init positive control");
    auto mismatched = pendingTree.createCopy();
    mismatched.setProperty("romIdentity", "different-firmware-identity", nullptr);
    juce::AudioProcessor::copyXmlToBinary(*mismatched.createXml(), pendingData);
    blocked->setStateInformation(pendingData.getData(), int(pendingData.getSize()));
    const auto blockedBefore = save(*blocked);
    require(blocked->isRomLoaded() && !blocked->isProjectReady()
        && !blocked->initialiseVoiceFromUi(seed, program, blocked->getOperatorVoiceRevision(), error)
        && save(*blocked) == blockedBefore, "even a loaded incompatible engine cannot initialise pending project");
    const juce::TemporaryFile exported(".syx");
    require(p->exportSyx(exported.getFile(), false, error) && !p->isCurrentVoiceModified(),
            "successful init export clears dirty flag");
    require(p->getCurrentPatchName() == "Init Preset", "export keeps friendly title without a stored star");
    VDX7UserBank::Snapshot emptyUser;
    const juce::TemporaryFile savedInit(".vub");
    require(VDX7UserBank::savePatch(savedInit.getFile(), emptyUser, 2, seed, "Init Prese", false).wasOk(),
            "init is separately saveable to an isolated USER file");
    VDX7UserBank::Snapshot savedUser;
    require(VDX7UserBank::load(savedInit.getFile(), savedUser).wasOk() && savedUser.voices[2] == seed,
            "separately saved init has exact packed data");
    require(p->loadSyxFromFile(exported.getFile(), &error) && p->getCurrentPatchName() == "Init Prese",
            "ordinary import is not silently reclassified as Init Preset");
    auto legacyXml = juce::AudioProcessor::getXmlFromBinary(after.getData(), int(after.getSize()));
    auto legacyTree = juce::ValueTree::fromXml(*legacyXml);
    legacyTree.removeProperty("initVoices", nullptr);
    juce::MemoryBlock legacyData;
    juce::AudioProcessor::copyXmlToBinary(*legacyTree.createXml(), legacyData);
    reopened->setStateInformation(legacyData.getData(), int(legacyData.getSize()));
    require(reopened->getCurrentPatchName() == "Init Prese", "legacy state defaults to ordinary stored name");
    require(p->loadUserBank(userFile.getFile(), error) && p->getCurrentPatchName() == "SOURCE",
            "original USER source remains reloadable after init");
    require(p->selectFactoryBank(0), "original catalog remains selectable after init");
    require(p->captureUserPatch(actual, error) && actual == seed && p->getCurrentPatchName() == "Init Prese",
            "factory reload restores source bytes without init display provenance");
    other->selectProgramFromUi(31);
    require(other->captureWorkingVoiceSnapshot(confirmation, error)
        && other->initialiseVoiceFromUi(confirmation.voice, confirmation.program,
            confirmation.revision, error), "final-slot init high provenance bit");
    const auto highBitState = save(*other);
    other->setStateInformation(highBitState.getData(), int(highBitState.getSize()));
    require(other->getCurrentProgram() == 31 && other->getCurrentPatchName() == "Init Preset"
        && other->isCurrentVoiceModified(), "unsigned final-slot provenance survives XML round trip");
    std::cout << "PASS: confirmed/stale init, USER isolation, globals, finite note/release audio, export and project/pending recall\n";
}

static void testInitAudioMatrix(const juce::File& romFile)
{
    // A processor harness, not a DAW or a listening-quality claim. Fixtures
    // contain only the VDX7-owned seed and never touch the user's bank folder.
    int cases = 0;
    for (const double sampleRate : {44100.0, 48000.0, 96000.0, 192000.0})
    for (const int blockSize : {32, 512, 2048})
    {
        std::cout << "Init audio case: rate=" << sampleRate << " block=" << blockSize << std::endl;
        auto p = std::make_unique<VDX7AudioProcessor>(false);
        require(p->loadRomFromFile(romFile), "matrix firmware load");
        VDX7RegressionAccess::installSyntheticCatalog(*p);
        require(p->selectFactoryBank(0) && p->renameVoice("MATRIX"), "matrix synthetic source");
        // OP1 is the audible carrier in algorithm 32. Start with different
        // synthesis bytes so a name/provenance-only Init cannot pass.
        set(*p, VDX7ParameterIDs::operatorParameter(0, VDX7VoiceData::Parameter::coarse), 2);
        set(*p, VDX7ParameterIDs::operatorParameter(0, VDX7VoiceData::Parameter::fine), 37);
        set(*p, VDX7ParameterIDs::operatorParameter(0, VDX7VoiceData::Parameter::outputLevel), 80);
        require(p->setControllerSettingFromUi(0, 0, 42) && p->setMasterTuneFromUi(7)
            && p->setMidiInputChannelFromUi(3), "matrix PERFORMANCE/SETTINGS control");
        p->prepareToPlay(sampleRate, blockSize);
        juce::AudioBuffer<float> audio(2, blockSize);
        juce::MidiBuffer midi;
        auto render = [&](double seconds)
        {
            std::array<float, 2> peaks{};
            const int blocks = int(std::ceil(seconds * sampleRate / blockSize));
            for (int b = 0; b < blocks; ++b)
            {
                p->processBlock(audio, midi);
                midi.clear(); // Do not depend on a plugin clearing its MIDI output.
                for (int ch = 0; ch < 2; ++ch)
                    for (int s = 0; s < blockSize; ++s)
                    {
                        const float sample = audio.getSample(ch, s);
                        require(std::isfinite(sample), "matrix stereo output is finite");
                        peaks[ch] = std::max(peaks[ch], std::abs(sample));
                    }
            }
            return std::min(peaks[0], peaks[1]);
        };
        auto quiet = [&]
        {
            return audio.getMagnitude(0, 0, blockSize) < 0.0001f
                && audio.getMagnitude(1, 0, blockSize) < 0.0001f;
        };
        render(0.25);
        const auto controllers = p->getControllerSettings();
        const auto play = p->getPlaySettings();
        const auto bend = p->getPitchBendSettings();
        midi.addEvent(juce::MidiMessage::noteOn(3, 60, uint8_t(100)), 0);
        midi.addEvent(juce::MidiMessage::noteOn(3, 64, uint8_t(90)), blockSize / 2);
        require(render(0.25) > 0.0001f, "matrix source has audible held-note control");
        midi.addEvent(juce::MidiMessage::controllerEvent(3, 64, 127), 0);
        midi.addEvent(juce::MidiMessage::noteOff(3, 60), blockSize / 2);
        midi.addEvent(juce::MidiMessage::noteOff(3, 64), blockSize - 1);
        render(0.5);
        require(audio.getMagnitude(0, 0, blockSize) > 0.0001f
            && audio.getMagnitude(1, 0, blockSize) > 0.0001f, "matrix pedal sustains released notes");
        midi.addEvent(juce::MidiMessage::noteOn(3, 67, uint8_t(90)), 0);
        require(render(0.1) > 0.0001f, "matrix simultaneous held/sustained-note control");

        VDX7AudioProcessor::WorkingVoiceSnapshot snapshot;
        juce::String error;
        require(p->captureWorkingVoiceSnapshot(snapshot, error), "matrix init capture while sounding");
        const auto seed = vdx7InitVoice();
        require(!std::equal(snapshot.voice.begin(), snapshot.voice.begin() + 118, seed.begin())
            && VDX7VoiceData::getOperatorParameter(snapshot.voice.data(), snapshot.voice.size(),
                0, VDX7VoiceData::Parameter::coarse) == 2
            && VDX7VoiceData::getOperatorParameter(snapshot.voice.data(), snapshot.voice.size(),
                0, VDX7VoiceData::Parameter::fine) == 37
            && VDX7VoiceData::getOperatorParameter(snapshot.voice.data(), snapshot.voice.size(),
                0, VDX7VoiceData::Parameter::outputLevel) == 80,
                "matrix sounding source synthesis differs from Init, excluding its name");
        render(double(blockSize * 2) / sampleRate);
        require(p->initialiseVoiceFromUi(snapshot.voice, snapshot.program, snapshot.revision, error),
                "matrix init confirmation after intervening audio callbacks");
        VDX7UserBank::Voice actual;
        require(p->captureUserPatch(actual, error) && actual == vdx7InitVoice()
            && p->getCurrentPatchName() == "Init Preset" && p->isCurrentVoiceModified(),
                "matrix init bytes and dirty title exact");
        require(p->getControllerSettings() == controllers && p->getPlaySettings() == play
            && p->getPitchBendSettings() == bend && p->getMasterTune() == 7
            && p->getMidiInputChannel() == 3, "matrix init preserves performance and settings");
        render(0.1);
        midi.addEvent(juce::MidiMessage::controllerEvent(3, 64, 0), 0);
        midi.addEvent(juce::MidiMessage::noteOff(3, 60), blockSize / 2);
        midi.addEvent(juce::MidiMessage::noteOff(3, 64), blockSize - 1);
        midi.addEvent(juce::MidiMessage::noteOff(3, 67), blockSize - 1);
        render(2.0);
        require(quiet(), "matrix init leaves no stuck held/sustained note after releases");
        midi.addEvent(juce::MidiMessage::noteOn(3, 67, uint8_t(100)), blockSize - 1);
        require(render(0.25) > 0.0001f, "matrix fresh note works after active init");
        midi.addEvent(juce::MidiMessage::noteOff(3, 67), 0);
        render(2.0);
        require(quiet(), "matrix fresh init note retires");

        // The same processor restores a real serialized project round trip,
        // including an edited Init voice, then proves subsequent note delivery.
        set(*p, VDX7ParameterIDs::voiceParameter(VDX7VoiceData::VoiceParameter::feedback), 6);
        const auto edited = save(*p);
        p->setStateInformation(edited.getData(), int(edited.getSize()));
        require(p->captureUserPatch(actual, error)
            && VDX7VoiceData::getVoiceParameter(actual.data(), actual.size(),
                    VDX7VoiceData::VoiceParameter::feedback) == 6
            && p->getCurrentPatchName() == "Init Preset" && p->isCurrentVoiceModified(),
                "matrix edited init recall retains values and dirty provenance");
        render(0.25);
        midi.addEvent(juce::MidiMessage::noteOn(3, 72, uint8_t(100)), blockSize / 2);
        require(render(0.25) > 0.0001f, "matrix recalled edited init produces audio");
        midi.addEvent(juce::MidiMessage::noteOff(3, 72), blockSize - 1);
        render(2.0);
        require(quiet(), "matrix recalled edited init retires");
        p->releaseResources();
        ++cases;
    }
    require(cases == 12, "complete init audio matrix");
    std::cout << "PASS: 12 Init sample-rate/block cases, active/sustain release, fresh notes and edited recall\n";
}

static void testInitDialog(const juce::File& romFile)
{
    auto p = std::make_unique<VDX7AudioProcessor>(false);
    require(p->loadRomFromFile(romFile) && p->renameVoice("GUI SOURCE"), "init dialog source");
    auto editor = std::unique_ptr<VDX7AudioProcessorEditor>(
        static_cast<VDX7AudioProcessorEditor*>(p->createEditor()));
    const auto before = save(*p);
    juce::String failure;
    juce::MemoryBlock lateBefore;
    int phase = 0;
    std::function<void()> tick;
    tick = [&]
    {
        auto check = [&](bool ok, const char* message) { if (!ok && failure.isEmpty()) failure = message; };
        auto* modal = dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());
        if (phase == 0)
        {
            check(modal != nullptr && modal->getName() == "Init Preset?", "init confirmation dialog missing");
            if (modal) modal->exitModalState(0);
        }
        if (phase == 1)
        {
            check(save(*p) == before, "Cancel changed the working/project state");
            VDX7RegressionAccess::showInit(*editor);
        }
        if (phase == 2)
        {
            check(modal != nullptr, "second init confirmation missing");
            if (modal) modal->exitModalState(1);
        }
        if (phase == 3)
        {
            check(p->getCurrentPatchName() == "Init Preset" && p->isCurrentVoiceModified(),
                  "confirm callback did not initialise dirty voice");
            bool lcd = false;
            for (auto* child : editor->getChildren())
                if (auto* label = dynamic_cast<juce::Label*>(child))
                    lcd |= label->getText().contains("Init Preset *");
            check(lcd, "LCD lacks friendly init name and dirty marker");
            lateBefore = save(*p);
            VDX7RegressionAccess::showInit(*editor);
            editor.reset(); // Late confirmation must not dereference a destroyed editor.
        }
        if (phase == 4 && modal) modal->exitModalState(1);
        if (phase == 5) check(save(*p) == lateBefore, "late confirmation mutated state after editor close");
        if (++phase < 6) juce::Timer::callAfterDelay(80, tick);
        else juce::MessageManager::getInstance()->stopDispatchLoop();
    };
    VDX7RegressionAccess::showInit(*editor);
    juce::Timer::callAfterDelay(80, tick);
    juce::MessageManager::getInstance()->runDispatchLoop();
    if (failure.isNotEmpty()) throw std::runtime_error(failure.toStdString());
    std::cout << "PASS: real Init dialog cancel/confirm, LCD dirty title and editor-lifetime safety\n";
}

static std::pair<int, int> restoredPreRomVoiceValues(VDX7AudioProcessor& processor)
{
    const auto state = save(processor);
    auto xml = juce::AudioProcessor::getXmlFromBinary(state.getData(), int(state.getSize()));
    require(xml != nullptr, "decode restored no-ROM state");
    const auto tree = juce::ValueTree::fromXml(*xml);
    juce::MemoryBlock packedRam;
    require(packedRam.fromBase64Encoding(tree.getProperty("ram").toString()),
            "decode restored no-ROM RAM");
    const auto* bytes = static_cast<const uint8_t*>(packedRam.getData());
    return {
        VDX7VoiceData::getVoiceParameter(bytes, packedRam.getSize(),
            VDX7VoiceData::VoiceParameter::feedback),
        VDX7VoiceData::getOperatorParameter(bytes, packedRam.getSize(), 5,
            VDX7VoiceData::Parameter::outputLevel)
    };
}

static void testPreRomParameterEditsSurviveSave(const juce::File& romFile)
{
    const auto feedbackId = VDX7ParameterIDs::voiceParameter(
        VDX7VoiceData::VoiceParameter::feedback);
    const auto outputId = VDX7ParameterIDs::operatorParameter(5,
        VDX7VoiceData::Parameter::outputLevel);

    // Saving must not consume the pending edit before the first ROM can accept it.
    auto sameInstance = std::make_unique<VDX7AudioProcessor>(false);
    set(*sameInstance, feedbackId, 6.0f);
    set(*sameInstance, outputId, 42.0f);
    auto saved = save(*sameInstance);
    require(sameInstance->loadRomFromFile(romFile), "first ROM after no-ROM save");
    const auto sameInstanceValues = restoredPreRomVoiceValues(*sameInstance);
    require(sameInstanceValues.first == 6 && sameInstanceValues.second == 42,
            "same-instance first ROM load applies pre-save host edits");

    // Restoring a no-ROM project suppresses parameter callbacks by design;
    // explicit values therefore have to travel in DeferredVoiceEdits.
    auto reopened = std::make_unique<VDX7AudioProcessor>(false);
    reopened->setStateInformation(saved.getData(), int(saved.getSize()));
    require(reopened->loadRomFromFile(romFile), "first ROM after reopening no-ROM project");
    const auto reopenedValues = restoredPreRomVoiceValues(*reopened);
    require(reopenedValues.first == 6 && reopenedValues.second == 42,
            "reopened no-ROM project applies saved host edits on first ROM load");
    std::cout << "PASS: explicit pre-ROM host edits survive save and first ROM load\n";
}

static void testPreRomDeferredStateIsSerialized()
{
    const auto feedbackId = VDX7ParameterIDs::voiceParameter(
        VDX7VoiceData::VoiceParameter::feedback);
    const auto outputId = VDX7ParameterIDs::operatorParameter(5,
        VDX7VoiceData::Parameter::outputLevel);
    auto source = std::make_unique<VDX7AudioProcessor>(false);
    set(*source, feedbackId, 6.0f);
    set(*source, outputId, 42.0f);
    const auto saved = save(*source);

    auto verifyDeferredValues = [&](const juce::MemoryBlock& bytes)
    {
        auto xml = juce::AudioProcessor::getXmlFromBinary(bytes.getData(), int(bytes.getSize()));
        require(xml != nullptr, "decode no-ROM deferred project");
        const auto state = juce::ValueTree::fromXml(*xml);
        require(state.getProperty("ram").toString().isEmpty(), "no-ROM project has no packed RAM");
        const auto edits = state.getChildWithName("DeferredVoiceEdits");
        require(edits.isValid()
                && static_cast<int>(edits.getProperty("voice9", -1)) == 6
                && static_cast<int>(edits.getProperty("op113", -1)) == 42,
                "no-ROM project serializes explicit feedback and OP6 level edits");
    };
    verifyDeferredValues(saved);

    auto reopened = std::make_unique<VDX7AudioProcessor>(false);
    reopened->setStateInformation(saved.getData(), int(saved.getSize()));
    verifyDeferredValues(save(*reopened));
    const juce::TemporaryFile invalidRom(".bin");
    std::vector<uint8_t> image(VDX7Engine::kCombinedRomSize, 0);
    image.back() = 128;
    require(invalidRom.getFile().replaceWithData(image.data(), image.size()), "write pending rejection fixture");
    juce::String diagnostic;
    require(!reopened->loadRomFromFile(invalidRom.getFile(), &diagnostic)
        && diagnostic.contains("Bank 8, voice 32, byte 127")
        && !reopened->isRomLoaded(), "pending project rejects malformed combined image before boot");
    verifyDeferredValues(save(*reopened));
    std::cout << "PASS: no-ROM explicit voice edits survive save and state restore\n";
}

// Project restore preserves persistent data, not CPU stack/working tables or
// live voice ownership. In-place nonmutation tests below still compare all RAM.
static bool sameProjectRam(const juce::MemoryBlock& a, const juce::MemoryBlock& b)
{
    if (a.getSize() != 6144 || b.getSize() != 6144) return false;
    const auto* x = static_cast<const uint8_t*>(a.getData());
    const auto* y = static_cast<const uint8_t*>(b.getData());
    if (std::memcmp(x, y, 4096) != 0) return false;
    for (const int address : {0x20a9, 0x20aa, 0x20ab, 0x257d, 0x2311, 0x2312,
                              0x2328, 0x2329, 0x232e, 0x2330, 0x2332, 0x2334,
                              0x2336, 0x2338, 0x233a, 0x233c})
        if (x[address - 0x1000] != y[address - 0x1000]) return false;
    return true;
}

static void checkProjectRamOracle(const juce::MemoryBlock& source)
{
    require(sameProjectRam(source, source), "project RAM oracle positive control");
    auto mutant = source;
    auto* bytes = static_cast<uint8_t*>(mutant.getData());
    for (int i = 0; i < 4096; ++i)
    {
        bytes[i] ^= 1;
        require(!sameProjectRam(source, mutant), "project RAM oracle missed changed voice byte");
        bytes[i] ^= 1;
    }
    for (const int address : {0x20a9, 0x20aa, 0x20ab, 0x257d, 0x2311, 0x2312,
                              0x2328, 0x2329, 0x232e, 0x2330, 0x2332, 0x2334,
                              0x2336, 0x2338, 0x233a, 0x233c})
    {
        bytes[address - 0x1000] ^= 1;
        require(!sameProjectRam(source, mutant), "project RAM oracle missed setting loss");
        bytes[address - 0x1000] ^= 1;
    }
}

static void checkUserLibrary(const juce::File& romFile, const juce::File& imageFolder)
{
    juce::TemporaryFile temporary;
    const auto file = temporary.getFile();
    auto pStorage = std::make_unique<VDX7AudioProcessor>(false);
    auto& p = *pStorage;
    VDX7UserBank::Voice captured {};
    juce::String error;
    require(!p.captureUserPatch(captured, error), "capture requires ROM");
    require(p.loadRomFromFile(romFile), "USER test ROM");
    require(p.renameVoice("CAPTURED"), "rename source");
    {
        std::unique_ptr<juce::AudioProcessorEditor> editor(p.createEditor());
        juce::TextButton* saveButton = nullptr;
        bool userItem = false;
        for (auto* child : editor->getChildren())
        {
            if (auto* button = dynamic_cast<juce::TextButton*>(child))
                if (button->getButtonText() == "SAVE AS...") saveButton = button;
            if (auto* box = dynamic_cast<juce::ComboBox*>(child))
                userItem |= box->getItemText(box->indexOfItemId(9)) == "USER (load copy)";
        }
        require(saveButton && saveButton->isEnabled() && userItem, "USER GUI entry points");
        require(juce::Desktop::getInstance().getDisplays().getPrimaryDisplay() != nullptr,
                "SAVE AS GUI test requires desktop/display access (not a headless sandbox)");
        saveButton->onClick();
        auto* dialog = dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());
        require(dialog != nullptr, "SAVE AS dialog opens");
        require(dialog->getComboBoxComponent("action")->getSelectedItemIndex() == 0, "USER is default save action");
        require(dialog->getComboBoxComponent("slot")->getNumItems() == 32, "32 destination slots");
        require(dialog->getTextEditorContents("name") == "CAPTURED", "captured patch name in dialog");
        if (imageFolder != juce::File())
        {
            juce::FileOutputStream stream(imageFolder.getChildFile("VDX7-save-as.png"));
            require(stream.openedOk(), "save dialog screenshot file");
            require(juce::PNGImageFormat().writeImageToStream(dialog->createComponentSnapshot(dialog->getLocalBounds()), stream), "save dialog screenshot");
        }
        dialog->exitModalState(0); // Cancel: callback has no writes; editor destruction is safe.
        juce::TextButton* settings = nullptr;
        for (auto* child : editor->getChildren())
            if (auto* button = dynamic_cast<juce::TextButton*>(child))
                if (button->getButtonText() == "SETTINGS") settings = button;
        require(settings && settings->isEnabled(), "SETTINGS is connected");
        settings->onClick();
        auto* tuning = dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());
        require(tuning && tuning->getTextEditorContents("tuning") == juce::String(p.getMasterTune()),
                "SETTINGS shows current firmware tuning");
        require(tuning->getComboBoxComponent("channel")->getNumItems() == 17
                && tuning->getComboBoxComponent("channel")->getSelectedItemIndex() == p.getMidiInputChannel(),
                "SETTINGS has OMNI plus 16 channels");
        require(tuning->getComboBoxComponent("monoCorrection")
                && tuning->getComboBoxComponent("monoCorrection")->getNumItems() == 2
                && tuning->getComboBoxComponent("monoCorrection")->getSelectedItemIndex() == 0,
                "SETTINGS exposes native-default MONO correction choice");
        if (imageFolder != juce::File())
        {
            juce::FileOutputStream stream(imageFolder.getChildFile("VDX7-settings.png"));
            require(stream.openedOk() && juce::PNGImageFormat().writeImageToStream(
                tuning->createComponentSnapshot(tuning->getLocalBounds()), stream), "settings screenshot");
        }
        tuning->exitModalState(0);
        juce::TextButton* about = nullptr;
        for (auto* child : editor->getChildren())
            if (auto* button = dynamic_cast<juce::TextButton*>(child))
                if (button->getButtonText() == "ABOUT") about = button;
        require(about != nullptr, "ABOUT button exists");
        about->onClick();
        auto* credits = dynamic_cast<juce::DialogWindow*>(juce::Component::getCurrentlyModalComponent());
        require(credits != nullptr, "ABOUT opens");
        auto* panel = dynamic_cast<VDX7AboutPanel*>(credits->getContentComponent());
        require(panel && panel->hasVectorLogos(), "ABOUT embeds both vector logos");
        juce::TextButton* closeAbout = nullptr;
        bool sourceLink = false;
        for (auto* child : panel->getChildren())
        {
            require(panel->getLocalBounds().contains(child->getBounds()), "ABOUT content bounds");
            if (auto* link = dynamic_cast<juce::HyperlinkButton*>(child))
                sourceLink = link->getURL().toString(false) == "https://github.com/RobCZart82/VDX7-JUCE";
            if (auto* button = dynamic_cast<juce::TextButton*>(child)) closeAbout = button;
        }
        require(sourceLink && closeAbout, "ABOUT source link and close action present");
        if (imageFolder != juce::File())
        {
            juce::FileOutputStream stream(imageFolder.getChildFile("VDX7-about.png"));
            require(stream.openedOk() && juce::PNGImageFormat().writeImageToStream(
                credits->createComponentSnapshot(credits->getLocalBounds()), stream), "about screenshot");
            juce::FileOutputStream retina(imageFolder.getChildFile("VDX7-about-2x.png"));
            require(retina.openedOk() && juce::PNGImageFormat().writeImageToStream(
                panel->createComponentSnapshot(panel->getLocalBounds(), true, 2.0f), retina),
                "ABOUT double-resolution vector render");
        }
        editor.reset(); // About owns its assets/LAF and must not depend on the editor.
        require(panel->hasVectorLogos(), "ABOUT survives editor destruction");
        closeAbout->onClick();
        require(!credits->isCurrentlyModal(), "ABOUT OK closes modal state");
    }
    require(p.captureUserPatch(captured, error), "capture queued voice");
    const auto before = ram(save(p));
    VDX7UserBank::Snapshot expected;
    require(VDX7UserBank::load(file, expected).wasOk(), "empty library snapshot");
    require(VDX7UserBank::savePatch(file, expected, 7, captured, "USER ONE", false).wasOk(), "save USER copy");
    require(ram(save(p)) == before && p.hasUnexportedEdits(), "copy does not mutate working bank or dirty flag");
    require(p.renameVoice("LATER"), "edit after snapshot");
    require(VDX7UserBank::load(file, expected).wasOk(), "reopen library");
    require(VDX7UserBank::savePatch(file, expected, 12, captured, "USER TWO", false).wasOk(), "save immutable snapshot");
    require(p.setControllerSettingFromUi(0, 0, 42), "global before USER load");
    const auto controllers = p.getControllerSettings();
    require(p.loadUserBank(file, error), "USER load");
    require(p.getCurrentProgram() == 7 && p.getCurrentPatchName() == "USER ONE", "first occupied slot selected");
    require(p.getCurrentBank() == -1 && !p.hasUnexportedEdits(), "USER is independent clean CUSTOM copy");
    require(p.getControllerSettings() == controllers, "USER load preserves globals");
    VDX7UserBank::Voice loaded;
    require(p.captureUserPatch(loaded, error), "capture loaded USER");
    require(std::equal(captured.begin(), captured.begin() + 118, loaded.begin()), "saved voice bytes unchanged");
    auto state = save(p);
    auto restoredStorage = std::make_unique<VDX7AudioProcessor>(false);
    auto& restored = *restoredStorage;
    require(restored.loadRomFromFile(romFile), "restore USER ROM");
    restored.setStateInformation(state.getData(), int(state.getSize()));
    require(restored.getCurrentPatchName() == "USER ONE", "USER copy restores in project");
    require(restored.getControllerSettings() == controllers, "USER project globals restore");
    juce::MemoryBlock diskBefore, diskAfter;
    require(file.loadFileAsData(diskBefore), "read library bytes");
    require(p.renameVoice("WORKING"), "edit working copy");
    require(file.loadFileAsData(diskAfter) && diskBefore == diskAfter, "working edits do not autosave USER file");
    require(file.replaceWithText("damaged"), "corrupt test library");
    auto preserved = ram(save(p));
    require(!p.loadUserBank(file, error) && ram(save(p)) == preserved, "damaged USER does not replace working bank");
}

static void checkControllers(const juce::File& romFile)
{
    auto pStorage = std::make_unique<VDX7AudioProcessor>(false);
    auto& p = *pStorage;
    require(!p.setControllerSettingFromUi(0, 0, 50), "controller edit needs ROM");
    require(p.loadRomFromFile(romFile), "controller test ROM");
    require(!p.setMasterTuneFromUi(-257) && !p.setMasterTuneFromUi(256), "tuning bounds");
    const auto voicesBeforeTuning = ram(save(p));
    for (int value = -256; value <= 255; ++value)
    {
        require(p.setMasterTuneFromUi(value) && p.getMasterTune() == value, "all tuning values round-trip");
    }
    const auto tuned = ram(save(p));
    require(std::memcmp(voicesBeforeTuning.getData(), tuned.getData(), 4096) == 0
            && !p.hasUnexportedEdits(), "tuning preserves voice bank and dirty state");
    {
        require(p.setMidiInputChannelFromUi(16), "select stored MIDI channel");
        const auto state = save(p);
        auto restoredStorage = std::make_unique<VDX7AudioProcessor>(false);
        auto& restored = *restoredStorage;
        require(!restored.setMasterTuneFromUi(1), "tuning requires ROM");
        require(restored.loadRomFromFile(romFile), "tuning restore ROM");
        restored.setStateInformation(state.getData(), int(state.getSize()));
        require(restored.getMasterTune() == 255, "tuning project recall");
        require(restored.getMidiInputChannel() == 16, "MIDI input channel project recall");
        auto legacy = juce::ValueTree::fromXml(*juce::AudioProcessor::getXmlFromBinary(
            state.getData(), int(state.getSize())));
        legacy.removeProperty("midiInputChannel", nullptr);
        juce::MemoryBlock legacyBytes;
        juce::AudioProcessor::copyXmlToBinary(*legacy.createXml(), legacyBytes);
        restored.setStateInformation(legacyBytes.getData(), int(legacyBytes.getSize()));
        require(restored.getMidiInputChannel() == 0, "legacy state restores OMNI");
    }
    p.setMidiInputChannelFromUi(0);
    require(p.setMasterTuneFromUi(0), "reset tuning");
    require(!p.setPlaySettingFromUi(-1, 0) && !p.setPlaySettingFromUi(4, 0)
            && !p.setPlaySettingFromUi(0, 2) && !p.setPlaySettingFromUi(3, 100), "play setting bounds");
    for (int field = 0; field < 4; ++field)
    {
        require(p.setPlaySettingFromUi(field, field == 3 ? 63 : 1), "play setting accepted");
        require(p.getPlaySettings()[field] == (field == 3 ? 63 : 1), "play setting immediate capture");
    }
    {
        const auto state = save(p);
        auto restoredStorage = std::make_unique<VDX7AudioProcessor>(false);
        auto& restored = *restoredStorage;
        require(restored.loadRomFromFile(romFile), "play restore ROM");
        restored.setStateInformation(state.getData(), int(state.getSize()));
        require(restored.getPlaySettings() == p.getPlaySettings(), "play settings restore");
        require(!p.hasUnexportedEdits(), "play settings do not dirty voice bank");
    }
    require(p.setPlaySettingFromUi(0, 0), "return to poly");
    require(!p.setPitchBendSettingFromUi(-1, 2) && !p.setPitchBendSettingFromUi(2, 2)
            && !p.setPitchBendSettingFromUi(0, 13) && !p.setPitchBendSettingFromUi(1, -1), "bend validation");
    for (int field = 0; field < 2; ++field)
        for (int v : {0,12,3}) require(p.setPitchBendSettingFromUi(field, v), "bend settings");
    require(!p.hasUnexportedEdits(), "bend globals do not dirty voice");
    {
        auto state = save(p);
        auto otherStorage = std::make_unique<VDX7AudioProcessor>(false);
        auto& other = *otherStorage;
        require(other.loadRomFromFile(romFile), "bend restore ROM");
        other.setStateInformation(state.getData(), int(state.getSize()));
        require(other.getPitchBendSettings() == p.getPitchBendSettings(), "bend project restore");
    }
    const auto initial = ram(save(p));
    constexpr int offsets[] { 0, 2, 4, 6 };
    for (int c = 0; c < 4; ++c)
    {
        for (int v : { 0, 99, 37 + c })
            require(p.setControllerSettingFromUi(c, 0, v), "valid controller range");
        for (int mask = 0; mask < 8; ++mask)
        {
            for (int f = 1; f <= 3; ++f)
                require(p.setControllerSettingFromUi(c, f, (mask >> (f - 1)) & 1), "assignment edit");
            auto data = ram(save(p));
            const auto* bytes = static_cast<const uint8_t*>(data.getData());
            require((bytes[0x132e + offsets[c]] & 7) == mask, "exact firmware assignment bits");
            require(bytes[0x1336 + offsets[c]] == 37 + c, "exact firmware range location");
        }
    }
    const auto settings = p.getControllerSettings();
    const auto state = save(p);
    const auto changed = ram(state);
    for (size_t i = 0; i < changed.getSize(); ++i)
    {
        bool controllerByte = false;
        for (int offset : offsets)
            controllerByte |= i == size_t(0x132e + offset) || i == size_t(0x1336 + offset);
        if (!controllerByte)
            require(static_cast<const uint8_t*>(initial.getData())[i]
                        == static_cast<const uint8_t*>(changed.getData())[i], "controller edit isolates RAM fields");
    }
    require(!p.hasUnexportedEdits(), "global controls do not dirty voice bank");
    require(!p.setControllerSettingFromUi(-1, 0, 0)
            && !p.setControllerSettingFromUi(4, 0, 0)
            && !p.setControllerSettingFromUi(0, 4, 0)
            && !p.setControllerSettingFromUi(0, -1, 0)
            && !p.setControllerSettingFromUi(0, 0, 100)
            && !p.setControllerSettingFromUi(0, 0, -1)
            && !p.setControllerSettingFromUi(0, 1, 2), "invalid settings rejected");
    require(ram(save(p)) == changed, "invalid edits preserve RAM");
    p.prepareToPlay(48000, 256);
    juce::AudioBuffer<float> audio(2, 256);
    juce::MidiBuffer midi;
    for (int block = 0; block < 30; ++block) p.processBlock(audio, midi);
    require(p.getControllerSettings() == settings, "firmware retains settings while running");
    p.selectFactoryBank(1);
    save(p);
    require(p.getControllerSettings() == settings, "factory selection preserves globals");
    juce::TemporaryFile exported;
    juce::String error;
    require(p.exportSyx(exported.getFile(), true, error), "controller test bank export");
    p.setControllerSettingFromUi(0, 0, 12);
    require(p.loadSyxFromFile(exported.getFile(), &error), "controller test bank import");
    require(p.getControllerSettings()[0] == 12, "bank SysEx does not restore performance globals");

    // Existing full-RAM project format carries settings, including missing-ROM resaves.
    auto xml = juce::AudioProcessor::getXmlFromBinary(state.getData(), int(state.getSize()));
    auto missingState = juce::ValueTree::fromXml(*xml);
    missingState.setProperty("romPath", "", nullptr);
    missingState.setProperty("midiInputChannel", 12, nullptr);
    juce::MemoryBlock missingData;
    juce::AudioProcessor::copyXmlToBinary(*missingState.createXml(), missingData);
    auto missingStorage = std::make_unique<VDX7AudioProcessor>(false);
    auto& missing = *missingStorage;
    missing.setStateInformation(missingData.getData(), int(missingData.getSize()));
    require(!missing.isRomLoaded(), "deliberate missing ROM");
    require(missing.getMidiInputChannel() == 12, "missing-ROM channel recall");
    require(missing.setMidiInputChannelFromUi(9), "edit channel while ROM missing");
    require(!missing.setControllerSettingFromUi(0, 0, 1), "missing ROM preserves pending globals");
    const auto resaved = save(missing);
    auto restoredStorage = std::make_unique<VDX7AudioProcessor>(false);
    auto& restored = *restoredStorage;
    restored.setStateInformation(resaved.getData(), int(resaved.getSize()));
    require(restored.loadRomFromFile(romFile), "restore global controller RAM");
    require(restored.getControllerSettings() == settings, "missing-ROM round trip restores controllers");
    require(restored.getMidiInputChannel() == 9, "missing-ROM resave keeps edited channel");
    require(p.getControllerSettings()[0] == 12, "instances have independent controllers");

    // Each MIDI controller must actually reach firmware modulation, not just change UI/RAM.
    bool allControllersAudible = true;
    for (int c = 0; c < 4; ++c)
    for (int assignment = 1; assignment <= 3; ++assignment)
    {
        std::array<std::vector<float>, 2> renders;
        for (int enabled = 0; enabled <= 1; ++enabled)
        {
            auto synthStorage = std::make_unique<VDX7AudioProcessor>(false);
            auto& synth = *synthStorage;
            require(synth.loadRomFromFile(romFile), "controller audio ROM");
            synth.prepareToPlay(48000, 256);
            for (int source = 0; source < 4; ++source)
                for (int f = 1; f <= 3; ++f) synth.setControllerSettingFromUi(source, f, 0);
            for (int f = 1; f <= 3; ++f) synth.setControllerSettingFromUi(c, f, f == assignment ? 1 : 0);
            synth.setControllerSettingFromUi(c, 0, 0);
            set(synth, VDX7ParameterIDs::voiceParameter(VDX7VoiceData::VoiceParameter::pitchModSensitivity), 7);
            set(synth, VDX7ParameterIDs::voiceParameter(VDX7VoiceData::VoiceParameter::lfoSpeed), 50);
            for (int op = 0; op < 6; ++op)
                set(synth, VDX7ParameterIDs::operatorParameter(op,
                    VDX7VoiceData::Parameter::amplitudeModSensitivity), 3);
            const int input = assignment == 3 ? 64 : 127;
            for (int block = 0; block < 100; ++block)
            {
                // Change range after controller input and note-on. No fresh input
                // arrives after block 4: cached firmware modulation must refresh.
                if (block == 40)
                {
                    synth.setControllerSettingFromUi(c, 0, enabled ? 99 : 0);
                    // Equal refresh handshakes in both renders: differences must
                    // come from modulation, not from different CPU event schedules.
                    synth.setControllerSettingFromUi(c, assignment, 0);
                    synth.setControllerSettingFromUi(c, assignment, 1);
                }
                if (block == 4)
                {
                    midi.addEvent(juce::MidiMessage::noteOn(1, 60, uint8_t(100)), 0);
                    constexpr int cc[] { 1, 4, 2 };
                    midi.addEvent(c == 3 ? juce::MidiMessage::channelPressureChange(1, input)
                        : juce::MidiMessage::controllerEvent(1, cc[c], input), 0);
                }
                synth.processBlock(audio, midi);
                renders[enabled].insert(renders[enabled].end(), audio.getReadPointer(0),
                                        audio.getReadPointer(0) + audio.getNumSamples());
            }
            const auto runtime = ram(save(synth));
            require(static_cast<const uint8_t*>(runtime.getData())[0x1337 + 2 * c] == input * 2,
                    "settings refresh preserves raw controller input");
            const auto scaled = static_cast<const uint8_t*>(runtime.getData())[0x132f + 2 * c];
            require(enabled ? scaled > 0 : scaled == 0, "held controller recalculates scaled firmware input");
        }
        double difference = 0;
        for (size_t i = 0; i < renders[0].size(); ++i)
        {
            require(std::isfinite(renders[0][i]) && std::isfinite(renders[1][i]), "finite controller audio");
            const double delta = renders[0][i] - renders[1][i];
            difference += delta * delta;
        }
        std::cout << "Controller " << c << " assignment " << assignment
                  << " audio difference: " << difference << '\n';
        allControllersAudible &= difference > 0.00001;
    }
    require(allControllersAudible, "controller range changes rendered firmware audio");
}

static std::vector<uint8_t> syntheticLegacyBank()
{
    std::vector<uint8_t> bank(4096,0);
    for (int slot = 0; slot < 32; ++slot)
        std::fill_n(bank.begin() + slot * 128 + 118,10,uint8_t('L'));
    bank[74] = 127;                  // OP2 EG L3 in the first voice.
    bank[128] = 127;                 // OP6 EG R1 in the second voice.
    bank[128 + 101] = 100;           // OP1 fine in the second voice.
    bank[31 * 128 + 24] = 127;       // OP5 EG L4 in the last voice.
    return bank;
}

static void testLegacyPendingProjectState()
{
    const auto bank = syntheticLegacyBank();
    auto source = std::make_unique<VDX7AudioProcessor>(false);
    const auto initial = save(*source);
    auto xml = juce::AudioProcessor::getXmlFromBinary(initial.getData(),int(initial.getSize()));
    require(xml != nullptr,"legacy pending state XML");
    auto tree = juce::ValueTree::fromXml(*xml);
    juce::MemoryBlock memory(VDX7Engine::kRamStateSize,true);
    std::memcpy(memory.getData(),bank.data(),bank.size());
    tree.setProperty("ram",memory.toBase64Encoding(),nullptr);
    tree.setProperty("romPath",juce::String(),nullptr);
    tree.setProperty("romIdentity",juce::String(),nullptr);
    juce::MemoryBlock state;
    juce::AudioProcessor::copyXmlToBinary(*tree.createXml(),state);
    auto reopened = std::make_unique<VDX7AudioProcessor>(false);
    reopened->setStateInformation(state.getData(),int(state.getSize()));
    require(ram(save(*reopened)) == memory,"legacy raw values survive pending project restore without ROM");
    std::cout << "PASS: legacy pending project state retains raw EG/fine bytes (no ROM)\n";
}

static void testLegacyProcessorImport(const juce::File& romFile)
{
    const auto bank = syntheticLegacyBank();
    const auto message = VDX7Sysex::encode(bank);
    require(message.size() == 4104,"legacy synthetic VMEM encoder");
    juce::TemporaryFile file(".syx");
    require(file.getFile().replaceWithData(message.data(),message.size()),"legacy import fixture");
    auto source = std::make_unique<VDX7AudioProcessor>(false);
    require(source->loadRomFromFile(romFile),"legacy processor test ROM");
    juce::String error;
    require(source->loadSyxFromFile(file.getFile(),&error),"legacy complete bank import");
    auto checkPacked = [&](const juce::MemoryBlock& state) {
        const auto memory = ram(state);
        require(memory.getSize() == VDX7Engine::kRamStateSize
                && std::memcmp(memory.getData(),bank.data(),bank.size()) == 0,
                "processor import/publication/project save preserve raw bank bytes");
    };
    for (int slot : {0,1,31})
    {
        source->selectProgramFromUi(slot);
        source->synchroniseOperatorParametersFromEngine();
        checkPacked(save(*source));
        VDX7AudioProcessor::SyxExportSnapshot single;
        require(source->captureSyxExportSnapshot(false,single,error),"legacy single export capture");
        std::vector<uint8_t> decoded;
        require(VDX7Sysex::decode(single.message(),decoded)
                && std::equal(decoded.begin(),decoded.end(),bank.begin() + slot * 128),
                "processor single export retains raw legacy values");
    }
    VDX7AudioProcessor::SyxExportSnapshot full;
    require(source->captureSyxExportSnapshot(true,full,error) && full.message() == message,
            "processor bank export preserves the complete input message");
    const auto state = save(*source);
    auto restored = std::make_unique<VDX7AudioProcessor>(false);
    restored->setStateInformation(state.getData(),int(state.getSize()));
    require(restored->isRomLoaded(),"legacy restored processor has firmware");
    checkPacked(save(*restored));

    // A checksum-valid invalid value remains a transactional rejection.
    auto bad = message;
    bad[6 + 14] = 100; // Output level: no legacy exception.
    unsigned checksum = 0;
    for (std::size_t i = 6; i < bad.size()-2; ++i) checksum += bad[i];
    bad[bad.size()-2] = static_cast<uint8_t>((128-(checksum&127))&127);
    require(file.getFile().replaceWithData(bad.data(),bad.size()),"legacy negative fixture");
    const auto before = ram(save(*restored));
    require(!restored->loadSyxFromFile(file.getFile(),&error),"reject invalid checksum-valid bank after legacy import");
    require(ram(save(*restored)) == before,"failed import preserves legacy RAM transactionally");
    std::cout << "PASS: legacy import, passive sync, single/bank export, project restore and negative import\n";
}

static void testPendingFactoryCatalog()
{
    auto processor = std::make_unique<VDX7AudioProcessor>(false);
    auto empty = save(*processor);
    auto xml = juce::AudioProcessor::getXmlFromBinary(empty.getData(), int(empty.getSize()));
    auto tree = juce::ValueTree::fromXml(*xml);
    require(!tree.hasProperty("factoryBankMask"), "first no-ROM save does not freeze an unknown catalog");
    VDX7FactoryBanks::Snapshot banks;
    banks.image.resize(32768, 0);
    banks.mask = 4;
    banks.image[2*4096+14] = 75;
    VDX7FactoryBanks::writeState(tree, banks);
    juce::MemoryBlock state;
    juce::AudioProcessor::copyXmlToBinary(*tree.createXml(), state);
    processor->setStateInformation(state.getData(), int(state.getSize()));
    const auto preserved = save(*processor);
    auto savedXml = juce::AudioProcessor::getXmlFromBinary(preserved.getData(), int(preserved.getSize()));
    VDX7FactoryBanks::Snapshot restored;
    bool present = false;
    require(VDX7FactoryBanks::readState(juce::ValueTree::fromXml(*savedXml), restored, present)
        && present && restored.image == banks.image && restored.mask == banks.mask,
        "missing firmware retains complete project catalog");
    for (int mutation = 0; mutation < 5; ++mutation)
    {
        auto bad = tree.createCopy();
        if (mutation == 0) bad.removeProperty("factoryBankMask", nullptr);
        if (mutation == 1) bad.setProperty("factoryBankMask", 256, nullptr);
        if (mutation == 2) bad.setProperty("factoryBanks", "broken", nullptr);
        if (mutation == 3) bad.setProperty("factoryBanks", "-1.", nullptr);
        if (mutation == 4) bad.setProperty("ram", "2147483647.", nullptr);
        juce::AudioProcessor::copyXmlToBinary(*bad.createXml(), state);
        processor->setStateInformation(state.getData(), int(state.getSize()));
        require(save(*processor) == preserved, "invalid catalog cannot replace pending project");
    }
}

static void testFactoryBankFolder(const juce::File& rom, const juce::File& sourceFolder)
{
    // Private local data only; nothing from these user files enters the repository.
    const auto scan = VDX7FactoryBanks::scan(sourceFolder);
    require(scan.banks.mask == 255, "local eight reference banks recognised");
    juce::MemoryBlock firmware;
    require(rom.loadFileAsData(firmware) && firmware.getSize() >= 16384, "private firmware fixture");
    juce::TemporaryFile firmwareFile(".rom");
    require(firmwareFile.getFile().replaceWithData(firmware.getData(), 16384), "firmware-only local fixture");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getNonexistentChildFile("vdx7-private-library", {}, false);
    struct Cleanup { juce::File folder; ~Cleanup() { folder.deleteRecursively(); } } cleanup {folder};
    require(folder.createDirectory().wasOk(), "private isolated bank folder");
    auto first = VDX7Sysex::encode(std::vector<uint8_t>(scan.banks.image.begin()+2*4096, scan.banks.image.begin()+3*4096));
    const auto renamed = folder.getChildFile("not-rom2a.SYX");
    require(renamed.replaceWithData(first.data(), first.size()), "renamed reference fixture");
    auto processor = std::make_unique<VDX7AudioProcessor>(false);
    require(processor->loadRomFromFile(firmwareFile.getFile()), "firmware without combined banks");
    require(!processor->hasFactoryVoices(), "firmware-only starts with disabled slots");
    juce::String report;
    const auto initialRam = ram(save(*processor));
    require(processor->refreshFactoryBanks(folder, report), "scan partial local folder");
    require(!processor->refreshFactoryBanks(renamed, report) && processor->hasFactoryBank(2), "invalid folder leaves catalog intact");
    auto automatic = std::make_unique<VDX7AudioProcessor>(false, folder);
    require(automatic->loadRomFromFile(firmwareFile.getFile()) && automatic->hasFactoryBank(2)
        && !automatic->hasFactoryBank(0) && automatic->getCurrentBank() == 2,
        "first firmware-only load automatically scans folder and selects first available slot");
    require(ram(save(*processor)) == initialRam, "refresh preserves working RAM");
    for (int i = 0; i < 8; ++i) require(processor->hasFactoryBank(i) == (i == 2), "only recognised slot enabled");
    require(!processor->selectFactoryBank(0) && processor->selectFactoryBank(2), "missing bank rejected, recognised bank selectable");
    processor->selectProgramFromUi(7);
    save(*processor); // commit the bank selection before changing every field
    for (int op = 0; op < 6; ++op)
        for (int p = 0; p < VDX7VoiceData::kParameterCount; ++p)
        {
            const auto parameter = static_cast<VDX7VoiceData::Parameter>(p);
            const int lo = VDX7VoiceData::parameterMinimum(parameter), hi = VDX7VoiceData::parameterMaximum(parameter);
            set(*processor, VDX7ParameterIDs::operatorParameter(op, parameter), float(lo + (op*17+p*3)%(hi-lo+1)));
        }
    for (int p = 0; p < VDX7VoiceData::kVoiceParameterCount; ++p)
    {
        const auto parameter = static_cast<VDX7VoiceData::VoiceParameter>(p);
        const int lo = VDX7VoiceData::voiceParameterMinimum(parameter), hi = VDX7VoiceData::voiceParameterMaximum(parameter);
        set(*processor, VDX7ParameterIDs::voiceParameter(parameter), float(lo+(p*7)%(hi-lo+1)));
    }
    require(processor->renameVoice("LAST EDIT"), "latest patch name");
    const auto state = save(*processor); // no intervening processBlock
    const auto editedRam = ram(state);
    require(renamed.deleteFile(), "remove isolated library file");
    require(processor->refreshFactoryBanks(folder, report) && !processor->hasFactoryVoices(), "removed library disables slots");
    require(ram(save(*processor)) == editedRam && processor->hasUnexportedEdits(), "refresh cannot erase latest patch or dirty flag");
    const auto changedFolderBank = VDX7Sysex::encode(std::vector<uint8_t>(scan.banks.image.begin(), scan.banks.image.begin()+4096));
    require(folder.getChildFile("rom2a.syx").replaceWithData(changedFolderBank.data(), changedFolderBank.size()), "different local folder generation");
    std::vector<uint8_t> combined(49152, 0); // Synthetic legacy bank data with the private firmware.
    std::memcpy(combined.data(), firmware.getData(), 16384);
    juce::TemporaryFile combinedFile(".rom");
    require(combinedFile.getFile().replaceWithData(combined.data(), combined.size()), "isolated combined-image fixture");
    auto combinedProcessor = std::make_unique<VDX7AudioProcessor>(false, folder);
    require(combinedProcessor->loadRomFromFile(combinedFile.getFile()), "valid legacy combined fixture");
    require(std::memcmp(ram(save(*combinedProcessor)).getData(), scan.banks.image.data(), 4096) == 0,
        "fresh combined-image working RAM uses overlaid ROM1A, not superseded legacy bytes");
    auto restored = std::make_unique<VDX7AudioProcessor>(false, folder);
    restored->setStateInformation(state.getData(), int(state.getSize()));
    require(restored->hasFactoryBank(2) && !restored->hasFactoryBank(0), "project catalog independent of absent local files");
    require(restored->getCurrentPatchName() == "LAST EDIT" && restored->getCurrentProgram() == 7,
        "last-edited patch name/program restored");
    require(sameProjectRam(editedRam, ram(save(*restored))), "complete latest patch persistent RAM restored");
    require(restored->setMonoCorrectionFromUi(true), "partial catalog MONO correction reboot");
    require(restored->hasFactoryBank(2) && !restored->hasFactoryBank(0)
        && sameProjectRam(editedRam, ram(save(*restored))), "MONO reboot preserves partial mask and edited sound");
    require(restored->setMonoCorrectionFromUi(false), "restore native MONO policy");
    const auto beforeInvalid = save(*restored);
    auto malformedXml = juce::AudioProcessor::getXmlFromBinary(state.getData(), int(state.getSize()));
    auto malformed = juce::ValueTree::fromXml(*malformedXml);
    malformed.setProperty("factoryBankMask", 256, nullptr);
    juce::MemoryBlock malformedState;
    juce::AudioProcessor::copyXmlToBinary(*malformed.createXml(), malformedState);
    restored->setStateInformation(malformedState.getData(), int(malformedState.getSize()));
    require(save(*restored) == beforeInvalid, "invalid catalog cannot replace loaded project");
    auto missing = juce::ValueTree::fromXml(*malformedXml);
    missing.setProperty("romPath", folder.getChildFile("missing.rom").getFullPathName(), nullptr);
    juce::MemoryBlock missingState;
    juce::AudioProcessor::copyXmlToBinary(*missing.createXml(), missingState);
    auto pending = std::make_unique<VDX7AudioProcessor>(false, folder);
    pending->setStateInformation(missingState.getData(), int(missingState.getSize()));
    require(!pending->isProjectReady(), "missing firmware leaves project pending");
    require(!pending->refreshFactoryBanks(folder, report), "refresh blocked during pending restore");
    const auto resavedMissing = save(*pending);
    pending = std::make_unique<VDX7AudioProcessor>(false, folder);
    pending->setStateInformation(resavedMissing.getData(), int(resavedMissing.getSize()));
    require(pending->loadRomFromFile(firmwareFile.getFile()), "matching firmware resolves pending catalog");
    require(pending->hasFactoryBank(2) && !pending->hasFactoryBank(0)
        && sameProjectRam(editedRam, ram(save(*pending))), "missing ROM resave preserves catalog and latest patch");
    require(restored->selectFactoryBank(2), "project's preserved factory bank remains usable");
    const auto selected = ram(save(*restored));
    require(std::memcmp(selected.getData(), scan.banks.image.data()+2*4096, 4096) == 0,
        "bank selection uses project's unchanged reference payload");
    // Reference identification is content-based; the private source folder
    // need not contain any particular filename (or filename case).
    juce::TemporaryFile customImport(".syx");
    require(customImport.getFile().replaceWithData(changedFolderBank.data(), changedFolderBank.size()),
            "content-derived ROM1A custom import fixture");
    require(restored->loadSyxFromFile(customImport.getFile()), "normal SYX remains custom");
    require(restored->getCurrentBank() == -1, "normal import does not silently become factory selection");
    require(restored->renameVoice("CUSTOM NEW"), "new custom voice");
    const auto custom = save(*restored);
    auto customRestored = std::make_unique<VDX7AudioProcessor>(false);
    customRestored->setStateInformation(custom.getData(), int(custom.getSize()));
    require(customRestored->getCurrentPatchName() == "CUSTOM NEW"
        && sameProjectRam(ram(custom), ram(save(*customRestored))), "custom sound also recalled independently");
    std::cout << "PASS: private eight-bank identities, partial folder, last edits, absent-file catalog recall and custom recall\n";
}

static void testReservedExportAcknowledgement(const juce::File& rom)
{
    auto processor = std::make_unique<VDX7AudioProcessor>(false);
    require(processor->loadRomFromFile(rom), "export acknowledgement ROM fixture");
    juce::TemporaryFile input(".syx"), output(".syx");
    for (const uint8_t reserved : { uint8_t(0), uint8_t(0x40) })
    {
        std::vector<uint8_t> bank(4096, 0);
        bank[13] = reserved; // Valid reserved VMEM bits have no VCED field.
        const auto message = VDX7Sysex::encode(bank);
        require(!message.empty() && input.getFile().replaceWithData(message.data(), message.size()),
                "synthetic export acknowledgement bank");
        require(processor->loadSyxFromFile(input.getFile()) && processor->renameVoice("EXPORT"),
                "edit synthetic bank voice");
        require(processor->hasUnexportedEdits(), "export dirty positive control");
        const auto before = ram(save(*processor));
        juce::String error;
        require(processor->exportSyx(output.getFile(), false, error), "single voice export succeeds");
        require(!processor->hasUnexportedEdits(), "single export acknowledges reserved and canonical voices");
        require(ram(save(*processor)) == before, "export preserves original reserved VMEM bytes");

        require(processor->renameVoice("CAPTURE"), "edit before snapshot");
        VDX7AudioProcessor::SyxExportSnapshot snapshot;
        require(processor->captureSyxExportSnapshot(false, snapshot, error), "capture single export");
        require(processor->renameVoice("LATER"), "real later edit");
        require(processor->exportSyxSnapshot(output.getFile(), snapshot, error)
                && processor->hasUnexportedEdits(), "later edit remains dirty after old snapshot export");
        require(processor->exportSyx(output.getFile(), true, error) && !processor->hasUnexportedEdits(),
                "bank export acknowledges current bytes");
        require(processor->renameVoice("IO FAIL"), "edit before failed write");
        require(!processor->exportSyx(output.getFile().getChildFile("missing/out.syx"), false, error)
                && processor->hasUnexportedEdits(), "failed export never acknowledges edits");
    }
    std::cout << "PASS: reserved VMEM single export, canonical control, unchanged RAM, later edits and failed I/O\n";
}

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    try
    {
        if ((argc == 2 || argc == 3) && juce::String(argv[1]) == "--sound-mode-admission")
        {
            testSoundModeAdmission(argc == 3 ? juce::File(argv[2]) : juce::File());
            return 0;
        }
        if (argc == 4 && juce::String(argv[1]) == "--compatibility-fingerprint")
        {
            compatibilityFingerprint(juce::File(argv[2]), juce::File(argv[3]));
            return 0;
        }
        if (argc == 3 && juce::String(argv[1]) == "--export-acknowledgement")
        {
            testReservedExportAcknowledgement(juce::File(argv[2]));
            return 0;
        }
        if (argc == 2 && juce::String(argv[1]) == "--pre-rom-state-state-only")
        {
            testInitUnavailable();
            testInvalidCombinedRomDiagnostic();
            testPendingFactoryCatalog();
            testPreRomDeferredStateIsSerialized();
            testLegacyPendingProjectState();
            return 0;
        }
        if (argc == 3 && juce::String(argv[1]) == "--init-preset")
        {
            testInitUnavailable();
            testInitPreset(juce::File(argv[2]));
            return 0;
        }
        if (argc == 3 && juce::String(argv[1]) == "--init-preset-gui")
        {
            testInitDialog(juce::File(argv[2]));
            return 0;
        }
        if (argc == 3 && juce::String(argv[1]) == "--init-preset-audio-matrix")
        {
            testInitAudioMatrix(juce::File(argv[2]));
            return 0;
        }
        if (argc == 4 && juce::String(argv[1]) == "--factory-bank-library")
        {
            testPendingFactoryCatalog();
            testFactoryBankFolder(juce::File(argv[2]), juce::File(argv[3]));
            return 0;
        }
        if (argc == 3 && juce::String(argv[1]) == "--legacy-bank-compatibility")
        {
            testLegacyPendingProjectState();
            testLegacyProcessorImport(juce::File(argv[2]));
            return 0;
        }
        if (argc == 3 && juce::String(argv[1]) == "--pre-rom-state")
        {
            testPreRomParameterEditsSurviveSave(juce::File(argv[2]));
            return 0;
        }
        auto originalStorage = std::make_unique<VDX7AudioProcessor>(false);
        auto& original = *originalStorage;
        {
            auto noRomStorage = std::make_unique<VDX7AudioProcessor>(false);
            auto& noRom = *noRomStorage;
            std::unique_ptr<juce::AudioProcessorEditor> editor(noRom.createEditor());
            int saveButtons = 0;
            for (auto* child : editor->getChildren())
            {
                if (auto* button = dynamic_cast<juce::TextButton*>(child))
                    if (button->getButtonText() == "SAVE AS...")
                    {
                        ++saveButtons;
                        require(!button->isEnabled(), "Save As disabled without ROM");
                    }
                if (auto* box = dynamic_cast<juce::ComboBox*>(child))
                    if (box->getName() == "Algorithm")
                        require(!box->isEnabled(), "Algorithm disabled without ROM");
            }
            require(saveButtons == 1, "one persistent Save As button");
        }
        const auto explicitRom = juce::SystemStats::getEnvironmentVariable("VDX7_TEST_ROM_PATH", {});
        const juce::File testRomFile(explicitRom);
        if (explicitRom.isEmpty() || !testRomFile.existsAsFile())
        {
            std::cout << "SKIP: explicit user ROM required for processor integration tests\n";
            return 77;
        }
        require(original.loadRomFromFile(testRomFile), "explicit local test ROM");
        testInitPreset(testRomFile);
        testReservedExportAcknowledgement(testRomFile);
        testPreRomParameterEditsSurviveSave(testRomFile);
        require(original.getParameters().size() == 148, "148 host parameters");
        for (int op = 0; op < 6; ++op)
            for (int p = 0; p < 15; ++p)
            {
                const auto id = VDX7ParameterIDs::operatorParameter(
                    op, static_cast<VDX7VoiceData::Parameter>(p));
                require(original.parameters().getParameter(id)->getParameterIndex()
                            == 3 + op * 15 + p, "legacy parameter index changed");
            }
        if (!original.isRomLoaded())
        {
            std::cout << "SKIP: user ROM required for processor integration tests\n";
            return 77;
        }

        original.prepareToPlay(48000, 256);
        testLegacyProcessorImport(testRomFile);
        checkControllers(juce::File(original.getRomPath()));
        checkUserLibrary(juce::File(original.getRomPath()), argc > 1 ? juce::File(argv[1]) : juce::File());
        // Check patch/host coherence without creating an editor.
        original.selectProgramFromUi(3);
        auto state = save(original);
        auto bank = ram(state);
        // N3: a well-sized project RAM block can still contain invalid VMEM.
        // Probe an unselected voice so host parameter publication cannot repair it.
        for (const bool deferRom : {false, true})
        for (const bool legacy : {false, true})
        {
            auto probe = std::make_unique<VDX7AudioProcessor>(false);
            auto xml = juce::AudioProcessor::getXmlFromBinary(state.getData(), int(state.getSize()));
            auto tree = juce::ValueTree::fromXml(*xml);
            if (legacy) tree.removeAllChildren(nullptr);
            if (deferRom) tree.setProperty("romPath", "", nullptr);
            else require(probe->loadRomFromFile(testRomFile), "N3 loaded fixture");
            juce::MemoryBlock validState;
            juce::AudioProcessor::copyXmlToBinary(*tree.createXml(), validState);
            probe->setStateInformation(validState.getData(), int(validState.getSize()));
            const auto before = save(*probe);
            for (const auto mutation : std::array<std::pair<int, uint8_t>, 3>{{{0,100},{12,0x78},{117,49}}})
            {
                auto badRam = bank;
                static_cast<uint8_t*>(badRam.getData())[31 * 128 + mutation.first] = mutation.second;
                auto badTree = tree.createCopy();
                badTree.setProperty("ram", badRam.toBase64Encoding(), nullptr);
                badTree.setProperty("midiInputChannel", 9, nullptr);
                juce::MemoryBlock badState;
                juce::AudioProcessor::copyXmlToBinary(*badTree.createXml(), badState);
                probe->setStateInformation(badState.getData(), int(badState.getSize()));
                require(save(*probe) == before,
                        "invalid packed project RAM must preserve loaded or pending state transactionally");
            }
        }
        require(original.getCurrentProgram() == 3, "pending program saved");
        const auto* voice = static_cast<const uint8_t*>(bank.getData()) + 3 * 128;
        for (int p = 0; p < VDX7VoiceData::kVoiceParameterCount; ++p)
        {
            const auto parameter = static_cast<VDX7VoiceData::VoiceParameter>(p);
            require(juce::roundToInt(value(original, VDX7ParameterIDs::voiceParameter(parameter)))
                        == VDX7VoiceData::getVoiceParameter(voice, 128, parameter),
                    "program sync without editor");
        }

        // Exercise all packed fields, then save before running another block.
        for (int op = 0; op < 6; ++op)
            for (int p = 0; p < VDX7VoiceData::kParameterCount; ++p)
            {
                const auto parameter = static_cast<VDX7VoiceData::Parameter>(p);
                const int lo = VDX7VoiceData::parameterMinimum(parameter);
                const int hi = VDX7VoiceData::parameterMaximum(parameter);
                set(original, VDX7ParameterIDs::operatorParameter(op, parameter),
                    float(lo + (op * 13 + p * 7) % (hi - lo + 1)));
            }
        for (int p = 0; p < VDX7VoiceData::kVoiceParameterCount; ++p)
        {
            const auto parameter = static_cast<VDX7VoiceData::VoiceParameter>(p);
            const int lo = VDX7VoiceData::voiceParameterMinimum(parameter);
            const int hi = VDX7VoiceData::voiceParameterMaximum(parameter);
            set(original, VDX7ParameterIDs::voiceParameter(parameter),
                float(lo + (p * 11) % (hi - lo + 1)));
        }
        state = save(original);
        auto restoredStorage = std::make_unique<VDX7AudioProcessor>(false);
        auto& restored = *restoredStorage;
        restored.setStateInformation(state.getData(), int(state.getSize()));
        require(restored.getCurrentProgram() == 3, "program restore");
        const auto restoredRam = ram(save(restored));
        const auto savedRam = ram(state);
        checkProjectRamOracle(savedRam);
        require(sameProjectRam(savedRam, restoredRam), "persistent RAM round trip before rendering");
        for (auto* parameter : original.getParameters())
        {
            auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(parameter);
            require(ranged != nullptr, "ranged parameter");
            require(std::abs(ranged->getValue()
                     - restored.parameters().getParameter(ranged->paramID)->getValue()) < 0.0001f,
                    "parameter state round trip");
        }

        // Reloading the UI must not discard a fresh edit while transport is stopped.
        require(restored.hasUnexportedEdits(), "dirty state survives project restore");
        require(restored.renameVoice("VDX TEST"), "rename voice");
        require(restored.getCurrentPatchName() == "VDX TEST", "name snapshot");
        require(!restored.renameVoice("TOO LONG NAME") && !restored.renameVoice(""), "invalid name rejected");
        auto beforeCopy = ram(save(restored));
        require(!restored.pasteOperator(1), "paste without clipboard rejected");
        require(restored.copyOperator(0) && restored.pasteOperator(5), "copy OP1 to OP6");
        auto afterCopy = ram(save(restored));
        const auto* a = static_cast<const uint8_t*>(beforeCopy.getData());
        const auto* b = static_cast<const uint8_t*>(afterCopy.getData());
        for (size_t i=0;i<afterCopy.getSize();++i)
            require(b[i] == (i>=3*128 && i<3*128+17 ? a[i+5*17] : a[i]),
                    "operator paste preserves other fields");
        juce::TemporaryFile singleFile(".syx"), bankFile(".syx"), badFile(".syx");
        juce::String error;
        require(restored.exportSyx(singleFile.getFile(),false,error), "single voice export");
        require(singleFile.getFile().getSize()==163 && !restored.hasUnexportedEdits(), "single export acknowledges voice");
        require(restored.renameVoice("EDIT AGAIN"), "second edit");
        restored.selectProgramFromUi(4);
        save(restored);
        require(!restored.isCurrentVoiceModified() && restored.hasUnexportedEdits(), "other voice remains dirty");
        auto beforeImport=ram(save(restored));
        require(restored.loadSyxFromFile(singleFile.getFile(),&error), "single voice import");
        auto afterImport=ram(save(restored));
        a=static_cast<const uint8_t*>(beforeImport.getData());
        b=static_cast<const uint8_t*>(afterImport.getData());
        for (size_t i=0;i<afterImport.getSize();++i)
            if (i<4*128 || i>=5*128) require(a[i]==b[i], "single import preserves other slots and system RAM");
        require(restored.getCurrentPatchName()=="VDX TEST", "single voice name imported");
        require(restored.hasUnexportedEdits(), "single import preserves other dirty flags");
        require(restored.exportSyx(bankFile.getFile(),true,error), "bank export");
        require(bankFile.getFile().getSize()==4104 && !restored.hasUnexportedEdits(), "bank export acknowledges all voices");
        // The round-trip oracle must describe bankFile, before the deliberate
        // edits below exercise immutable asynchronous export snapshots.
        const auto exportedBank = ram(save(restored));
        // Model the asynchronous file-chooser interval: capture first, then
        // apply a host automation edit through an audio callback before writing.
        VDX7AudioProcessor::SyxExportSnapshot patchSnapshot;
        require(restored.captureSyxExportSnapshot(false, patchSnapshot, error), "capture patch export snapshot");
        require(patchSnapshot.message().size() == VDX7Sysex::kVoiceMessageSize,
                "patch snapshot has one complete VCED message");
        const auto levelId = VDX7ParameterIDs::operatorParameter(0, VDX7VoiceData::Parameter::outputLevel);
        const auto levelBeforeEdit = juce::roundToInt(value(restored, levelId));
        set(restored, levelId, levelBeforeEdit == 0 ? 1 : levelBeforeEdit - 1);
        juce::AudioBuffer<float> exportAudio(2, 256);
        juce::MidiBuffer exportMidi;
        restored.prepareToPlay(48000, 256);
        restored.processBlock(exportAudio, exportMidi);
        require(restored.getCurrentProgram() == patchSnapshot.program(),
                "host edit leaves selected program unchanged during export dialog");
        VDX7AudioProcessor::SyxExportSnapshot editedPatch;
        require(restored.captureSyxExportSnapshot(false, editedPatch, error)
                && editedPatch.message() != patchSnapshot.message(),
                "host automation changes live patch after snapshot capture");
        juce::TemporaryFile snapshotPatchFile(".syx");
        require(restored.exportSyxSnapshot(snapshotPatchFile.getFile(), patchSnapshot, error),
                "write captured patch snapshot");
        juce::MemoryBlock writtenPatch;
        require(snapshotPatchFile.getFile().loadFileAsData(writtenPatch)
                && writtenPatch.getSize() == patchSnapshot.message().size()
                && std::memcmp(writtenPatch.getData(), patchSnapshot.message().data(), writtenPatch.getSize()) == 0,
                "patch export writes the pre-dialog snapshot, not live RAM");
        require(restored.hasUnexportedEdits(), "post-snapshot patch edit remains marked unexported");

        VDX7AudioProcessor::SyxExportSnapshot bankSnapshot;
        require(restored.captureSyxExportSnapshot(true, bankSnapshot, error), "capture bank export snapshot");
        require(bankSnapshot.message().size() == VDX7Sysex::kBankMessageSize,
                "bank snapshot has one complete VMEM message");
        const auto levelAfterPatchEdit = juce::roundToInt(value(restored, levelId));
        set(restored, levelId, levelAfterPatchEdit == 0 ? 1 : levelAfterPatchEdit - 1);
        exportAudio.clear(); exportMidi.clear();
        restored.processBlock(exportAudio, exportMidi);
        VDX7AudioProcessor::SyxExportSnapshot editedBank;
        require(restored.captureSyxExportSnapshot(true, editedBank, error)
                && editedBank.message() != bankSnapshot.message(),
                "host automation changes live bank after snapshot capture");
        juce::TemporaryFile snapshotBankFile(".syx");
        require(restored.exportSyxSnapshot(snapshotBankFile.getFile(), bankSnapshot, error),
                "write captured bank snapshot");
        juce::MemoryBlock writtenBank;
        require(snapshotBankFile.getFile().loadFileAsData(writtenBank)
                && writtenBank.getSize() == bankSnapshot.message().size()
                && std::memcmp(writtenBank.getData(), bankSnapshot.message().data(), writtenBank.getSize()) == 0,
                "bank export writes the pre-dialog snapshot, not live RAM");
        require(restored.hasUnexportedEdits(), "post-snapshot bank edit remains marked unexported");
        const auto afterSnapshotEdits = ram(save(restored));
        require(std::memcmp(exportedBank.getData(), afterSnapshotEdits.getData(), 4096) != 0,
                "snapshot edits must differ from the original exported bank");
        require(restored.renameVoice("TEMP"), "edit before bank restore");
        require(restored.loadSyxFromFile(bankFile.getFile(),&error), "bank import");
        auto importedBank=ram(save(restored));
        require(std::memcmp(exportedBank.getData(),importedBank.getData(),4096)==0,"bank file round trip");
        require(badFile.getFile().replaceWithText("not sysex"), "invalid fixture write");
        require(!restored.loadSyxFromFile(badFile.getFile(),&error), "invalid import rejected");
        require(ram(save(restored))==importedBank,"invalid import preserves RAM");
        require(restored.renameVoice("UNSAVED"), "edit before failed export");
        require(!restored.exportSyx(badFile.getFile().getChildFile("missing/out.syx"),true,error)
                && restored.hasUnexportedEdits(), "failed export retains dirty flag");

        const auto speed = VDX7ParameterIDs::voiceParameter(VDX7VoiceData::VoiceParameter::lfoSpeed);
        set(restored, speed, 47);
        {
            std::unique_ptr<juce::AudioProcessorEditor> editor(restored.createEditor());
            require(editor->getWidth() == 1200 && editor->getHeight() == 925,
                    "Default editor includes extra chassis height");
            require(juce::roundToInt(value(restored, speed)) == 47, "editor erased pending automation");
            int switchIndex = 0;
            for (auto* child : editor->getChildren())
                if (auto* slider = dynamic_cast<juce::Slider*>(child))
                    if (bool(slider->getProperties().getWithDefault("vdx7SyncSwitch", false)))
                    {
                        require(switchIndex < 2, "Unexpected sync switch");
                        const auto id = VDX7ParameterIDs::voiceParameter(switchIndex++ == 0
                            ? VDX7VoiceData::VoiceParameter::oscillatorKeySync
                            : VDX7VoiceData::VoiceParameter::lfoKeySync);
                        const auto original = value(restored, id);
                        require(slider->getSliderStyle() == juce::Slider::LinearVertical,
                                "Sync switch must move vertically");
                        require(slider->getMinimum() == 0 && slider->getMaximum() == 1
                                && slider->getInterval() == 1, "Sync has exactly two positions");
                        for (int position : { 0, 1 })
                        {
                            set(restored, id, float(position));
                            require(slider->getValue() == position, "Automation updates sync switch");
                            slider->setValue(1 - position, juce::sendNotificationSync);
                            require(value(restored, id) == 1 - position, "Switch updates existing parameter");
                        }
                        set(restored, id, original);
                    }
            require(switchIndex == 2, "Two sync switches present");
            juce::Slider* modeSwitch = nullptr;
            for (auto* child : editor->getChildren())
                if (auto* slider = dynamic_cast<juce::Slider*>(child))
                    if (bool(slider->getProperties().getWithDefault("vdx7ModeSwitch", false)))
                        modeSwitch = slider;
            require(modeSwitch != nullptr, "Horizontal oscillator switch exists");
            require(modeSwitch->getSliderStyle() == juce::Slider::LinearHorizontal
                    && modeSwitch->getInterval() == 1, "Oscillator switch is binary/horizontal");
            const auto modeID = VDX7ParameterIDs::operatorParameter(
                0, VDX7VoiceData::Parameter::oscillatorMode);
            const auto originalMode = value(restored, modeID);
            for (int position : { 0, 1 })
            {
                set(restored, modeID, float(position));
                require(modeSwitch->getValue() == position, "Mode automation updates switch");
                modeSwitch->setValue(1 - position, juce::sendNotificationSync);
                require(value(restored, modeID) == 1 - position, "Switch updates oscillator mode");
            }
            set(restored, modeID, originalMode);
            for (const int width : { 960, 1440, 1600 })
            {
                editor->setSize(width, juce::roundToInt(width * 1110.0 / 1440.0));
                int lcdSelectors = 0;
                const float scale = float(width) / 1440.0f;
                int operatorEnvelopeControls = 0;
                for (auto* child : editor->getChildren())
                    if (auto* slider = dynamic_cast<juce::Slider*>(child))
                        if (slider->getName().startsWith("Operator envelope "))
                        {
                            ++operatorEnvelopeControls;
                            require(slider->getHeight() >= 168 * scale,
                                    "operator envelope uses expanded vertical travel");
                            require(slider->getBottom() <= 796 * scale + 1,
                                    "operator envelope leaves room for value and keyboard");
                        }
                require(operatorEnvelopeControls == 8, "all eight expanded envelope controls");
                int pitchControls = 0;
                for (auto* child : editor->getChildren())
                    if (auto* slider = dynamic_cast<juce::Slider*>(child))
                        if (slider->getName().startsWith("Pitch envelope ")) {
                            ++pitchControls;
                            require(slider->getHeight() >= 73 * scale, "pitch faders taller");
                            // JUCE insets the drawing area by the thumb radius;
                            // the component/hit area extends below the artwork.
                            // Our fader renderer clamps the cap inside that area.
                            const auto drawingBounds = slider->getLookAndFeel()
                                .getSliderLayout(*slider).sliderBounds.translated(
                                    slider->getX(), slider->getY());
                            require(drawingBounds.getBottom() <= 488 * scale + 1,
                                    "pitch fader artwork leaves room for value labels");
                        }
                require(pitchControls == 8, "eight expanded pitch faders");
                const juce::Rectangle<float> lcdArea(422 * scale, 190 * scale,
                                                      505 * scale, 86 * scale);
                for (auto* child : editor->getChildren())
                    if (auto* box = dynamic_cast<juce::ComboBox*>(child))
                        if (bool(box->getProperties().getWithDefault("vdx7LcdCombo", false)))
                        {
                            ++lcdSelectors;
                            require(lcdArea.contains(box->getBounds().toFloat()),
                                    "LCD selector outside display");
                            require(box->findColour(juce::ComboBox::backgroundColourId).isTransparent(),
                                    "LCD selector obscures display background");
                        }
                require(lcdSelectors == 2, "Exactly two integrated LCD selectors");
                VDX7AlgorithmView* diagram=nullptr;
                for (auto* child:editor->getChildren())
                    if (auto* view=dynamic_cast<VDX7AlgorithmView*>(child)) diagram=view;
                require(diagram!=nullptr,"Algorithm view exists");
                juce::ComboBox* algorithmBox = nullptr;
                juce::TextButton* previous = nullptr;
                juce::TextButton* next = nullptr;
                int headerButtons = 0;
                int headerBottom = -1;
                for (auto* child : editor->getChildren())
                {
                    if (auto* box = dynamic_cast<juce::ComboBox*>(child))
                        if (box->getName() == "Algorithm") algorithmBox = box;
                    if (auto* button = dynamic_cast<juce::TextButton*>(child))
                    {
                        if (bool(button->getProperties().getWithDefault("vdx7WideHeader", false)))
                        {
                            ++headerButtons;
                            if (headerBottom < 0) headerBottom = button->getBottom();
                            require(headerBottom == button->getBottom(), "header buttons share lower alignment");
                            require(button->getX() >= 893 * scale,
                                    "header actions leave branding area clear");
                        }
                        if (button->getButtonText() == "<") previous = button;
                        if (button->getButtonText() == ">") next = button;
                        if (button->getButtonText() == "UTILITY")
                            require(412 * scale - button->getRight() >= 27 * scale - 1,
                                    "UTILITY has clear gap before LCD frame");
                        if (button->getButtonText() == "SAVE AS...")
                            require(button->isEnabled(), "Save As enabled with ROM");
                    }
                    if (auto* label = dynamic_cast<juce::Label*>(child))
                        require(label->getText() != "ALGO", "duplicate algorithm encoder removed");
                }
                require(algorithmBox && algorithmBox->getNumItems() == 32,
                        "numbered 32-algorithm selector");
                require(headerButtons == 5, "all five header actions remain available");
                require(previous && next, "LCD navigation buttons present");
                require(previous->getY() > int(180 * scale) && next->getY() > int(180 * scale),
                        "preset arrows moved out of header into LCD row");
                require(!previous->getBounds().intersects(next->getBounds()), "separate LCD arrows");
                for (auto* arrow : { previous, next })
                {
                    require(bool(arrow->getProperties().getWithDefault("vdx7LcdArrow", false)),
                            "LCD arrow uses integrated display style");
                    require(lcdArea.contains(arrow->getBounds().toFloat()), "LCD arrow contained in display");
                    for (auto* child : editor->getChildren())
                        if (auto* box = dynamic_cast<juce::ComboBox*>(child))
                            if (bool(box->getProperties().getWithDefault("vdx7LcdCombo", false)))
                                require(!arrow->getBounds().intersects(box->getBounds()),
                                        "LCD arrow does not overlap selector hit area");
                }
                restored.selectProgramFromUi(0);
                save(restored);
                previous->onClick();
                save(restored);
                require(restored.getCurrentProgram() == 31, "LCD previous wraps 01 to 32");
                next->onClick();
                save(restored);
                require(restored.getCurrentProgram() == 0, "LCD next wraps 32 to 01");
                const auto algoID=VDX7ParameterIDs::voiceParameter(VDX7VoiceData::VoiceParameter::algorithm);
                for (int algorithm=1;algorithm<=32;++algorithm)
                {
                    set(restored,algoID,float(algorithm));
                    require(diagram->algorithm()==algorithm,"Algorithm parameter updates diagram");
                    require(algorithmBox->getSelectedId() == algorithm, "automation updates dropdown");
                    auto beforeSelection=ram(save(restored));
                    for (int op=0;op<6;++op)
                    {
                        const auto bounds=diagram->nodeBounds(op);
                        require(diagram->getLocalBounds().toFloat().contains(bounds),"Node fits diagram");
                        require(diagram->operatorAt(bounds.getCentre())==op,"Node hit test");
                        diagram->onOperatorSelected(op);
                        require(modeSwitch->getValue() == value(restored,
                            VDX7ParameterIDs::operatorParameter(op,
                                VDX7VoiceData::Parameter::oscillatorMode)),
                            "Mode switch follows selected operator");
                        require(diagram->selectedOperator()==op,"Diagram selection updates editor");
                        for (int other=op+1;other<6;++other)
                            require(!bounds.intersects(diagram->nodeBounds(other)),"Nodes do not overlap");
                    }
                    require(beforeSelection==ram(save(restored)),"Selecting node does not edit voice RAM");
                }
                for (int algorithm = 32; algorithm >= 1; --algorithm)
                {
                    algorithmBox->setSelectedId(algorithm, juce::sendNotificationSync);
                    require(juce::roundToInt(value(restored, algoID)) == algorithm,
                            "dropdown updates existing host parameter");
                    require(diagram->algorithm() == algorithm, "dropdown updates diagram immediately");
                    const auto packed = ram(save(restored));
                    const auto* selectedVoice = static_cast<const uint8_t*>(packed.getData())
                        + restored.getCurrentProgram() * 128;
                    require(VDX7VoiceData::getVoiceParameter(selectedVoice, 128,
                        VDX7VoiceData::VoiceParameter::algorithm) == algorithm,
                        "dropdown commits to firmware voice RAM");
                }
                set(restored,algoID,4);
                juce::TextButton* performanceTab = nullptr;
                juce::TextButton* editTab = nullptr;
                VDX7PerformancePanel* performance = nullptr;
                for (auto* child : editor->getChildren())
                {
                    if (auto* panel = dynamic_cast<VDX7PerformancePanel*>(child)) performance = panel;
                    if (auto* button = dynamic_cast<juce::TextButton*>(child))
                    {
                        if (button->getButtonText() == "PERFORMANCE") performanceTab = button;
                        if (button->getButtonText() == "EDIT") editTab = button;
                    }
                }
                require(performanceTab && editTab && performance, "performance view exists");
                // Earlier exhaustive algorithm sweeps deliberately queued many
                // program reloads without audio. Let the host consume them.
                {
                    juce::AudioBuffer<float> audio(2, 256);
                    juce::MidiBuffer midi;
                    for (int block = 0; block < 4000; ++block) restored.processBlock(audio, midi);
                }
                require(!performance->isVisible(), "editor starts in edit view");
                performanceTab->onClick();
                require(performance->isVisible() && !modeSwitch->isVisible(), "performance replaces operator controls");
                require(previous->isVisible() && next->isVisible() && algorithmBox->isVisible(),
                        "performance keeps LCD navigation and algorithm");
                int ranges = 0, assignments = 0, bendFields = 0, playFields = 0;
                const auto voiceBeforePerformance = ram(save(restored));
                for (auto* child : performance->getChildren())
                {
                    require(performance->getLocalBounds().contains(child->getBounds())
                            && !child->getBounds().isEmpty(), "performance control bounds");
                    if (auto* box = dynamic_cast<juce::ComboBox*>(child))
                    {
                        if (!box->getName().startsWith("Pitch bend"))
                        {
                            const int field = box->getName() == "Play mode" ? 0
                                : box->getName() == "Portamento mode" ? 1
                                : box->getName() == "Glissando" ? 2 : 3;
                            const float groupWidth = performance->getWidth() * 0.83f / 3;
                            require(field == 0 ? box->getRight() < groupWidth
                                               : box->getX() > 2 * groupWidth,
                                    "play and portamento controls stay in their visual groups");
                            box->setSelectedId(2, juce::sendNotificationSync);
                            if (restored.getPlaySettings()[field] != 1)
                                std::cerr << "Play GUI field " << field << " name " << box->getName()
                                          << " selected " << box->getSelectedId() << " actual " << restored.getPlaySettings()[field] << '\n';
                            require(restored.getPlaySettings()[field] == 1, "play GUI binding");
                            ++playFields;
                            continue;
                        }
                        const int field = box->getName() == "Pitch bend range" ? 0 : 1;
                        require(box->getNumItems() == 13, "bend choices 0-12");
                        box->setSelectedId(6, juce::sendNotificationSync);
                        require(restored.getPitchBendSettings()[field] == 5, "bend GUI writes firmware");
                        ++bendFields;
                    }
                    if (auto* slider = dynamic_cast<juce::Slider*>(child))
                    {
                        slider->setValue(25 + ranges, juce::sendNotificationSync);
                        require(restored.getControllerSettings()[ranges * 4] == 25 + ranges,
                                "performance range knob writes firmware setting");
                        ++ranges;
                    }
                    if (auto* button = dynamic_cast<juce::ToggleButton*>(child))
                    {
                        const int c = assignments / 3, f = assignments % 3 + 1;
                        for (bool enabled : { false, true })
                        {
                            button->setToggleState(enabled, juce::dontSendNotification);
                            button->onClick();
                            require(restored.getControllerSettings()[c * 4 + f] == int(enabled),
                                    "performance assignment writes firmware setting");
                        }
                        ++assignments;
                    }
                }
                require(ranges == 4 && assignments == 12, "complete four-controller matrix");
                require(bendFields == 2, "two pitch-bend selectors");
                require(playFields == 4, "four play/portamento selectors");
                const auto afterPerformance = ram(save(restored));
                require(std::memcmp(voiceBeforePerformance.getData(), afterPerformance.getData(), 4096) == 0,
                        "performance UI preserves voice bank");
                restored.setControllerSettingFromUi(0, 0, 61);
                performance->refresh();
                for (auto* child : performance->getChildren())
                    if (auto* slider = dynamic_cast<juce::Slider*>(child))
                        if (slider->getName() == "Controller 0 range")
                            require(slider->getValue() == 61, "performance refresh reads firmware state");
                if (argc > 1)
                {
                    const auto path = juce::File(argv[1]).getChildFile("VDX7-performance-" + juce::String(width) + ".png");
                    auto stream = path.createOutputStream();
                    require(stream && stream->setPosition(0) && stream->truncate().wasOk(), "performance snapshot file");
                    require(juce::PNGImageFormat().writeImageToStream(
                        editor->createComponentSnapshot(editor->getLocalBounds()), *stream), "performance render");
                }
                editTab->onClick();
                require(!performance->isVisible() && modeSwitch->isVisible(), "return to edit view");
                for (auto* child : editor->getChildren())
                    if (child->isVisible())
                        require(!child->getBounds().isEmpty()
                                && editor->getLocalBounds().contains(child->getBounds()),
                                "visible control outside editor or missing bounds");
                if (argc > 1)
                {
                    auto path = juce::File(argv[1]).getChildFile(
                        "VDX7-v0.6.6-" + juce::String(width) + ".png");
                    auto stream = path.createOutputStream();
                    require(stream != nullptr, "snapshot file");
                    require(stream->setPosition(0) && stream->truncate().wasOk(), "snapshot reset");
                    juce::PNGImageFormat png;
                    require(png.writeImageToStream(
                        editor->createComponentSnapshot(editor->getLocalBounds()), *stream),
                        "snapshot render");
                }
            }
        }

        if (argc>1)
        {
            juce::Image sheet(juce::Image::RGB,960,1312,true);
            juce::Graphics g(sheet);
            g.fillAll(juce::Colour(0xff0b191f));
            for (int a=1;a<=32;++a)
            {
                const int x=((a-1)%4)*240, y=((a-1)/4)*164;
                VDX7AlgorithmView view;
                view.setSize(200,124);
                view.setState(a,(a-1)%6,7);
                g.setColour(juce::Colour(0xffe0eef0));
                g.setFont(juce::Font(juce::FontOptions(14.0f)));
                g.drawText("ALGORITHM "+juce::String(a),x+12,y+4,210,24,juce::Justification::centredLeft);
                g.drawImageAt(view.createComponentSnapshot(view.getLocalBounds()),x+12,y+28);
            }
            auto file=juce::File(argv[1]).getChildFile("VDX7-v0.6.6-algorithms.png");
            auto stream=file.createOutputStream();
            require(stream && stream->setPosition(0) && stream->truncate().wasOk(),"Algorithm sheet file");
            require(juce::PNGImageFormat().writeImageToStream(sheet,*stream),"Algorithm sheet render");
        }

        {
            auto renderWheel=[](float value)
            {
                juce::Image image(juce::Image::ARGB,48,138,true);
                juce::Graphics graphics(image);
                VDX7MechanicalDrawing::wheel(graphics,{0,0,48,138},value,false);
                return image;
            };
            auto a=renderWheel(0.30f), b=renderWheel(0.31f), repeated=renderWheel(0.30f);
            int movingRibPixels=0;
            for (int y=0;y<138;++y) for (int x=0;x<48;++x)
            {
                require(a.getPixelAt(x,y)==repeated.getPixelAt(x,y),"Wheel rendering is deterministic");
                if (x<5 || x>42) require(a.getPixelAt(x,y)==b.getPixelAt(x,y),"Wheel frame is stationary");
                // This region excludes the cyan stripe at these two positions.
                if (x>12 && x<35 && y>25 && y<60 && a.getPixelAt(x,y)!=b.getPixelAt(x,y))
                    ++movingRibPixels;
            }
            require(movingRibPixels>20,"Actual rib texture moves, not only the marker");
        }
        if (argc>1)
        {
            juce::Image sheet(juce::Image::RGB,800,320,true);
            juce::Graphics g(sheet); g.fillAll(juce::Colour(0xff102026));
            for (int frame=0;frame<9;++frame)
            {
                const float x=20.0f+frame*85.0f;
                VDX7MechanicalDrawing::wheel(g,{x,35,64,220},frame/8.0f,false);
                g.setColour(juce::Colours::white);
                g.setFont(juce::Font(juce::FontOptions(12.0f)));
                g.drawText(juce::String(frame*12.5f,1)+"%",int(x),10,64,20,juce::Justification::centred);
            }
            VDX7MechanicalDrawing::faderCap(g,{45,275,90,38},false,false);
            VDX7MechanicalDrawing::faderCap(g,{175,275,90,38},true,false);
            VDX7MechanicalDrawing::faderCap(g,{305,275,90,38},true,true);
            auto file=juce::File(argv[1]).getChildFile("VDX7-v0.6.6-wheel-frames.png");
            auto stream=file.createOutputStream();
            require(stream && stream->setPosition(0) && stream->truncate().wasOk(),"Wheel sheet file");
            require(juce::PNGImageFormat().writeImageToStream(sheet,*stream),"Wheel sheet render");
        }
        // A legacy/RAM-only state must restore fields absent from its parameter tree.
        auto legacyXml = juce::AudioProcessor::getXmlFromBinary(state.getData(), int(state.getSize()));
        auto legacy = juce::ValueTree::fromXml(*legacyXml);
        legacy.removeAllChildren(nullptr);
        juce::MemoryBlock legacyState;
        juce::AudioProcessor::copyXmlToBinary(*legacy.createXml(), legacyState);
        restored.setStateInformation(legacyState.getData(), int(legacyState.getSize()));
        require(sameProjectRam(ram(state), ram(save(restored))), "RAM-only persistent state restoration");

        // Run a factory voice through real firmware without opening an audio device.
        auto renderStorage = std::make_unique<VDX7AudioProcessor>(false);
        auto& render = *renderStorage;
        require(render.loadRomFromFile(testRomFile), "explicit render test ROM");
        for (const double rate : { 44100.0, 48000.0, 96000.0 })
        for (const int size : { 64, 128, 256 })
        {
            render.prepareToPlay(rate, size);
            juce::AudioBuffer<float> audio(2, size);
            juce::MidiBuffer midi;
            float peak = 0.0f;
            for (int block = 0; block < int(rate) / size; ++block)
            {
                if (block == 20)
                    midi.addEvent(juce::MidiMessage::noteOn(1, 60, uint8_t(100)), 0);
                render.processBlock(audio, midi);
                peak = std::max(peak, audio.getMagnitude(0, 0, size));
                for (int ch = 0; ch < 2; ++ch)
                    for (int sample = 0; sample < size; ++sample)
                        require(std::isfinite(audio.getSample(ch, sample)), "non-finite audio");
            }
            require(peak > 0.00001f, "silent factory voice render");
            midi.addEvent(juce::MidiMessage::allNotesOff(1), 0);
            render.processBlock(audio, midi);
        }
        std::cout << "PASS: legacy indices, headless program sync, 145 voice values, RAM/state round trip, "
                     "32 diagrams and all node hit tests at three sizes, nonmutating operator selection, "
                     "rename, copy/paste isolation, single/bank file export/import, failed I/O protection, dirty tracking, "
                     "RAM-only restore, stopped-transport edit, editor bounds, non-silent finite "
                     "44.1/48/96 kHz rendering at 64/128/256 samples\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
