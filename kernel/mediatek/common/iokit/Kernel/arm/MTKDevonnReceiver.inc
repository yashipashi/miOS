/* Devonn PCM2 -> AFE O0/O1 -> I2S3 -> AW88394 receiver (0x36, left slot).
 * Register geometry and profile are from the devonn DT and factory audio HAL.
 * The loudspeaker is the second AW88394 (0x34, reset GPIO162, right slot) on
 * the same I2S3 bus (mt6855-devonn-common-overlay.dtsi: spk-i2s <3 0>). For
 * iOS playback, memif DL1 reads a ring in the audio SRAM and feeds O0/O1 ->
 * I2S3; bsd/dev/devonn_speaker.c fills the ring from /dev/mapple-audio.
 * The speaker uses its factory channel-1 Bypass preset (no DSP firmware). */
#include <sys/errno.h>
#include "MTKSpmi.h"

class MTKReceiverAmp : public IOService {
    OSDeclareDefaultStructors(MTKReceiverAmp);
public:
    bool start(IOService *provider) override;
    void free() override;
    int route(bool enable, bool testTone);
    int calibrateMic();
    int testMic();
    int receiverActivity(unsigned high[3], unsigned changes[3], unsigned *calibrated);
    int speakerOpen(volatile uint32_t **ring, uint32_t *bytes);
    uint32_t speakerPosition();
    int speakerAmp(bool on, unsigned below, bool earpiece);
    void speakerClose();
    void speakerStatus(char *out, size_t size);
    bool speakerPresent() const { return speakerProfile != nullptr && sram != nullptr; }
private:
    enum { sramRingBytes = 0x4000 };      // 4096 frames, 85 ms
    IOMemoryMap *sram = nullptr;
    uint32_t sramBase = 0;
    const uint8_t *speakerProfile = nullptr;
    uint32_t speakerPin = UINT32_MAX;
    uint8_t speakerAddress = 0;
    bool playback = false, speakerOn = false, speakerResetOwned = false, voiceWanted = false, onEarpiece = false;
    unsigned speakerStarts = 0, speakerFailures = 0;
    uint16_t speakerLastStatus = 0;
    int speakerAmpOn(unsigned below, bool earpiece);
    void speakerAmpOff();
    void playbackClose();
    enum { padSamples = 2048 };
    struct PadCounts { unsigned high[3], changes[3]; };
    bool padCalibrationPassed = false;
    void samplePads(PadCounts &counts);
    void calibratePads();
    enum Bank { AFE, PERI, GPIO, TOP, BANK_COUNT };
    IOMemoryMap *maps[BANK_COUNT] = {};
    struct SavedField { Bank bank; uint32_t off, mask, value; };
    SavedField saved[80] = {};
    int filterSaveDepth = -1;
    uint32_t previousFilter[42] = {};
    void accessFilter(bool restore);
    int connectVoiceConverters();
    unsigned savedCount = 0;
    bool perClock = false, active = false, resetOwned = false;
    MTKI2C *bus = nullptr;
    MTKGPIO *gpio = nullptr;
    IOLock *lock = nullptr;
    const uint8_t *profile = nullptr;
    uint32_t pin = 0;
    uint8_t address = 0;
    uint32_t read(Bank bank, uint32_t offset);
    void write(Bank bank, uint32_t offset, uint32_t value);
    void change(Bank bank, uint32_t offset, uint32_t mask, uint32_t value);
    bool ampWrite(uint8_t reg, uint16_t value, uint8_t to = 0);
    bool ampRead(uint8_t reg, uint16_t &value, uint8_t from = 0);
    struct PmicField { uint8_t sid; uint16_t reg; uint8_t mask, old; };
    PmicField captureFields[36] = {};
    unsigned captureCount = 0;
    MTKSpmi *codec = nullptr;
    int captureStart(bool requireTunedADC);
    int checkADCTune(bool requireTunedADC);
    void captureStop();
    int micCycles[2] = {};
    int micPhases[2] = {-1, -1};
    int powerOn(bool testTone);
    void powerOff();
    void probeSpeaker(IOService *provider);
public:
    uint32_t hapticPins();
};
extern "C" void mt6855_speaker_start(void);   // bsd/dev/devonn_speaker.c
extern "C" void devonn_haptic_start(void);    // bsd/dev/devonn_haptic.c
OSDefineMetaClassAndStructors(MTKReceiverAmp, IOService);
static MTKReceiverAmp *devonnReceiver;

uint32_t MTKReceiverAmp::read(Bank bank, uint32_t offset)
{
    return *(volatile uint32_t *)(maps[bank]->getVirtualAddress() + offset);
}
void MTKReceiverAmp::write(Bank bank, uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(maps[bank]->getVirtualAddress() + offset) = value;
    OSSynchronizeIO();
}
void MTKReceiverAmp::change(Bank bank, uint32_t offset, uint32_t mask, uint32_t value)
{
    uint32_t old = read(bank, offset);
    if ((old & mask) == (value & mask)) return;
    assert(savedCount < sizeof(saved) / sizeof(saved[0]));
    saved[savedCount++] = { bank, offset, mask, old & mask };
    write(bank, offset, (old & ~mask) | (value & mask));
}
bool MTKReceiverAmp::ampWrite(uint8_t reg, uint16_t v, uint8_t to)
{
    uint8_t data[] = { reg, (uint8_t)(v >> 8), (uint8_t)v };
    return bus->transfer(to ? to : address, data, sizeof(data), nullptr, 0) == kIOReturnSuccess;
}
bool MTKReceiverAmp::ampRead(uint8_t reg, uint16_t &v, uint8_t from)
{
    uint8_t data[2];
    if (bus->transfer(from ? from : address, &reg, 1, data, sizeof(data)) != kIOReturnSuccess) return false;
    v = ((uint16_t)data[0] << 8) | data[1];
    return true;
}
bool MTKReceiverAmp::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    bus = OSDynamicCast(MTKI2C, provider->getProvider());
    gpio = MTKGPIO::wait();
    pin = dtU32(provider, "reset-pin", UINT32_MAX);
    uint32_t addr = dtU32(provider, "i2c-address", UINT32_MAX);
    bool released = false;
    if (!bus || !gpio || addr > 0x7f || gpio->getInput(pin, &released) != kIOReturnSuccess) return false;
    address = (uint8_t)addr;
    if (!released) {
        if (gpio->setOutput(pin, true) != kIOReturnSuccess) return false;
        IOSleep(5);
    }
    uint16_t id = 0;
    bool found = ampRead(0, id);
    if (!released) gpio->setOutput(pin, false);
    if (!found || id != 0x2049) return false;
    setProperty("chip-id", id, 32);
    const OSData *blob = OSDynamicCast(OSData, provider->getProperty("receiver-profile"));
    if (blob && blob->getLength() == 184) profile = (const uint8_t *)blob->getBytesNoCopy();
    const char *const bases[] = {"afe-base","pericfg-base","gpio-base","topckgen-base"};
    for (unsigned i = 0; i < BANK_COUNT; i++) {
        uint32_t base = dtU32(provider, bases[i], 0);
        if (!base) return false;
        IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(base, i == AFE ? 0x2000 : 0x1000, kIODirectionInOut);
        if (!desc) return false;
        maps[i] = desc->map();
        desc->release();
        if (!maps[i]) return false;
    }
    lock = IOLockAlloc();
    if (!lock) return false;
    IOLog("receiver: chip 0x%04x, factory voice profile %s\n", id, profile ? "present" : "missing");
    probeSpeaker(provider);
    devonnReceiver = this;
    registerService();
    if (speakerPresent()) mt6855_speaker_start();
    devonn_haptic_start();               // the AW8622x motor on I2C3 (bsd/dev/devonn_haptic.c)
    return true;
}

