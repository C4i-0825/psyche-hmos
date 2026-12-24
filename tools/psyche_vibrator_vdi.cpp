/* Xiaomi 12X (psyche) OHOS Vibrator VDI (libhdi_product_vibrator_impl.z.so).
 * Drives the Aw8697 X-axis linear motor via:
 *   /sys/devices/platform/soc/a8c000.i2c/i2c-2/2-005a/
 *
 * Driver activate_mode enum (from aw8697.h):
 *   0 = AW8697_HAPTIC_ACTIVATE_RAM_MODE      (factory active-braked SRAM waveforms)
 *   1 = AW8697_HAPTIC_ACTIVATE_CONT_MODE     (continuous resonant drive + hrtimer)
 *   2 = AW8697_HAPTIC_ACTIVATE_RTP_MODE
 *   3 = AW8697_HAPTIC_ACTIVATE_RAM_LOOP_MODE
 *
 * When Xiaomi's factory /compat/firmware/aw8697_haptic.bin is loaded into SRAM,
 * short UI clicks/ticks play crisp active-braked RAM waveforms (mode 0, 8.5V boost).
 * Long timed pulses (>35ms) or missing-firmware fallback use tuned CONT mode (mode 1)
 * with punchy cont_drv (96 120) and 3-cycle active zero-cross braking.
 */
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

#include "hdf_base.h"
#include "hdf_load_vdi.h"
#include "hdf_log.h"
#include "v2_0/ivibrator_interface.h"
#include "v1_1/ivibrator_interface_vdi.h"

namespace OHOS {
namespace HDI {
namespace Vibrator {
namespace V1_1 {
namespace {

constexpr const char *AW_DIR = "/sys/devices/platform/soc/a8c000.i2c/i2c-2/2-005a";
constexpr const char *AW_RAM_FW = "/compat/firmware/aw8697_haptic.bin";

bool WriteSysfs(const char *leaf, const char *val)
{
    char path[160];
    snprintf(path, sizeof(path), "%s/%s", AW_DIR, leaf);
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    ssize_t n = write(fd, val, strlen(val));
    close(fd);
    return n > 0;
}

bool ReadSysfsInt(const char *leaf, int &out)
{
    char path[160];
    snprintf(path, sizeof(path), "%s/%s", AW_DIR, leaf);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    char buf[64]{};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        return false;
    }
    return sscanf(buf, "%d", &out) == 1 || sscanf(buf, "%*[^0-9-]%d", &out) == 1;
}

bool HasRamFirmware()
{
    return access(AW_RAM_FW, R_OK) == 0;
}

// Map HarmonyOS preset names to Xiaomi 12X aw8697_haptic.bin RAM effect IDs:
//   0 = CLICK (crisp UI tap)
//   1 = DOUBLE_CLICK
//   2 = TICK (ultra-crisp 1-cycle tick for sliders, pickers, keyboard)
//   4 = POP
//   5 = HEAVY_CLICK (firm long-press / hard confirm)
uint32_t PresetToRamEffectId(const std::string &effectType)
{
    if (effectType.find("slide") != std::string::npos ||
        effectType.find("tick") != std::string::npos ||
        effectType.find("clock") != std::string::npos ||
        effectType.find("wheel") != std::string::npos ||
        effectType.find("light") != std::string::npos ||
        effectType.find("soft") != std::string::npos ||
        effectType.find("typing") != std::string::npos ||
        effectType.find("keyboard") != std::string::npos) {
        return 2; // TICK
    }
    if (effectType.find("hard") != std::string::npos ||
        effectType.find("heavy") != std::string::npos ||
        effectType.find("long_press") != std::string::npos ||
        effectType.find("unlock") != std::string::npos) {
        return 5; // HEAVY_CLICK
    }
    if (effectType.find("sharp") != std::string::npos ||
        effectType.find("double") != std::string::npos ||
        effectType.find("fail") != std::string::npos ||
        effectType.find("error") != std::string::npos) {
        return 1; // DOUBLE_CLICK
    }
    if (effectType.find("pop") != std::string::npos ||
        effectType.find("drag") != std::string::npos) {
        return 4; // POP
    }
    // haptic.upglide, haptic.notice, default UI tap -> crisp CLICK
    return 0;
}

uint32_t PresetFallbackDurationMs(const std::string &effectType)
{
    if (effectType.find("long") != std::string::npos ||
        effectType.find("alert") != std::string::npos ||
        effectType.find("ring") != std::string::npos) {
        return 60;
    }
    if (effectType.find("hard") != std::string::npos ||
        effectType.find("heavy") != std::string::npos) {
        return 14;
    }
    if (effectType.find("sharp") != std::string::npos) {
        return 11;
    }
    if (effectType.find("slide") != std::string::npos ||
        effectType.find("tick") != std::string::npos ||
        effectType.find("clock") != std::string::npos ||
        effectType.find("light") != std::string::npos ||
        effectType.find("soft") != std::string::npos) {
        return 6; // ~1 resonant cycle at 172.6Hz
    }
    return 9; // ~1.5 resonant cycles for haptic.upglide / default tap
}

uint32_t IntensityToGain(uint16_t intensity)
{
    if (intensity == 0) {
        return 0;
    }
    uint32_t clamped = std::min<uint32_t>(100, std::max<uint32_t>(1, intensity));
    return 0x30 + ((clamped * (0x80 - 0x30)) / 100);
}

class PsycheVibratorVdi final : public IVibratorInterfaceVdi {
public:
    PsycheVibratorVdi() = default;
    ~PsycheVibratorVdi() override = default;

