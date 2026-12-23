#include "VDX7Engine.h"
#include "VDX7RomLoadMessage.h"
#include "VDX7FirmwareValidation.h"
#include <iostream>
#include <memory>
#include <stdexcept>
#include <fstream>

static void require(bool condition, const char* message)
{ if (!condition) throw std::runtime_error(message); }
int main(int argc, char** argv)
{
    try
    {
        auto engine = std::make_unique<VDX7Engine>();
        VDX7Engine::RomLoadDiagnostic diagnostic;
        using Code = VDX7Engine::RomLoadDiagnostic::Code;
        require(vdx7RomLoadMessage(diagnostic).empty(), "success has no failure message");
        diagnostic.code = Code::invalidInput;
        require(vdx7RomLoadMessage(diagnostic).find("Invalid ROM input") != std::string::npos,
            "input category message");
        diagnostic.code = Code::firmwareRejected;
        require(vdx7RomLoadMessage(diagnostic).starts_with("ROM firmware was rejected")
            && vdx7RomLoadMessage(diagnostic).find("DX7 Mk I v1.8") != std::string::npos,
            "firmware rejection is not reported as wrong size");
        diagnostic.code = Code::bootFailed;
        require(vdx7RomLoadMessage(diagnostic).starts_with("ROM firmware could not be started")
            && vdx7RomLoadMessage(diagnostic).find("DX7 Mk I v1.8") != std::string::npos,
            "boot failure is not reported as malformed factory data");
        std::vector<uint8_t> image(VDX7Engine::kCombinedRomSize, 0);
        for (int slot : {0, 31, 32, 255})
        {
            image[VDX7Engine::kFirmwareSize + slot * 128 + 12] = 120;
            require(!engine->loadRomImage(image.data(), image.size(), nullptr, 0, &diagnostic), "combined rejected");
            require(diagnostic.code == VDX7Engine::RomLoadDiagnostic::Code::invalidFactoryData
                && diagnostic.voice.voice == static_cast<std::size_t>(slot)
                && diagnostic.voice.byte == 12 && !engine->isLoaded(), "bounded field diagnosis before boot");
            require(vdx7RomLoadMessage(diagnostic).find("Invalid ROM factory data: Bank ") == 0
                && vdx7RomLoadMessage(diagnostic).find("detune encoding") != std::string::npos,
                "factory rejection retains shared field details");
            image[VDX7Engine::kFirmwareSize + slot * 128 + 12] = 0;
        }
        require(!engine->loadRomImage(nullptr, image.size(), nullptr, 0, &diagnostic)
            && diagnostic.code == VDX7Engine::RomLoadDiagnostic::Code::invalidInput
            && diagnostic.voice.ok(), "null input clears stale details");
        std::vector<uint8_t> companion(VDX7Engine::kFactoryVoicesSize, 0);
        companion.back() = 128;
        require(!engine->loadRomImage(image.data(), VDX7Engine::kFirmwareSize,
            companion.data(), companion.size(), &diagnostic)
            && diagnostic.code == VDX7Engine::RomLoadDiagnostic::Code::invalidFactoryData
            && diagnostic.voice.voice == 255 && diagnostic.voice.byte == 127,
            "direct companion semantic error");
        require(!engine->loadRomImage(image.data(), VDX7Engine::kFirmwareSize,
            companion.data(), companion.size() - 1, &diagnostic)
            && diagnostic.code == VDX7Engine::RomLoadDiagnostic::Code::invalidInput,
            "partial companion rejected before access");
        std::vector<uint8_t> emptyFirmware(VDX7Engine::kFirmwareSize, 0);
        require(!VDX7FirmwareValidation::resetVectorInRom(nullptr, emptyFirmware.size())
            && !VDX7FirmwareValidation::resetVectorInRom(emptyFirmware.data(), emptyFirmware.size() - 1),
            "vector validation rejects null/partial input before access");
        for (unsigned address = 0; address <= 0xffff; ++address)
        {
            emptyFirmware[emptyFirmware.size() - 2] = uint8_t(address >> 8);
            emptyFirmware[emptyFirmware.size() - 1] = uint8_t(address);
            require(VDX7FirmwareValidation::resetVectorInRom(emptyFirmware.data(), emptyFirmware.size())
                == (address >= 0xc000), "all 65536 reset-vector boundary controls");
        }
        for (uint8_t fill : {uint8_t(0), uint8_t(255)})
        {
            std::fill(emptyFirmware.begin(), emptyFirmware.end(), fill);
            require(!engine->loadRomImage(emptyFirmware.data(), emptyFirmware.size(), nullptr, 0, &diagnostic)
                && diagnostic.code == Code::firmwareRejected && !engine->isLoaded(),
                "blank or erased firmware rejected before boot");
        }
        // Non-uniform images bypass the blank-image guard, but cannot cold-boot
        // from RAM/peripherals. Check zero and the ROM lower-bound predecessor.
        emptyFirmware[0] = 1;
        for (unsigned address : {0u, 0xbfffu})
        {
            emptyFirmware[VDX7Engine::kFirmwareSize - 2] = uint8_t(address >> 8);
            emptyFirmware[VDX7Engine::kFirmwareSize - 1] = uint8_t(address);
            require(!engine->loadRomImage(emptyFirmware.data(), emptyFirmware.size(), nullptr, 0, &diagnostic)
                && diagnostic.code == Code::firmwareRejected && !engine->isLoaded(),
                "non-uniform firmware with reset vector below ROM rejected");
        }
        if (argc == 2)
        {
            // Opt-in local firmware prefix only; never copies private bank data.
            std::ifstream file(argv[1], std::ios::binary);
            std::vector<uint8_t> firmware(VDX7Engine::kFirmwareSize);
            require(bool(file.read(reinterpret_cast<char*>(firmware.data()), firmware.size())),
                "read local firmware prefix");
            require(engine->loadRomImage(firmware.data(), firmware.size(), nullptr, 0, &diagnostic)
                && diagnostic.code == VDX7Engine::RomLoadDiagnostic::Code::none,
                "valid load clears diagnostic");
            std::vector<uint8_t> before, after;
            require(engine->saveRam(before), "capture loaded RAM");
            const int program = engine->currentProgram(), bank = engine->currentBank();
            const auto voices = engine->factoryVoices();
            auto invalidVector = firmware;
            invalidVector[VDX7Engine::kFirmwareSize - 2] = 0xbf;
            invalidVector[VDX7Engine::kFirmwareSize - 1] = 0xff;
            require(!engine->loadRomImage(invalidVector.data(), invalidVector.size(), nullptr, 0, &diagnostic)
                && diagnostic.code == Code::firmwareRejected && engine->isLoaded()
                && engine->saveRam(after) && before == after,
                "invalid cold-boot vector preserves loaded RAM");
            std::fill(emptyFirmware.begin(), emptyFirmware.end(), uint8_t(255));
            require(!engine->loadRomImage(emptyFirmware.data(), emptyFirmware.size(), nullptr, 0, &diagnostic)
                && diagnostic.code == Code::firmwareRejected && engine->isLoaded()
                && engine->saveRam(after) && before == after
                && program == engine->currentProgram() && bank == engine->currentBank()
                && voices == engine->factoryVoices(), "erased firmware rejection preserves running instrument");
            image.back() = 128;
            require(!engine->loadRomImage(image.data(), image.size(), nullptr, 0, &diagnostic)
                && diagnostic.code == VDX7Engine::RomLoadDiagnostic::Code::invalidFactoryData,
                "loaded engine rejects malformed combined bank");
            require(engine->isLoaded() && engine->saveRam(after) && before == after
                && program == engine->currentProgram() && bank == engine->currentBank()
                && voices == engine->factoryVoices(), "rejected ROM preserves loaded RAM/catalog/selection");
            require(!engine->loadRomImage(firmware.data(), firmware.size(), companion.data(),
                companion.size(), &diagnostic) && engine->saveRam(after) && before == after,
                "rejected direct companion preserves loaded RAM");
            std::cout << "PASS: local loaded-engine rejection preserves state\n";
        }
        else require(argc == 1, "expected zero or one local firmware argument");
        std::cout << "PASS: direct-engine ROM diagnostics and pre-boot rejection\n";
    }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