// The loudspeaker amplifier is optional: the receiver works without it.
void MTKReceiverAmp::probeSpeaker(IOService *provider)
{
    const OSData *blob = OSDynamicCast(OSData, provider->getProperty("speaker-profile"));
    uint32_t addr = dtU32(provider, "speaker-address", UINT32_MAX);
    speakerPin = dtU32(provider, "speaker-reset-pin", UINT32_MAX);
    sramBase = dtU32(provider, "sram-base", 0);
    bool released = true;
    if (!blob || blob->getLength() != 184 || addr > 0x7f || addr == address || !sramBase ||
        gpio->getInput(speakerPin, &released) != kIOReturnSuccess || released) {
        IOLog("receiver: no loudspeaker (profile %u bytes, address 0x%x, reset %u %s, sram 0x%x)\n",
            blob ? blob->getLength() : 0, addr, speakerPin, released ? "released" : "held", sramBase);
        return;
    }
    speakerAddress = (uint8_t)addr;
    if (gpio->setOutput(speakerPin, true) != kIOReturnSuccess) return;
    IOSleep(5);
    uint16_t id = 0;
    bool found = ampRead(0, id, speakerAddress);
    gpio->setOutput(speakerPin, false);
    if (!found || id != 0x2049) {
        IOLog("receiver: loudspeaker amplifier at 0x%02x not found (%s 0x%04x)\n", addr, found ? "id" : "no answer", id);
        return;
    }
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(sramBase, sramRingBytes, kIODirectionInOut);
    if (desc) {
        sram = desc->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
        desc->release();
    }
    if (!sram) return;
    speakerProfile = (const uint8_t *)blob->getBytesNoCopy();
    setProperty("speaker-chip-id", id, 32);
    IOLog("receiver: loudspeaker amplifier 0x%04x at 0x%02x, reset GPIO%u; DL1 ring %u bytes of SRAM at 0x%x\n",
        id, addr, speakerPin, (unsigned)sramRingBytes, sramBase);
}
void MTKReceiverAmp::free()
{
    if (devonnReceiver == this) devonnReceiver = nullptr;
    if (lock) {
        if (playback) playbackClose();
        if (resetOwned) powerOff();
        IOLockFree(lock);
    }
    if (sram) sram->release();
    for (unsigned i = 0; i < BANK_COUNT; i++) if (maps[i]) maps[i]->release();
    IOService::free();
}
// The factory's phone route runs the ADC and receiver at 48 kHz and PCM2 at
// 32 kHz. SRC1 decimates the microphone, SRC3 interpolates modem downlink.
static constexpr uint32_t voiceSrc1 = 0xe80;
static constexpr uint32_t voiceSrc3 = 0x1300;
static constexpr uint32_t voiceSrcEnable = 0xebc;
static constexpr uint32_t voiceSrcMask = (1u << 0) | (1u << 2);

void MTKReceiverAmp::accessFilter(bool restore)
{
    // The SRC1 coefficient port advances on every read or write. Preserve
    // the previous program and address while this idle converter is ours.
    static const uint32_t filter48to32[] = {
        0x10c1b8, 0x10a7df, 0x10c1b8, 0xe7514e, 0xe0b41f, 0x000002,
        0x10c1b8, 0x116257, 0x10c1b8, 0xe9402f, 0xe25aaa, 0x000002,
        0x10c1b8, 0x130c89, 0x10c1b8, 0xed3cc3, 0xe4dddb, 0x000002,
        0x10c1b8, 0x1600dd, 0x10c1b8, 0xf48000, 0xe90c55, 0x000002,
        0x10c1b8, 0x1a672e, 0x10c1b8, 0x00494c, 0xefa807, 0x000002,
        0x10c1b8, 0x1f38e6, 0x10c1b8, 0x0ee076, 0xf7c5f3, 0x000002,
        0x000000, 0x218370, 0x218370, 0x168b40, 0x000000, 0x000001
    };
    static_assert(sizeof(filter48to32) == sizeof(previousFilter), "SRC1 filter length");
    const uint32_t control = read(AFE, voiceSrc1);
    const uint32_t address = read(AFE, voiceSrc1 + 0x34);
    write(AFE, voiceSrc1, control | 2u);
    write(AFE, voiceSrc1 + 0x34, address & ~63u);
    if (!restore) {
        for (uint32_t &word : previousFilter) word = read(AFE, voiceSrc1 + 0x30);
        write(AFE, voiceSrc1 + 0x34, address & ~63u);
    }
    const uint32_t *words = restore ? previousFilter : filter48to32;
    for (unsigned i = 0; i < sizeof(previousFilter) / sizeof(previousFilter[0]); ++i)
        write(AFE, voiceSrc1 + 0x30, words[i]);
    write(AFE, voiceSrc1 + 0x34, address);
    write(AFE, voiceSrc1, control);
}