    int32_t Init() override
    {
        std::lock_guard<std::mutex> lock(mu_);
        // Tune CONT mode drive & braking for crisp timed pulses and fallback
        (void)WriteSysfs("cont_drv", "96 120\n");
        (void)WriteSysfs("cont_num_brk", "3\n");
        (void)WriteSysfs("gain", "0x80\n");
        ramReady_ = HasRamFirmware();
        if (ramReady_) {
            (void)WriteSysfs("ram_update", "1\n");
            (void)WriteSysfs("activate_mode", "0\n");
        } else {
            (void)WriteSysfs("activate_mode", "1\n");
        }
        return HDF_SUCCESS;
    }

    int32_t TriggerRamEffect(uint32_t effectId, uint16_t intensity)
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (intensity == 0) {
            (void)WriteSysfs("activate", "0\n");
            return HDF_SUCCESS;
        }
        char idBuf[24];
        snprintf(idBuf, sizeof(idBuf), "%u\n", std::min<uint32_t>(9, effectId));
        char gainBuf[24];
        snprintf(gainBuf, sizeof(gainBuf), "0x%x\n", IntensityToGain(intensity));
        (void)WriteSysfs("activate_mode", "0\n"); // AW8697_HAPTIC_ACTIVATE_RAM_MODE
        (void)WriteSysfs("effect_id", idBuf);
        (void)WriteSysfs("gain", gainBuf);
        return WriteSysfs("activate", "1\n") ? HDF_SUCCESS : HDF_FAILURE;
    }

    int32_t TriggerContPulse(uint32_t durationMs, uint16_t intensity)
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (durationMs == 0 || intensity == 0) {
            (void)WriteSysfs("activate", "0\n");
            return HDF_SUCCESS;
        }
        uint32_t clamped = std::min<uint32_t>(5000, std::max<uint32_t>(6, durationMs));
        // Scale CONT drive strength proportionally to intensity (50..115)
        uint32_t effInt = std::min<uint32_t>(100, std::max<uint32_t>(20, intensity));
        uint32_t drv = 45 + (effInt * 65) / 100;
        uint32_t drvOv = std::min<uint32_t>(127, drv + 18);
        char drvBuf[32];
        snprintf(drvBuf, sizeof(drvBuf), "%u %u\n", drv, drvOv);
        char durBuf[32];
        snprintf(durBuf, sizeof(durBuf), "%u\n", clamped);
        (void)WriteSysfs("activate_mode", "1\n"); // AW8697_HAPTIC_ACTIVATE_CONT_MODE
        (void)WriteSysfs("cont_drv", drvBuf);
        if (!WriteSysfs("duration", durBuf)) {
            return HDF_FAILURE;
        }
        return WriteSysfs("activate", "1\n") ? HDF_SUCCESS : HDF_FAILURE;
    }

    int32_t TriggerSmart(uint32_t durationMs, uint16_t intensity)
    {
        if (durationMs == 0 || intensity == 0) {
            return StopLocked();
        }
        if (ramReady_ && durationMs <= 35) {
            uint32_t eid = (durationMs <= 12) ? 2 : (durationMs <= 22 ? 0 : 5);
            return TriggerRamEffect(eid, intensity);
        }
        return TriggerContPulse(durationMs, intensity);
    }

    int32_t TriggerPreset(const std::string &effectType, uint16_t intensity)
    {
        if (intensity == 0) {
            return StopLocked();
        }
        if (effectType.find("long") != std::string::npos ||
            effectType.find("alert") != std::string::npos ||
            effectType.find("ring") != std::string::npos) {
            return TriggerContPulse(PresetFallbackDurationMs(effectType), intensity);
        }
        if (ramReady_) {
            return TriggerRamEffect(PresetToRamEffectId(effectType), intensity);
        }
        return TriggerContPulse(PresetFallbackDurationMs(effectType), intensity);
    }