int MTKReceiverAmp::connectVoiceConverters()
{
    // Motorola's clk-mt6855-adsp.c: active-low clock gates for SRC1 and SRC3.
    change(AFE, 4, (1u << 13) | (1u << 11), 0);
    if ((read(AFE, voiceSrcEnable) & voiceSrcMask) ||
        ((read(AFE, voiceSrc1) | read(AFE, voiceSrc3)) & 7u)) return EBUSY;

    // On unwind restore coefficient RAM after both converters stop and
    // before the SRC clock gates return to their previous state.
    filterSaveDepth = savedCount;
    accessFilter(false);
    change(AFE, 0xeb8, 0x00ff00ff, 0x00a8008a); // OUT3=48/IN3=32, OUT1=32/IN1=48
    for (unsigned i = 0; i < 2; ++i) {
        const bool uplink = i == 0;
        const uint32_t base = uplink ? voiceSrc1 : voiceSrc3;
        change(AFE, base + 0x0c, 0xffffff, uplink ? 0x140000 : 0x1e0000);
        change(AFE, base + 0x10, 0xffffff, uplink ? 0x1e0000 : 0x140000);
        change(AFE, base + 0x14, 0xffffffff, 0x003f5986);
        change(AFE, base + 0x14, 0xffffffff, 0x003f5987);
        change(AFE, base + 0x18, 0xffffffff, 0x00001fbd);
        // Stereo, original sample width. Only the decimator needs the
        // seven-stage anti-alias filter (the stage field is zero based).
        change(AFE, base + 8, 0xffffffff, uplink ? (1u << 11) | (6u << 8) : 0);
    }

    // PCM2 CAP CH1 feeds both SRC3 inputs. Its stereo outputs feed I2S3.
    change(AFE, 0x14b0, 1u << 14, 1u << 14);
    change(AFE, 0x14b4, 1u << 14, 1u << 14);
    change(AFE, 0x1500, 1u << 14, 1u << 14);
    change(AFE, 0x1504, 1u << 15, 1u << 15);
    // ADDA left/right -> SRC1 -> corresponding PCM2 playback channels.
    change(AFE, 0x9c4, 1u << 3, 1u << 3);
    change(AFE, 0x9c8, 1u << 4, 1u << 4);
    change(AFE, 0x944, 1u << 4, 1u << 4);
    change(AFE, 0x948, 1u << 5, 1u << 5);

    change(AFE, voiceSrcEnable, voiceSrcMask, voiceSrcMask);
    const uint32_t converters[] = {voiceSrc1, voiceSrc3};
    for (uint32_t base : converters) {
        change(AFE, base, 1, 1);       // ASM_ON
        change(AFE, base, 4, 4);       // CHSET_ON
        change(AFE, base, 16, 16);     // CHSET_STR_CLR
    }
    return 0;
}

int MTKReceiverAmp::powerOn(bool testTone)
{
    if (!profile) return ENOENT;
    if (read(TOP, 0x60) & 0x80800000) return ENXIO;
    if ((read(AFE, 0x40) & 1) || (read(AFE, 0x53c) & 1) ||
        (testTone && (read(AFE, 0x1f0) & (1u << 26)))) return EBUSY;
    bool released;
    if (gpio->getInput(pin, &released) != kIOReturnSuccess || released) return EBUSY;
    if (gpio->setOutput(pin, true) != kIOReturnSuccess) return EIO;
    resetOwned = true;
    IOSleep(5);
    uint16_t v;
    if (!ampRead(0, v) || v != 0x2049) return ENXIO;
    uint16_t presetGain = 0;
    bool hasPresetGain = false;
    for (unsigned i = 0; i < 184; i += 4) {
        uint16_t reg = profile[i] | (profile[i+1] << 8);
        v = profile[i+2] | (profile[i+3] << 8);
        if (reg == 4) v |= 0x103;         // muted, both power stages off
        if (reg == 5) {
            presetGain = v;
            hasPresetGain = true;
            v = (v & 63) | 0xf000; // start at -90 dB
        }
        if (reg == 7) v &= ~1u;           // receiver only drives its analog output
        if (reg == 0x13) v &= ~0x8000u;   // dither is restored after startup
        if (reg > 0xff || !ampWrite((uint8_t)reg, v)) return EIO;
    }
    if (!hasPresetGain || ((presetGain >> 6) & 63) >= 48) return EINVAL;
    if (!ampRead(4, v) || v != 0x43c7) return EIO;
    perClock = (read(PERI, 0x14) & (1u << 30)) != 0;
    if (perClock) write(PERI, 0x34, 1u << 30);
    change(AFE, 0, 4, 0);                // main AFE clock
    change(AFE, 8, 1u << 10, 0);         // fourth serial port bit clock
    change(GPIO, 0x350, 0xf0000000, 0x10000000);
    change(GPIO, 0x360, 0xff, 0x11);     // BCK / LRCK / data pins 47-49
    change(AFE, 0x10, 1, 1);
    if (!testTone) {
        int error = captureStart(false);
        if (!error) error = connectVoiceConverters();
        if (error) return error;
        // Internal PCM2, 32 kHz, dual-mic frame, 32 bit clocks, mode B.
        change(AFE, 0x53c, 0xffffffff, (1u << 6) | (2u << 3) | (3u << 1) | 1);
    }
    change(AFE, 0x40, 0xffffefff, 0xa0b); // 48 kHz, standard I2S, 32-bit slots
    if (!ampWrite(4, 0x43c6)) return EIO;
    IOSleep(5);
    if (!ampRead(1, v) || (v & 0x11) != 0x11) return ENXIO;
    if (!ampWrite(4, 0x43c4)) return EIO;
    IOSleep(5);
    if (!ampRead(1, v) || (v & 0xcfbb) != 0x311) return EIO;
    if (testTone) {
        // Factory sine generator O0/O1 routes straight to I2S3. Each channel
        // is limited to 1/16 amplitude; the timer runs on the handset.
        change(AFE, 0x1dc, 0x7f, 64);
        change(AFE, 0x1f0, 0x07ffffff, (1u<<26)|(10u<<20)|(3u<<17)|(1u<<12)|(10u<<8)|(3u<<5)|1u);
    }
    // AW88394 stores attenuation in 6 dB blocks plus eighths of a dB.
    // Limit the local tone to the Receiver preset, with the speech route
    // retaining its existing 18 dB attenuation.
    const unsigned presetAtten = (presetGain >> 12) * 48 + ((presetGain >> 6) & 63);
    const unsigned target = testTone ? presetAtten : 18 * 8;
    const uint16_t otherBits = presetGain & 63;
    const unsigned start = target > 30 * 8 ? target : 30 * 8;
    unsigned attenuation = start;
    if (!ampWrite(0x13, 0x9009)) return EIO;
    for (;;) {
        uint16_t gain = (attenuation / 48) << 12 | (attenuation % 48) << 6 | otherBits;
        if (!ampWrite(5, gain)) return EIO;
        if (attenuation == start && !ampWrite(4, 0x42c4)) return EIO;
        if (attenuation == target) {
            if (!ampRead(5, v) || v != gain) return EIO;
            break;
        }
        IOSleep(3);
        attenuation -= (attenuation - target > 48) ? 48 : attenuation - target;
    }
    if (!ampRead(4, v) || v != 0x42c4) return EIO;
    active = true;
    return 0;
}
void MTKReceiverAmp::powerOff()
{
    if (resetOwned) {
        ampWrite(5, 0xf000);
        ampWrite(4, 0x43c7);
        gpio->setOutput(pin, false);
        resetOwned = false;
    }
    captureStop();
    while (savedCount || filterSaveDepth >= 0) {
        if (filterSaveDepth == (int)savedCount) {
            accessFilter(true);
            filterSaveDepth = -1;
            continue;
        }
        const SavedField &f = saved[--savedCount];
        write(f.bank, f.off, (read(f.bank, f.off) & ~f.mask) | f.value);
    }
    if (perClock) write(PERI, 0x30, 1u << 30);
    perClock = false;
    active = false;
}
int MTKReceiverAmp::route(bool enable, bool testTone)
{
    if (enable) {
        // A call (or the test tone) takes the AFE and I2S3 from iOS playback,
        // e.g. the ringtone, before the microphone calibration checks them.
        IOLockLock(lock);
        if (!testTone) voiceWanted = true;
        if (playback) {
            playbackClose();
            IOLog("receiver: iOS playback stopped for the voice route\n");
        }
        IOLockUnlock(lock);
    }
    if (enable && !testTone && micPhases[0] < 0) {
        int error = calibrateMic();
        if (error) return error;
    }
    IOLockLock(lock);
    int error = 0;
    if (!enable) {
        voiceWanted = false;
        if (active) powerOff();
    } else if (active) {
        if (testTone) error = EBUSY;
    } else {
        error = powerOn(testTone);
        if (!error && testTone) calibratePads();
        if (error || testTone) powerOff();
        IOLog("receiver: %s %s (%d)\n", testTone ? "test tone" : "voice output", error ? "failed" : "ready", error);
    }
    IOLockUnlock(lock);
    return error;
}
extern "C" int mt6855_receiver_route(bool enable, bool testTone)
{
    return devonnReceiver ? devonnReceiver->route(enable, testTone) : ENXIO;
}

/* GPIO47, 48, and 49 carry I2S3 bit clock, word clock, and receiver data.
 * Read all three pads together. Keep only aggregate counts, never a waveform. */
void MTKReceiverAmp::samplePads(PadCounts &counts)
{
    counts = {};
    uint32_t previous = 0;
    for (unsigned i = 0; i < padSamples; ++i) {
        if ((i % 32) == 0) IODelay(1 + (i / 32) % 7);
        uint32_t pins = (read(GPIO, 0x210) >> 15) & 7;
        uint32_t changed = i ? (pins ^ previous) : 0;
        for (unsigned k = 0; k < 3; ++k) {
            counts.high[k] += (pins >> k) & 1;
            counts.changes[k] += (changed >> k) & 1;
        }
        previous = pins;
    }
}

void MTKReceiverAmp::calibratePads()
{
    // Mute both sine-generator channels digitally upstream of the I2S pads.
    // Keep the generator, amp, and serial clocks running for both windows.
    uint32_t sine = read(AFE, 0x1f0);
    PadCounts quiet, tone;
    write(AFE, 0x1f0, sine | (3u << 24));
    IOSleep(10);
    samplePads(quiet);
    write(AFE, 0x1f0, sine);
    IOSleep(10);
    samplePads(tone);
    // A silent I2S word is all-zero, regardless of clock phase.
    padCalibrationPassed = quiet.changes[0] >= 8 && quiet.changes[1] >= 8 &&
        tone.changes[0] >= 8 && tone.changes[1] >= 8 &&
        quiet.high[2] == 0 && tone.changes[2] >= 8;
    IOLog("receiver: I2S pads %u samples BCK/LRCK/DATA: quiet high %u/%u/%u edges %u/%u/%u; tone high %u/%u/%u edges %u/%u/%u; calibration %s\n",
        padSamples, quiet.high[0], quiet.high[1], quiet.high[2],
        quiet.changes[0], quiet.changes[1], quiet.changes[2],
        tone.high[0], tone.high[1], tone.high[2],
        tone.changes[0], tone.changes[1], tone.changes[2],
        padCalibrationPassed ? "passed" : "inconclusive");
    IOSleep(580);
}

int MTKReceiverAmp::receiverActivity(unsigned high[3], unsigned changes[3], unsigned *calibrated)
{
    IOLockLock(lock);
    if (!active) {
        IOLockUnlock(lock);
        return ENXIO;
    }
    PadCounts pads;
    samplePads(pads);
    *calibrated = padCalibrationPassed;
    memcpy(high, pads.high, sizeof(pads.high));
    memcpy(changes, pads.changes, sizeof(pads.changes));
    IOLockUnlock(lock);
    return 0;
}

extern "C" int mt6855_receiver_activity(unsigned high[3], unsigned changes[3], unsigned *calibrated);
extern "C" int mt6855_receiver_activity(unsigned high[3], unsigned changes[3], unsigned *calibrated)
{
    return devonnReceiver ? devonnReceiver->receiverActivity(high, changes, calibrated) : ENXIO;
}

/* Motorola measures the two return wires used by the handset microphone independently.
 * The test sends a synchronizer pulse, counts the returning clock cycles and
 * selects the last phase before the first cycle transition. Restore pad and
 * clock ownership even when one of the wires does not return a pulse. */