    int32_t StopLocked()
    {
        std::lock_guard<std::mutex> lock(mu_);
        (void)WriteSysfs("activate", "0\n");
        return HDF_SUCCESS;
    }

    static void FillInfo(std::vector<HdfVibratorInfoVdi> &out)
    {
        out.clear();
        HdfVibratorInfoVdi info{};
        info.isSupportIntensity = true;
        info.isSupportFrequency = false;
        info.intensityMaxValue = 100;
        info.intensityMinValue = 1;
        info.frequencyMaxValue = 175;
        info.frequencyMinValue = 170;
        info.deviceId = -1;
        info.vibratorId = 1;
        info.position = 0;
        info.isLocal = 1;
        out.push_back(info);
    }

    // Legacy V1_1 overloads
    int32_t StartOnce(uint32_t duration) override { return TriggerSmart(duration, 85); }
    int32_t Start(const std::string &effectType) override { return TriggerPreset(effectType, 85); }
    int32_t Stop(HdfVibratorModeVdi) override { return StopLocked(); }
    int32_t GetVibratorInfo(std::vector<HdfVibratorInfoVdi> &info) override { FillInfo(info); return HDF_SUCCESS; }
    int32_t GetDeviceVibratorInfo(std::vector<HdfVibratorInfoVdi> &info) override { FillInfo(info); return HDF_SUCCESS; }
    int32_t EnableVibratorModulation(uint32_t duration, uint16_t intensity, int16_t) override { return TriggerSmart(duration, intensity); }
    int32_t EnableCompositeEffect(const HdfCompositeEffectVdi &effect) override
    {
        uint32_t dur = 10;
        uint16_t intensity = 85;
        if (!effect.effects.empty()) {
            if (effect.type == VDI_EFFECT_TYPE_TIME) {
                dur = static_cast<uint32_t>(std::max(6, effect.effects[0].timeEffect.time));
                intensity = effect.effects[0].timeEffect.intensity ? effect.effects[0].timeEffect.intensity : 85;
            } else {
                intensity = effect.effects[0].primitiveEffect.intensity ? effect.effects[0].primitiveEffect.intensity : 85;
                if (ramReady_) {
                    return TriggerRamEffect(0, intensity);
                }
            }
        }
        return TriggerSmart(dur, intensity);
    }
    int32_t GetEffectInfo(const std::string &effectType, HdfEffectInfoVdi &info) override
    {
        info.isSupportEffect = true;
        info.duration = static_cast<int32_t>(PresetFallbackDurationMs(effectType));
        return HDF_SUCCESS;
    }
    int32_t IsVibratorRunning(bool &state) override
    {
        int val = 0;
        state = ReadSysfsInt("activate", val) && val != 0;
        return HDF_SUCCESS;
    }
    int32_t PlayHapticPattern(const HapticPaketVdi &pkg) override
    {
        uint32_t dur = 10;
        uint16_t intensity = 85;
        if (!pkg.events.empty()) {
            const auto &ev = pkg.events[0];
            dur = static_cast<uint32_t>(std::max(6, ev.duration));
            if (ev.intensity > 0) {
                intensity = static_cast<uint16_t>(ev.intensity);
            }
            if (ramReady_ && (ev.type == VDI_TRANSIENT || dur <= 35)) {
                uint32_t eid = (intensity < 55) ? 2 : (intensity > 85 ? 5 : 0);
                return TriggerRamEffect(eid, intensity);
            }
        }
        return TriggerSmart(dur, intensity);
    }
    int32_t GetHapticCapacity(HapticCapacityVdi &cap) override
    {
        cap.isSupportHdHaptic = false;
        cap.isSupportPresetMapping = true;
        cap.isSupportTimeDelay = true;
        cap.vibratorId = 1;
        cap.reserved0 = false;
        cap.reserved1 = 0;
        return HDF_SUCCESS;
    }
    int32_t GetHapticStartUpTime(int32_t, int32_t &startUpTime) override { startUpTime = 5; return HDF_SUCCESS; }
    int32_t StartByIntensity(const std::string &effectType, uint16_t intensity) override
    {
        return TriggerPreset(effectType, intensity);
    }
    int32_t GetAllWaveInfo(int32_t, std::vector<V2_0::HdfWaveInformation> &info) override
    {
        info.clear();
        return HDF_SUCCESS;
    }