int MTKReceiverAmp::calibrateMic()
{
    struct Field { uint8_t sid; uint16_t reg; uint8_t mask, value, old; };
    Field fields[] = {
        {5,0xc7,0x38,8,0}, {5,0xca,0x3f,9,0}, {5,0xcd,7,1,0}, {5,0xd0,0x3f,9,0},
        {5,0x23bc,0x10,0x10,0}, {5,0x23bd,2,2,0}, {5,0x23d3,0x13,0x12,0},
        {9,0x79e,4,4,0}, {5,0x25a0,0x10,0,0}, {5,0x2514,1,1,0}, {5,0x230c,0x66,0,0},
        {5,0x23d0,0xff,0x80,0}, {5,0x23d1,0xff,0x80,0}
    };
    MTKSpmi *spmi = MTKSpmi::wait();
    if (!spmi) return ENXIO;
    IOLockLock(lock);
    if (active || (read(TOP, 0x32c) & 1) || (read(AFE,0x10) & 1)) {
        IOLockUnlock(lock);
        return EBUSY;
    }
    int result = 0, initial[2] = {}, chosen[2] = {-1, -1};
    unsigned savedPmic = 0;
    uint32_t monitor = 0;
    perClock = (read(PERI,0x14) & (1u<<30)) != 0;
    if (perClock) write(PERI,0x34,1u<<30);
    change(AFE,0,4,0);
    change(AFE,0x10,1,1);
    change(GPIO,0x450,0xffff0000,0x11110000); // pins 172..175
    change(GPIO,0x460,0x000ff000,0x00011000); // pins 179..180
    for (Field &f : fields) {
        if (spmi->read(f.sid, f.reg, &f.old) != kIOReturnSuccess) { result = EIO; break; }
        ++savedPmic;
        if (spmi->update(f.sid, f.reg, f.mask, f.value) != kIOReturnSuccess) { result = EIO; break; }
        if (f.reg == 0x23d3 && spmi->update(5, f.reg, f.mask, 0x13) != kIOReturnSuccess) { result = EIO; break; }
    }
    if (!result) {
        change(AFE,0xe40,0xff,0xb8);
        change(AFE,0xe40,0xff,0xb9);
        change(TOP,0x32c,0xffff,4);
        for (int phase = 0; phase <= 42; ++phase) {
            for (unsigned lane = 0; lane < 2; ++lane) {
                if (spmi->update(5,0x23d0+lane,0x7f,phase) != kIOReturnSuccess) result = EIO;
            }
            if (result) break;
            write(TOP,0x32c,read(TOP,0x32c)|1u);
            for (unsigned attempt = 0; attempt < 100; ++attempt) {
                monitor = read(TOP,0x330);
                if ((monitor & 0x30000000) == 0x30000000) break;
                IODelay(10);
            }
            write(TOP,0x32c,read(TOP,0x32c)&~1u);
            if ((monitor & 0x30000000) != 0x30000000) { result = ETIMEDOUT; break; }
            for (unsigned lane = 0; lane < 2; ++lane) {
                int cycle = (monitor >> (4*lane)) & 15;
                if (!phase) initial[lane] = cycle;
                if (chosen[lane] < 0 && initial[lane] != cycle) chosen[lane] = phase-1;
            }
            if (chosen[0] >= 0 && chosen[1] >= 0) break;
        }
        for (unsigned lane = 0; lane < 2; ++lane) if (chosen[lane] < 0 && !result) result = ERANGE;
    }
    while (savedPmic) {
        Field &f = fields[--savedPmic];
        if (spmi->update(f.sid,f.reg,f.mask,f.old & f.mask) != kIOReturnSuccess) result = EIO;
    }
    powerOff(); // restore just the AP clocks and pads used by this measurement
    if (!result) {
        memcpy(micPhases, chosen, sizeof(chosen));
        memcpy(micCycles, initial, sizeof(initial));
    }
    IOLog("receiver: mic serial calibration phases %d/%d, monitor 0x%x, status %d\n",
        chosen[0], chosen[1], monitor, result);
    IOLockUnlock(lock);
    return result;
}
extern "C" int mt6855_mic_calibrate(void)
{
    return devonnReceiver ? devonnReceiver->calibrateMic() : ENXIO;
}

/* MT6369 phone-mic ACC sequence from the board's codec driver. All fields
 * are restored in reverse order, including partially completed starts. */
int MTKReceiverAmp::checkADCTune(bool requireTunedADC)
{
    uint8_t value;
    if (codec->read(5, 0x2512, &value) != kIOReturnSuccess) return EIO;
    uint8_t initial = value & 0x1f;
    if (initial != 0 && initial != 31) {
        IOLog("receiver: left ADC RC tune %u, no reset needed\n", initial);
        return 0;
    }
    if (codec->update(5, 0x2509, 0x10, 0) != kIOReturnSuccess ||
        codec->update(5, 0x2509, 0x10, 0x10) != kIOReturnSuccess) return EIO;
    IODelay(500);
    if (codec->read(5, 0x2512, &value) != kIOReturnSuccess) return EIO;
    uint8_t final = value & 0x1f;
    IOLog("receiver: left ADC RC tune %u after reset %u\n", initial, final);
    // Motorola keeps playback available if capture calibration is marginal.
    // A microphone self-test must not report success in that case.
    return requireTunedADC && (final == 0 || final == 31) ? ENODATA : 0;
}

int MTKReceiverAmp::captureStart(bool requireTunedADC)
{
    if (micPhases[0] < 0) return EAGAIN;
    codec = MTKSpmi::wait();
    if (!codec) return ENXIO;
    struct Setting { uint8_t sid; uint16_t reg; uint8_t mask, value; };
    const Setting setup[] = {
        {9,0x79e,4,4}, {5,0x25a0,0x10,0}, {5,0x2514,1,1}, {5,0x230c,6,0},
        {5,0xc7,0x38,8}, {5,0xcd,7,1}, {5,0xd0,0x3f,9},
        {5,0x23d0,0xff,(uint8_t)micPhases[0]}, {5,0x23d1,0xff,(uint8_t)micPhases[1]},
        {5,0x23bc,0x10,0x10}, {5,0x23bd,2,2},
        {5,0x23d3,0x13,0x12}, {5,0x23d3,0x13,0x13},
        {5,0x25a0,0x20,0x20}, {5,0x250e,0x0e,0}, {5,0x25a2,0x25,0x25},
        {5,0x2519,0x71,0x21}, // factory devonn 1.9 V MICBIAS0
        {5,0x2508,0xc7,0x40}, {5,0x2508,0xc7,0x41}, // AIN0 to left PGA
        {5,0x2509,0x77,0x43}, {5,0x2509,0x77,0x53}, // 18 dB, left ADC on
        {5,0x238f,0xb5,0}, {5,0x23de,0xf,0}, {5,0x2388,1,1},
        {5,0x238a,0x84,0}, {5,0x238b,1,1}
    };
    change(AFE,0,1u<<24,0); // ADC gate
    change(GPIO,0x450,0x00ff0000,0x00110000);
    change(GPIO,0x460,0x000ff000,0x00011000);
    for (const Setting &f : setup) {
        uint8_t old;
        if (codec->read(f.sid,f.reg,&old) != kIOReturnSuccess) return EIO;
        captureFields[captureCount++] = {f.sid,f.reg,f.mask,old};
        if (codec->update(f.sid,f.reg,f.mask,f.value) != kIOReturnSuccess) return EIO;
        if (f.reg == 0x2519 || f.reg == 0x2509) IODelay(500);
        if (f.reg == 0x2509 && (f.value & 0x10)) {
            int error = checkADCTune(requireTunedADC);
            if (error) return error;
        }
    }
    change(AFE,0xe40,0xff,0xb8);
    change(AFE,0xe40,0xff,0xb9);
    change(AFE,0xe00,0x80010000,0x80010000); // MTKAIF protocol 2, clock P2
    int delta = micCycles[0] - micCycles[1];
    change(AFE,0xe28,0xf100,(delta < 0 ? (uint32_t)(-delta) : (uint32_t)delta)<<12 | (delta < 0 ? 0x100 : 0));
    change(AFE,0x120,1,0);
    change(AFE,0xe20,1,0);
    // 48 kHz, standard 35 Hz capture high-pass filter.
    change(AFE,0x290,0xffffffff,0);
    change(AFE,0x294,0xffffffff,0x3fb8);
    change(AFE,0x298,0xffffffff,0x3fb80000);
    change(AFE,0x29c,0xffffffff,0x3fb80000);
    change(AFE,0x2a0,0xffffffff,0xc048);
    change(AFE,0x124,1,1);
    change(AFE,0x114,0x000e0781,0x00060401);
    return 0;
}
void MTKReceiverAmp::captureStop()
{
    while (captureCount) {
        const PmicField &f = captureFields[--captureCount];
        if (codec->update(f.sid,f.reg,f.mask,f.old & f.mask) != kIOReturnSuccess)
            IOLog("receiver: restore of codec field 0x%x failed\n",f.reg);
    }
}
int MTKReceiverAmp::testMic()
{
    int error = calibrateMic();
    if (error) return error;
    IOLockLock(lock);
    if (active) { IOLockUnlock(lock); return EBUSY; }
    error = powerOn(true);
    if (!error) error = captureStart(true);
    if (!error) {
        // Compare only aggregate readings. No microphone recording is kept.
        const uint32_t monitors[] = {0x148,0x14c,0xe34,0xe38};
        // Let the handset microphone bias and capture high-pass filter settle
        // before taking the first quiet reference.
        if (!ampWrite(4,0x43c4)) error = EIO;
        IOSleep(600);
        uint64_t variation[5] = {};
        for (unsigned pass = 0; pass < 5 && !error; ++pass) {
            if (!ampWrite(4,(pass & 1) ? 0x42c4 : 0x43c4)) { error = EIO; break; }
            IOSleep(120);
            int64_t sum = 0, sumSquares = 0;
            uint32_t changes[4] = {}, mask[4] = {}, last[4] = {};
            for (unsigned sample = 0; sample < 500; ++sample) {
                for (unsigned j=0; j<4; ++j) {
                    uint32_t now = read(AFE,monitors[j]);
                    if (j == 0) {
                        // Monitor bits 23:0 carry the signed microphone sample.
                        int32_t v = (int32_t)(now << 8) >> 8;
                        sum += v;
                        sumSquares += (int64_t)v * v;
                    }
                    if (sample) { changes[j] += last[j] != now; mask[j] |= last[j] ^ now; }
                    last[j] = now;
                }
                IODelay(48);
            }
            variation[pass] = (uint64_t)(sumSquares/500 - (sum/500)*(sum/500));
            IOLog("receiver: mic test %s, variance %llu, changed samples %u/%u/%u/%u, varying bits %x/%x/%x/%x\n",
                (pass & 1) ? "tone" : "quiet", variation[pass], changes[0],changes[1],changes[2],changes[3],
                mask[0],mask[1],mask[2],mask[3]);
            if (!changes[0] && !changes[1] && !changes[2] && !changes[3]) error = ENODATA;
        }
        if (!error) {
            uint64_t quiet = (variation[0]+variation[2]+variation[4])/3;
            uint64_t tone = (variation[1]+variation[3])/2;
            IOLog("receiver: acoustic return mean-square quiet %llu, tone %llu\n",quiet,tone);
            if (tone <= 2*quiet || !tone) error = ENODATA;
        }
    }
    powerOff();
    IOLockUnlock(lock);
    return error;
}
extern "C" int mt6855_mic_test(void)
{
    return devonnReceiver ? devonnReceiver->testMic() : ENXIO;
}

/* ---- iOS playback on the loudspeaker ----
 * DL1 (16-bit stereo, 48 kHz, normal SRAM mode) -> O0/O1 -> I2S3 at the
 * receiver path's proven 48 kHz I2S settings. Amp 0x34 takes the right slot,
 * so bsd/dev/devonn_speaker.c writes the same mono mix to both slots. Every
 * AFE field goes through change(), so speakerClose() restores the state the
 * voice path expects. The voice route always wins (route()). */
static constexpr uint32_t dl1Con0 = 0x4c, dl1BaseMsb = 0x50, dl1Base = 0x54, dl1Cur = 0x5c,
    dl1EndMsb = 0x60, dl1End = 0x64, agentOn = 0x1b00, memifCon0 = 0x8cc;