    // Product V2_0 overloads (called when libhdi_product_vibrator_impl.z.so is loaded)
    int32_t StartOnce(const V2_0::DeviceVibratorInfo &, uint32_t duration) override { return StartOnce(duration); }
    int32_t Start(const V2_0::DeviceVibratorInfo &, const std::string &effectType) override { return Start(effectType); }
    int32_t Stop(const V2_0::DeviceVibratorInfo &, HdfVibratorModeVdi mode) override { return Stop(mode); }
    int32_t EnableVibratorModulation(const V2_0::DeviceVibratorInfo &, uint32_t duration, uint16_t intensity, int16_t freq) override
    {
        return EnableVibratorModulation(duration, intensity, freq);
    }
    int32_t EnableCompositeEffect(const V2_0::DeviceVibratorInfo &, const HdfCompositeEffectVdi &effect) override
    {
        return EnableCompositeEffect(effect);
    }
    int32_t GetEffectInfo(const V2_0::DeviceVibratorInfo &, const std::string &effectType, HdfEffectInfoVdi &info) override
    {
        return GetEffectInfo(effectType, info);
    }
    int32_t IsVibratorRunning(const V2_0::DeviceVibratorInfo &, bool &state) override { return IsVibratorRunning(state); }
    int32_t PlayHapticPattern(const V2_0::DeviceVibratorInfo &, const HapticPaketVdi &pkg) override { return PlayHapticPattern(pkg); }
    int32_t GetHapticCapacity(const V2_0::DeviceVibratorInfo &, HapticCapacityVdi &cap) override { return GetHapticCapacity(cap); }
    int32_t GetHapticStartUpTime(const V2_0::DeviceVibratorInfo &, int32_t mode, int32_t &startUpTime) override
    {
        return GetHapticStartUpTime(mode, startUpTime);
    }
    int32_t StartByIntensity(const V2_0::DeviceVibratorInfo &, const std::string &effectType, uint16_t intensity) override
    {
        return StartByIntensity(effectType, intensity);
    }
    int32_t GetAllWaveInfo(const V2_0::DeviceVibratorInfo &dev, std::vector<V2_0::HdfWaveInformation> &info) override
    {
        return GetAllWaveInfo(dev.vibratorId, info);
    }
    int32_t GetDeviceVibratorInfo(const V2_0::DeviceVibratorInfo &, std::vector<HdfVibratorInfoVdi> &info) override
    {
        return GetDeviceVibratorInfo(info);
    }
    int32_t RegVibratorPlugCallback(const sptr<V2_0::IVibratorPlugCallback> &) override { return HDF_SUCCESS; }
    int32_t UnRegVibratorPlugCallback(const sptr<V2_0::IVibratorPlugCallback> &) override { return HDF_SUCCESS; }
    int32_t PlayPatternBySessionId(const V2_0::DeviceVibratorInfo &, uint32_t, const HapticPaketVdi &pkg) override
    {
        return PlayHapticPattern(pkg);
    }
    int32_t PlayPackageBySession(const V2_0::DeviceVibratorInfo &, uint32_t, const VibratorPackageVdi &pkg) override
    {
        if (!pkg.patterns.empty()) {
            return PlayHapticPattern(pkg.patterns[0]);
        }
        return TriggerPreset("haptic.upglide", 85);
    }
    int32_t StopVibrateBySessionId(const V2_0::DeviceVibratorInfo &, uint32_t) override { return StopLocked(); }

private:
    std::mutex mu_;
    bool ramReady_ = false;
};

int32_t CreatePsycheVibratorVdi(struct HdfVdiBase *vdiBase)
{
    if (!vdiBase) {
        return HDF_FAILURE;
    }
    auto *wrapper = reinterpret_cast<VdiWrapperVibrator *>(vdiBase);
    wrapper->vibratorModule = new PsycheVibratorVdi();
    return wrapper->vibratorModule ? HDF_SUCCESS : HDF_FAILURE;
}

int32_t DestroyPsycheVibratorVdi(struct HdfVdiBase *vdiBase)
{
    if (!vdiBase) {
        return HDF_FAILURE;
    }
    auto *wrapper = reinterpret_cast<VdiWrapperVibrator *>(vdiBase);
    delete wrapper->vibratorModule;
    wrapper->vibratorModule = nullptr;
    return HDF_SUCCESS;
}

struct VdiWrapperVibrator g_vibratorVdi = {
    .base = {
        .moduleVersion = 1,
        .moduleName = "vibrator_service",
        .CreateVdiInstance = CreatePsycheVibratorVdi,
        .DestoryVdiInstance = DestroyPsycheVibratorVdi,
    },
    .vibratorModule = nullptr,
};

} // namespace

extern "C" HDF_VDI_INIT(g_vibratorVdi);

} // namespace V1_1
} // namespace Vibrator
} // namespace HDI
} // namespace OHOS