int MTKReceiverAmp::speakerOpen(volatile uint32_t **ring, uint32_t *bytes)
{
    if (!speakerPresent()) return ENXIO;
    IOLockLock(lock);
    int error = 0;
    if (playback) {
        *ring = (volatile uint32_t *)sram->getVirtualAddress();
        *bytes = sramRingBytes;
        IOLockUnlock(lock);
        return 0;
    }
    if (active || voiceWanted || resetOwned) error = EBUSY;
    else if (read(TOP, 0x60) & 0x80800000) error = ENXIO;     // audio clock muxes gated
    else if ((read(AFE, 0x10) & 1) || (read(AFE, 0x40) & 1) || (read(AFE, 0x53c) & 1) ||
        (read(AFE, agentOn) & (1u << 4)) || (read(AFE, 0x1f0) & (1u << 26))) error = EBUSY;
    if (error) {
        IOLockUnlock(lock);
        return error;
    }
    volatile uint32_t *words = (volatile uint32_t *)sram->getVirtualAddress();
    for (unsigned i = 0; i < sramRingBytes / 4; i++) words[i] = 0;
    OSSynchronizeIO();
    perClock = (read(PERI, 0x14) & (1u << 30)) != 0;
    if (perClock) write(PERI, 0x34, 1u << 30);
    change(AFE, 0, 4, 0);                // main AFE clock
    change(AFE, 8, 1u << 10, 0);         // I2S3 bit clock
    change(GPIO, 0x350, 0xf0000000, 0x10000000);
    change(GPIO, 0x360, 0xff, 0x11);     // BCK / LRCK / data pins 47-49
    change(AFE, memifCon0, 1u << 2, 0);  // CPU accesses SRAM in normal mode
    change(AFE, dl1BaseMsb, 0xffffffff, 0);
    change(AFE, dl1Base, 0xffffffff, sramBase);
    change(AFE, dl1EndMsb, 0xffffffff, 0);
    change(AFE, dl1End, 0xffffffff, sramBase + sramRingBytes - 1);
    // 48 kHz, 256-byte prefetch and minimum length, stereo, normal mode, 16 bit.
    change(AFE, dl1Con0, (15u << 24) | (15u << 20) | (3u << 12) | (1u << 8) | (1u << 5) | (1u << 4) | 3u,
        (10u << 24) | (3u << 20) | (3u << 12) | (1u << 5));
    change(AFE, 0x20, 1u << 5, 1u << 5); // DL1_CH1 -> O0 (I2S3 left)
    change(AFE, 0x24, 1u << 6, 1u << 6); // DL1_CH2 -> O1 (I2S3 right)
    change(AFE, 0x10, 1, 1);             // AFE_ON
    change(AFE, 0x40, 0xffffefff, 0xa0b); // I2S3: 48 kHz, standard I2S, 32-bit slots
    change(AFE, agentOn, 1u << 4, 1u << 4); // DL1_ON
    playback = true;
    *ring = words;
    *bytes = sramRingBytes;
    IOLog("receiver: loudspeaker DL1 runs: con0 0x%08x cur 0x%08x i2s3 0x%08x conn 0x%08x/0x%08x\n",
        read(AFE, dl1Con0), read(AFE, dl1Cur), read(AFE, 0x40), read(AFE, 0x20), read(AFE, 0x24));
    IOLockUnlock(lock);
    return 0;
}

// Bytes from the ring start, 16-byte granular; UINT32_MAX when not open.
uint32_t MTKReceiverAmp::speakerPosition()
{
    if (!__atomic_load_n(&playback, __ATOMIC_ACQUIRE)) return UINT32_MAX;
    uint32_t cur = read(AFE, dl1Cur);
    return cur >= sramBase && cur < sramBase + sramRingBytes ? (cur - sramBase) & ~15u : 0;
}

// iOS's speaker route plays on the loudspeaker (0x34, Bypass preset, `below'
// under its level); its receiver route on the earpiece (0x36, the factory
// Receiver preset, at the voice route's 18 dB attenuation).
int MTKReceiverAmp::speakerAmpOn(unsigned below, bool earpiece)
{
    const uint8_t addr = earpiece ? address : speakerAddress;
    const uint32_t rpin = earpiece ? pin : speakerPin;
    const uint8_t *prof = earpiece ? profile : speakerProfile;
    if (!prof) return ENOENT;
    bool released;
    if (gpio->getInput(rpin, &released) != kIOReturnSuccess || released) return EBUSY;
    if (gpio->setOutput(rpin, true) != kIOReturnSuccess) return EIO;
    speakerResetOwned = true;
    onEarpiece = earpiece;
    IOSleep(5);
    uint16_t v, sys = 0, presetGain = 0, dither = 0x9009;
    bool hasPresetGain = false;
    if (!ampRead(0, v, addr) || v != 0x2049) return ENXIO;
    for (unsigned i = 0; i < 184; i += 4) {
        uint16_t reg = prof[i] | (prof[i+1] << 8);
        v = prof[i+2] | (prof[i+3] << 8);
        if (reg == 4) {
            sys = v;
            v |= 0x103;                  // muted, both power stages off
        }
        if (reg == 5) {
            presetGain = v;
            hasPresetGain = true;
            v = (v & 63) | 0xf000;       // start at -90 dB
        }
        if (reg == 7) v &= ~1u;          // no current/voltage return on I2S0
        if (reg == 0x13) {
            dither = v;
            v &= ~0x8000u;               // dither is restored after startup
        }
        if (reg > 0xff || !ampWrite((uint8_t)reg, v, addr)) return EIO;
    }
    // DSP bypassed, I2S on; receiver mode only in the earpiece's preset.
    if (!hasPresetGain || ((presetGain >> 6) & 63) >= 48 || (sys & 0xc4) != (earpiece ? 0xc4 : 0x44)) return EINVAL;
    if (!ampRead(4, v, addr) || v != (sys | 0x103)) return EIO;
    if (!ampWrite(4, (sys | 0x103) & ~1u, addr)) return EIO;
    unsigned tries = 0;
    do {
        IOSleep(2);
        if (!ampRead(1, v, addr)) return EIO;
    } while ((v & 0x11) != 0x11 && ++tries < 10);
    speakerLastStatus = v;
    if ((v & 0x11) != 0x11) return ENXIO;  // no PLL lock on the I2S clocks
    if (!ampWrite(4, sys | 0x100, addr)) return EIO;
    tries = 0;
    do {
        IOSleep(2);
        if (!ampRead(1, v, addr)) return EIO;
    } while ((v & 0x311) != 0x311 && ++tries < 10);
    speakerLastStatus = v;
    // Boost finished and switching, clocks stable; no over-current, no clock
    // loss, no over-temperature.
    if ((v & 0x311) != 0x311 || (v & 0x82a)) return EIO;
    const unsigned presetAtten = (presetGain >> 12) * 48 + ((presetGain >> 6) & 63);
    unsigned target = earpiece ? 18 * 8 : presetAtten + below;
    if (target > 15 * 48 + 47) target = 15 * 48 + 47;
    const uint16_t otherBits = presetGain & 63;
    const unsigned start = target > 30 * 8 ? target : 30 * 8;
    unsigned attenuation = start;
    if (!ampWrite(0x13, dither, addr)) return EIO;
    for (;;) {
        uint16_t gain = (attenuation / 48) << 12 | (attenuation % 48) << 6 | otherBits;
        if (!ampWrite(5, gain, addr)) return EIO;
        if (attenuation == start && !ampWrite(4, sys, addr)) return EIO;
        if (attenuation == target) {
            if (!ampRead(5, v, addr) || v != gain) return EIO;
            break;
        }
        IOSleep(3);
        attenuation -= (attenuation - target > 48) ? 48 : attenuation - target;
    }
    if (!ampRead(4, v, addr) || v != sys) return EIO;
    speakerOn = true;
    return 0;
}

void MTKReceiverAmp::speakerAmpOff()
{
    if (speakerResetOwned) {
        const uint8_t addr = onEarpiece ? address : speakerAddress;
        // Fade out in 6 dB steps before muting and powering down.
        uint16_t v;
        if (speakerOn && ampRead(5, v, addr)) {
            for (unsigned a = (v >> 12) * 48 + ((v >> 6) & 63); a < 15 * 48; ) {
                a = a + 48 > 15 * 48 ? 15 * 48 : a + 48;
                ampWrite(5, (uint16_t)((a / 48) << 12 | (a % 48) << 6 | (v & 63)), addr);
                IOSleep(1);
            }
        }
        ampWrite(5, 0xf000, addr);
        ampWrite(4, 0x4347, addr);
        gpio->setOutput(onEarpiece ? pin : speakerPin, false);
        speakerResetOwned = false;
    }
    speakerOn = false;
    onEarpiece = false;
}

int MTKReceiverAmp::speakerAmp(bool on, unsigned below, bool earpiece)
{
    IOLockLock(lock);
    int error = 0;
    if (!playback) error = ENXIO;
    else if (on && speakerOn && onEarpiece != earpiece) speakerAmpOff();
    if (!error && on && !speakerOn) {
        speakerStarts++;
        error = speakerAmpOn(below, earpiece);
        if (error) {
            speakerFailures++;
            speakerAmpOff();
        }
        IOLog("receiver: iOS playback on the %s: amplifier %s (%d), status 0x%04x\n",
            earpiece ? "earpiece" : "loudspeaker", error ? "failed" : "on", error, speakerLastStatus);
    } else if (!on && speakerOn) speakerAmpOff();
    IOLockUnlock(lock);
    return error;
}

void MTKReceiverAmp::playbackClose()
{
    speakerAmpOff();
    change(AFE, agentOn, 1u << 4, 0);    // DL1 stops before its clocks go
    IOSleep(1);
    while (savedCount) {
        const SavedField &f = saved[--savedCount];
        write(f.bank, f.off, (read(f.bank, f.off) & ~f.mask) | f.value);
    }
    if (perClock) write(PERI, 0x30, 1u << 30);
    perClock = false;
    __atomic_store_n(&playback, false, __ATOMIC_RELEASE);
}

void MTKReceiverAmp::speakerClose()
{
    IOLockLock(lock);
    if (playback) playbackClose();
    IOLockUnlock(lock);
}

void MTKReceiverAmp::speakerStatus(char *out, size_t size)
{
    uint16_t sys = 0, st = 0, gain = 0;
    IOLockLock(lock);
    const uint8_t addr = onEarpiece ? address : speakerAddress;
    bool ok = speakerResetOwned && ampRead(4, sys, addr) && ampRead(1, st, addr) && ampRead(5, gain, addr);
    snprintf(out, size, "speaker: %s, playback %s, %s amp %s (%u starts, %u failed)%s; DL1 cur 0x%08x con0 0x%08x "
        "agent 0x%08x i2s3 0x%08x; amp sysctrl 0x%04x status 0x%04x gain 0x%04x\n",
        speakerPresent() ? "present" : "absent", playback ? "open" : "closed", onEarpiece ? "earpiece" : "loudspeaker",
        speakerOn ? "on" : "off",
        speakerStarts, speakerFailures, voiceWanted ? ", voice route wanted" : "", read(AFE, dl1Cur),
        read(AFE, dl1Con0), read(AFE, agentOn), read(AFE, 0x40), ok ? sys : 0, ok ? st : speakerLastStatus,
        ok ? gain : 0);
    IOLockUnlock(lock);
}

extern "C" int mt6855_speaker_open(volatile uint32_t **ring, uint32_t *bytes);
extern "C" uint32_t mt6855_speaker_position(void);
extern "C" int mt6855_speaker_amp(bool on, unsigned below, bool earpiece);
extern "C" void mt6855_speaker_close(void);
extern "C" void mt6855_speaker_status(char *out, size_t size);
extern "C" int mt6855_speaker_open(volatile uint32_t **ring, uint32_t *bytes)
{
    return devonnReceiver ? devonnReceiver->speakerOpen(ring, bytes) : ENXIO;
}
extern "C" uint32_t mt6855_speaker_position(void)
{
    return devonnReceiver ? devonnReceiver->speakerPosition() : UINT32_MAX;
}
extern "C" int mt6855_speaker_amp(bool on, unsigned below, bool earpiece)
{
    return devonnReceiver ? devonnReceiver->speakerAmp(on, below, earpiece) : ENXIO;
}
extern "C" void mt6855_speaker_close(void)
{
    if (devonnReceiver) devonnReceiver->speakerClose();
}
extern "C" void mt6855_speaker_status(char *out, size_t size)
{
    if (devonnReceiver) devonnReceiver->speakerStatus(out, size);
    else snprintf(out, size, "speaker: no receiver driver\n");
}

/* bsd/dev/devonn_haptic.c: the AW8622x's pins as Motorola's board uses them. LK leaves
 * GPIO12 (the chip's reset) in mode 6 (IO_JTAG_TDO); it becomes a plain GPIO.
 * I2C3 is GPIO143 (SCL3) and GPIO144 (SDA3), function 1. Returns the modes found. */
extern "C" uint32_t mt6855_haptic_pins(void);
extern "C" uint32_t mt6855_haptic_pins(void)
{
    if (!devonnReceiver) return UINT32_MAX;
    return devonnReceiver->hapticPins();
}
uint32_t MTKReceiverAmp::hapticPins()
{
    struct { uint32_t pin, mode; } want[] = { {12, 0}, {143, 1}, {144, 1} };
    uint32_t found = 0;
    IOLockLock(lock);
    for (unsigned i = 0; i < 3; i++) {
        uint32_t off = 0x300 + 0x10 * (want[i].pin / 8), shift = 4 * (want[i].pin % 8);
        uint32_t v = read(GPIO, off);
        found |= ((v >> shift) & 15) << (8 * i);
        if (((v >> shift) & 15) != want[i].mode) write(GPIO, off, (v & ~(15u << shift)) | (want[i].mode << shift));
    }
    IOLockUnlock(lock);
    return found;
}
