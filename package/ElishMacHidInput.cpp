// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS 27.3 (26C5035r) IOHIDFamily::IOHIDDevice bridge for Xiaomi Pad 5 Pro (elish)
// Novatek NT36523 touchscreen (TouchState.cpp) + PM8150 SPMI buttons (Buttons.c).
//
// Descriptor (keyboard collection first, as in pipa/Sheng, so the injected SPI IOHIDEventDriver personality matches):
//   Report ID 1: Standard Boot Keyboard (8 B)
//   Report ID 2: Consumer Control (1 B: bit 0 Menu, bit 1 Power, bit 2 Vol+, bit 3 Vol-)
//   Report ID 3: Ten-finger Touch Screen (61 B payload, 62 with report ID: ten 6-byte fingers + contact count)
//
// Accessibility / on-screen keyboard:
//   - Pressing Volume Up + Volume Down together sends Option-Command-F5 (Accessibility Shortcuts),
//     from which macOS's built-in Accessibility Keyboard can be enabled with touch.
//   - Optional boot-arg `elish-a11y=1` (or frame count >= 120) sends Option-Command-F5 once
//     automatically after the display begins presenting frames.
//   - Optional boot-arg `elish-touch-rot=0..3` rotates touch coordinates (default 0 = native portrait).
#include "OriginalHidDeviceMacABI.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSKext.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
extern void elish_mac_hid_static_init(void) __asm__("__GLOBAL__sub_I_ElishMacHidInput.cpp");
extern volatile uint32_t native_touch_seq, native_touch_count, native_touch_hid_reports;
extern volatile int native_touch_xs[12], native_touch_ys[12], native_touch_ids[12];
extern volatile uint32_t native_legacy_transfer_calls;
void native_touch_set_sink(void (*sink)(void *), void *context);
void native_buttons_set_sink(void (*callback)(void *, uint32_t), void *context);
void elish_hid_buttons_observed(unsigned mask, int result);
int printf(const char *, ...);
}

namespace {

constexpr int kTouchRawWidth = 1600;
constexpr int kTouchRawHeight = 2560;
constexpr uint16_t kHidMaxCoord = 32767u;
constexpr uint32_t kChordWindowMs = 150u;
constexpr uint32_t kBtnVolUp = 1u << 2;
constexpr uint32_t kBtnVolDown = 1u << 3;
constexpr uint32_t kBtnVolBoth = kBtnVolUp | kBtnVolDown;
constexpr unsigned kTouchFingers = 10;
constexpr uint32_t kUsageGuardTicks = 100u;      // 10 s of 100 ms restores after the event driver matches

// Ten-finger Touch Screen collection from ShengHidInput NativeHidInput.cpp: per finger Tip Switch (bit 0),
// Touch Valid (bit 1, kept set down and lifting so IOHIDEventDriver does not turn it into a palm), Contact
// Identifier, X and Y (0..32767); then the report's entry count.
#define ELISH_FINGER_DESC \
    0x09, 0x22, 0xa1, 0x02, \
    0x09, 0x42, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02, \
    0x09, 0x47, 0x81, 0x02, 0x75, 0x06, 0x95, 0x01, 0x81, 0x03, \
    0x09, 0x51, 0x75, 0x08, 0x95, 0x01, 0x15, 0x00, 0x26, 0xff, 0x00, 0x81, 0x02, \
    0x05, 0x01, 0x09, 0x30, 0x15, 0x00, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02, \
    0x09, 0x31, 0x81, 0x02, 0x05, 0x0d, 0xc0

static const uint8_t kMacHidReportDescriptor[] = {
    // Keyboard collection with Report 1 (boot keyboard) and Report 2 (Consumer buttons).
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01,
    0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x75, 0x08, 0x95, 0x01, 0x81, 0x03,
    0x19, 0x00, 0x29, 0x65, 0x15, 0x00, 0x25, 0x65,
    0x75, 0x08, 0x95, 0x06, 0x81, 0x00,
    0x85, 0x02, 0x05, 0x0c, 0x09, 0x40, 0x09, 0x30, 0x09, 0xe9, 0x09, 0xea,
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x04, 0x81, 0x02,
    0x75, 0x04, 0x95, 0x01, 0x81, 0x03,
    0xc0,
    // Report 3: Touch Screen application collection with ten fingers and Contact Count.
    0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01, 0x85, 0x03,
    ELISH_FINGER_DESC, ELISH_FINGER_DESC, ELISH_FINGER_DESC, ELISH_FINGER_DESC, ELISH_FINGER_DESC,
    ELISH_FINGER_DESC, ELISH_FINGER_DESC, ELISH_FINGER_DESC, ELISH_FINGER_DESC, ELISH_FINGER_DESC,
    0x09, 0x54, 0x75, 0x08, 0x95, 0x01, 0x15, 0x00, 0x26, 0xff, 0x00, 0x81, 0x02,
    0xc0,
};
#undef ELISH_FINGER_DESC

// TouchState.cpp publishes the panel's native 1600x2560 firmware units (YifePlayte ElishTouchFrame.h).
static unsigned transformCoordinate(int value, int maximum) {
    if (value < 0) value = 0;
    if (value >= maximum) value = maximum - 1;
    return static_cast<unsigned>((static_cast<long long>(value) * 32767LL) / (maximum - 1));
}

static void mapCoords(uint32_t rot, int rawX, int rawY, uint16_t &outX, uint16_t &outY) {
    const uint16_t sx = static_cast<uint16_t>(transformCoordinate(rawX, kTouchRawWidth));
    const uint16_t sy = static_cast<uint16_t>(transformCoordinate(rawY, kTouchRawHeight));
    switch (rot & 3u) {
    case 1u:  // 90 deg CW
        outX = static_cast<uint16_t>(kHidMaxCoord - sy);
        outY = sx;
        break;
    case 2u:  // 180 deg
        outX = static_cast<uint16_t>(kHidMaxCoord - sx);
        outY = static_cast<uint16_t>(kHidMaxCoord - sy);
        break;
    case 3u:  // 270 deg CW
        outX = sy;
        outY = static_cast<uint16_t>(kHidMaxCoord - sx);
        break;
    default:  // 0 deg (native portrait 1600x2560)
        outX = sx;
        outY = sy;
        break;
    }
}

// Diagnostics exported through the panic snapshot (TouchProbe.cpp elish_hid_snapshot).
volatile unsigned gHidStage;
volatile int gHidFamilyStatus = -1, gHidDriverLoadStatus = -1, gHidPostModStatus = -1;
volatile unsigned gHidResource = 0, gHidFromHidRes = 0, gHidAttachResult = 0, gHidStartResult = 0;
volatile unsigned gHidClassSize = 0;
volatile unsigned gHidMatchPolls = 0, gHidMatched = 0, gHidPublished = 0;
char gHidDriverClass[24];
volatile unsigned gHidTouchNotify = 0, gHidTouchSend = 0, gHidTouchReports = 0, gHidTouchLifts = 0;
volatile unsigned gHidTouchErrors = 0;
volatile int gHidLastResult = -1;

// The built-in display's container UUID, made as NativeLegacyDisplay::containerID makes it: FNV-1a of /chosen/unique-chip-id,
// then of the label, twice; name-based version bits, RFC 4122 variant. On macOS 27.3 WindowServer pairs a digitizer with the
// display whose IOMFBUUID equals the digitizer service's displayUUID; without the property it treats the service as no
// digitizer added (ShengHidInput macOS run41).
static const char *containerUUID() {
    static char text[37];
    if (text[0]) return text;
    uint64_t seed = 0;
    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        OSData *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
        if (id && id->getLength() >= sizeof(seed)) memcpy(&seed, id->getBytesNoCopy(), sizeof(seed));
        chosen->release();
    }
    static const char label[] = "builtin-display-container";
    uint8_t u[16];
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned i = 0; i < 8; ++i) h = (h ^ ((seed >> (8 * i)) & 0xff)) * 0x100000001b3ull;
    for (unsigned half = 0; half < 2; ++half) {
        for (const char *c = label; *c; ++c) h = (h ^ static_cast<uint8_t>(*c)) * 0x100000001b3ull;
        h = (h ^ half) * 0x100000001b3ull;
        for (unsigned i = 0; i < 8; ++i) u[half * 8 + i] = static_cast<uint8_t>(h >> (8 * i));
    }
    u[6] = static_cast<uint8_t>((u[6] & 0x0f) | 0x50);
    u[8] = static_cast<uint8_t>((u[8] & 0x3f) | 0x80);
    snprintf(text, sizeof(text), "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
             u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
    return text;
}

// Leave the device's matching usages alone. After the keyboard personality binds, classify its IOHIDInterface
// and event service as direct touch and tie it to the display: WindowServer's digitizer listener matches the
// service's primary usage pair and pairs it with the display by displayUUID / kUSBContainerID.
static bool publishDigitizerProperties(IORegistryEntry *entry) {
    const char *uuid = containerUUID();
    return entry->setProperty("Built-In", kOSBooleanTrue) &&
           entry->setProperty("DisplayIntegrated", kOSBooleanTrue) &&
           entry->setProperty("PrimaryUsagePage", 0x0dULL, 32) &&
           entry->setProperty("PrimaryUsage", 4ULL, 32) &&
           entry->setProperty("kUSBContainerID", uuid) &&
           entry->setProperty("displayUUID", uuid);
}

// The registered IOHIDEventDriver below this device, retained (depth covers IOHIDDevice -> IOHIDInterface -> driver).
static IOService *copyEventDriver(IORegistryEntry *parent, unsigned depth) {
    if (!parent || !depth) return nullptr;
    OSIterator *children = parent->getChildIterator(gIOServicePlane);
    if (!children) return nullptr;
    IOService *found = nullptr;
    while (OSObject *object = children->getNextObject()) {
        IOService *child = OSDynamicCast(IOService, object);
        if (!child || child->isInactive()) continue;
        if (child->metaCast("IOHIDEventDriver")) {
            if (child->getState() & kIOServiceRegisteredState) {
                child->retain();
                found = child;
                break;
            }
            continue;
        }
        if ((found = copyEventDriver(child, depth - 1))) break;
    }
    OSSafeReleaseNULL(children);
    return found;
}

static bool hasUsagePair(IORegistryEntry *entry, uint32_t page, uint32_t usage) {
    OSNumber *p = OSDynamicCast(OSNumber, entry->getProperty("PrimaryUsagePage"));
    OSNumber *u = OSDynamicCast(OSNumber, entry->getProperty("PrimaryUsage"));
    return p && u && p->unsigned32BitValue() == page && u->unsigned32BitValue() == usage;
}

// The registered IOHIDEventDriver below this device whose IOHIDInterface is the direct touch collection (0x0d/4);
// preferred over the keyboard-matched driver when the report descriptor gets its own interface for the touch collection.
static IOService *copyTouchEventDriver(IORegistryEntry *parent, unsigned depth) {
    if (!parent || !depth) return nullptr;
    OSIterator *children = parent->getChildIterator(gIOServicePlane);
    if (!children) return nullptr;
    IOService *found = nullptr;
    while (OSObject *object = children->getNextObject()) {
        IOService *child = OSDynamicCast(IOService, object);
        if (!child || child->isInactive()) continue;
        if (child->metaCast("IOHIDEventDriver")) {
            if (child->getState() & kIOServiceRegisteredState) {
                IORegistryEntry *interface = child->copyParentEntry(gIOServicePlane);
                const bool touch = interface && interface->metaCast("IOHIDInterface") && hasUsagePair(interface, 0x0d, 4);
                OSSafeReleaseNULL(interface);
                if (touch) {
                    child->retain();
                    found = child;
                    break;
                }
            }
            continue;
        }
        if ((found = copyTouchEventDriver(child, depth - 1))) break;
    }
    OSSafeReleaseNULL(children);
    return found;
}

}  // namespace

class ElishMacHidInput : public IOHIDDevice {
    OSDeclareDefaultStructors(ElishMacHidInput)

    IOWorkLoop *fInputLoop = nullptr;
    IOTimerEventSource *fMatchTimer = nullptr;
    IOTimerEventSource *fVolHoldTimer = nullptr;
    IOTimerEventSource *fVolChordTimer = nullptr;
    IOTimerEventSource *fA11yTimer = nullptr;
    IOService *fEventDriver = nullptr;
    IORegistryEntry *fTouchInterface = nullptr;
    uint32_t fGuardTicks = 0;

    uint32_t fLastSeq = 0;
    uint32_t fTouchDispatches = 0;
    int fPrevIds[kTouchFingers];
    int fPrevX[kTouchFingers];
    int fPrevY[kTouchFingers];

    bool fVolChordDown = false;
    bool fVolChordPressed = false;
    bool fVolHeld = false;
    uint32_t fHeldMask = 0;

    unsigned fA11yTargetFrame = 120;
    bool fA11yPressed = false;
    bool fA11yDone = false;

    static void matchTick(OSObject *owner, IOTimerEventSource *timer);
    static void volHoldTick(OSObject *owner, IOTimerEventSource *timer);
    static void volChordTick(OSObject *owner, IOTimerEventSource *timer);
    static void a11yTick(OSObject *owner, IOTimerEventSource *timer);
    static IOReturn touchAction(OSObject *owner, void *, void *, void *, void *);
    static IOReturn buttonsAction(OSObject *owner, void *mask, void *, void *, void *);
    static void touchNotify(void *context);
    static void buttonsNotify(void *context, uint32_t mask);

    bool match();
    IOReturn sendKeyboardReport(uint8_t modifiers, uint8_t key);
    IOReturn sendButtonsReport(uint32_t bits);
    void sendA11yChord();
    void touchSend();

public:
    uint32_t fRotation = 0;

    IOWorkLoop *getWorkLoop() const override { return fInputLoop; }
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

    OSString *newTransportString() const override;
    OSString *newManufacturerString() const override;
    OSString *newProductString() const override;
    OSNumber *newVendorIDNumber() const override;
    OSNumber *newProductIDNumber() const override;
    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override;
};

OSDefineMetaClassAndStructors(ElishMacHidInput, IOHIDDevice)

OSString *ElishMacHidInput::newTransportString() const {
    return OSString::withCString("SPI");
}

OSString *ElishMacHidInput::newManufacturerString() const {
    return OSString::withCString("Novatek");
}

OSString *ElishMacHidInput::newProductString() const {
    return OSString::withCString("Xiaomi Pad 5 Pro Touch & Keys");
}

OSNumber *ElishMacHidInput::newVendorIDNumber() const {
    return OSNumber::withNumber(0x0603ULL, 32u);
}

OSNumber *ElishMacHidInput::newProductIDNumber() const {
    return OSNumber::withNumber(0x5961ULL, 32u);
}

IOReturn ElishMacHidInput::newReportDescriptor(IOMemoryDescriptor **descriptor) const {
    if (!descriptor) return kIOReturnBadArgument;
    *descriptor = IOBufferMemoryDescriptor::withBytes(
        kMacHidReportDescriptor, sizeof(kMacHidReportDescriptor), kIODirectionNone);
    return *descriptor ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOReturn ElishMacHidInput::sendKeyboardReport(uint8_t modifiers, uint8_t key) {
    uint8_t report[9] = { 1u, modifiers, 0u, key, 0u, 0u, 0u, 0u, 0u };
    IOBufferMemoryDescriptor *buffer = IOBufferMemoryDescriptor::withBytes(report, sizeof(report), kIODirectionNone);
    IOReturn result = buffer ? handleReport(buffer, kIOHIDReportTypeInput, 0) : kIOReturnNoMemory;
    OSSafeReleaseNULL(buffer);
    return result;
}

IOReturn ElishMacHidInput::sendButtonsReport(uint32_t bits) {
    uint8_t report[2] = { 2u, static_cast<uint8_t>(bits & 0x0Eu) };
    IOBufferMemoryDescriptor *buffer = IOBufferMemoryDescriptor::withBytes(report, sizeof(report), kIODirectionNone);
    IOReturn result = buffer ? handleReport(buffer, kIOHIDReportTypeInput, 0) : kIOReturnNoMemory;
    OSSafeReleaseNULL(buffer);
    elish_hid_buttons_observed(bits & 0x0Eu, static_cast<int>(result));
    return result;
}

void ElishMacHidInput::sendA11yChord() {
    if (!fVolChordTimer) return;
    fVolChordPressed = false;
    fVolChordTimer->setTimeoutMS(150);
}

void ElishMacHidInput::volChordTick(OSObject *owner, IOTimerEventSource *timer) {
    auto *self = OSDynamicCast(ElishMacHidInput, owner);
    if (!self) return;
    if (!self->fVolChordPressed) {
        const IOReturn down = self->sendKeyboardReport(0x0Cu, 0x3Eu);
        self->fVolChordPressed = true;
        timer->setTimeoutMS(100);
        printf("ELISH HID: Option-Command-F5 down (0x%x) frame=%u\n",
               static_cast<unsigned>(down), native_legacy_transfer_calls);
    } else {
        const IOReturn up = self->sendKeyboardReport(0u, 0u);
        self->fVolChordPressed = false;
        printf("ELISH HID: Option-Command-F5 up (0x%x) frame=%u\n",
               static_cast<unsigned>(up), native_legacy_transfer_calls);
    }
}

bool ElishMacHidInput::match() {
    if (isInactive()) return false;
    if (fEventDriver) {
        if (!fEventDriver->isInactive()) {
            // Startup usage guard: the event driver publishes on the keyboard usage pair; keep restoring the digitizer
            // classification (usage 0x0d/4, display UUID) while WindowServer's digitizer listener examines the service.
            if (fGuardTicks < kUsageGuardTicks) {
                if (fTouchInterface) publishDigitizerProperties(fTouchInterface);
                publishDigitizerProperties(fEventDriver);
                fGuardTicks = fGuardTicks + 1;
            }
            return true;
        }
        OSSafeReleaseNULL(fEventDriver);
        OSSafeReleaseNULL(fTouchInterface);
        gHidMatched = 0;
        gHidPublished = 0;
    }
    gHidMatchPolls = gHidMatchPolls + 1;
    IOService *driver = copyTouchEventDriver(this, 4);
    if (!driver) driver = copyEventDriver(this, 4);
    if (!driver) return false;
    IORegistryEntry *interface = driver->copyParentEntry(gIOServicePlane);
    const bool classified = interface && interface->metaCast("IOHIDInterface") &&
        publishDigitizerProperties(interface) && publishDigitizerProperties(driver);
    if (!classified) {
        OSSafeReleaseNULL(interface);
        OSSafeReleaseNULL(driver);
        return false;
    }
    fEventDriver = driver;
    fTouchInterface = interface;
    fGuardTicks = 0;
    gHidMatched = 1;
    gHidPublished = 1;
    snprintf(gHidDriverClass, sizeof gHidDriverClass, "%s", driver->getMetaClass()->getClassName());
    printf("ELISH HID: matched %s after %u polls, displayUUID=%s\n",
           gHidDriverClass, static_cast<unsigned>(gHidMatchPolls), containerUUID());
    return true;
}

void ElishMacHidInput::matchTick(OSObject *owner, IOTimerEventSource *timer) {
    auto *self = OSDynamicCast(ElishMacHidInput, owner);
    if (!self) return;
    if (!self->match()) timer->setTimeoutMS(250);
    else if (self->fGuardTicks < kUsageGuardTicks) timer->setTimeoutMS(100);
}

void ElishMacHidInput::touchSend() {
    if (!match()) return;
    const uint32_t before = native_touch_seq;
    if ((before & 1u) || before == fLastSeq) return;
    __asm__ volatile("dmb ish" ::: "memory");
    unsigned count = native_touch_count;
    if (count > kTouchFingers) count = kTouchFingers;
    int ids[kTouchFingers] = {}, xs[kTouchFingers] = {}, ys[kTouchFingers] = {};
    for (unsigned i = 0; i < count; ++i) {
        ids[i] = native_touch_ids[i];
        xs[i] = native_touch_xs[i];
        ys[i] = native_touch_ys[i];
    }
    __asm__ volatile("dmb ish" ::: "memory");
    if (native_touch_seq != before) return;      // torn read: retry on the next frame
    fLastSeq = before;

    uint8_t report[1 + kTouchFingers * 6 + 1] = {};
    report[0] = 3u;
    unsigned slot = 0;
    int nextIds[kTouchFingers] = {}, nextX[kTouchFingers] = {}, nextY[kTouchFingers] = {};
    for (unsigned i = 0; i < count && slot < kTouchFingers; ++i, ++slot) {
        uint16_t x = 0, y = 0;
        mapCoords(fRotation, xs[i], ys[i], x, y);
        const unsigned id = static_cast<unsigned>(ids[i]) & 0xffu;
        uint8_t *finger = report + 1 + slot * 6;
        finger[0] = 3u;                           // tip down, Touch Valid
        finger[1] = static_cast<uint8_t>(id);
        finger[2] = static_cast<uint8_t>(x & 0xffu);
        finger[3] = static_cast<uint8_t>((x >> 8) & 0xffu);
        finger[4] = static_cast<uint8_t>(y & 0xffu);
        finger[5] = static_cast<uint8_t>((y >> 8) & 0xffu);
        nextIds[slot] = static_cast<int>(id);
        nextX[slot] = static_cast<int>(x);
        nextY[slot] = static_cast<int>(y);
    }
    const unsigned downCount = slot;
    // Identifiers that were down and are gone: tip up at the last known position, matched by identifier rather
    // than by slot because the producer packs its fingers when one lifts.
    for (unsigned j = 0; j < kTouchFingers; ++j) {
        const int id = fPrevIds[j];
        if (id < 0) continue;
        bool kept = false;
        for (unsigned i = 0; i < downCount && !kept; ++i)
            kept = static_cast<unsigned>(nextIds[i]) == (static_cast<unsigned>(id) & 0xffu);
        if (kept || slot >= kTouchFingers) continue;
        uint8_t *finger = report + 1 + slot * 6;
        finger[0] = 2u;                           // tip up, Touch Valid kept
        finger[1] = static_cast<uint8_t>(id & 0xff);
        finger[2] = static_cast<uint8_t>(fPrevX[j] & 0xff);
        finger[3] = static_cast<uint8_t>((fPrevX[j] >> 8) & 0xff);
        finger[4] = static_cast<uint8_t>(fPrevY[j] & 0xff);
        finger[5] = static_cast<uint8_t>((fPrevY[j] >> 8) & 0xff);
        ++slot;
        gHidTouchLifts = gHidTouchLifts + 1;
    }
    if (!slot) return;
    report[1 + kTouchFingers * 6] = static_cast<uint8_t>(slot);

    gHidTouchSend = gHidTouchSend + 1;
    IOBufferMemoryDescriptor *buffer = IOBufferMemoryDescriptor::withBytes(report, sizeof(report), kIODirectionNone);
    const IOReturn result = buffer ? handleReport(buffer, kIOHIDReportTypeInput, 0) : kIOReturnNoMemory;
    OSSafeReleaseNULL(buffer);
    gHidLastResult = static_cast<int>(result);
    if (result == kIOReturnSuccess) {
        for (unsigned j = 0; j < kTouchFingers; ++j) {
            if (j < downCount) {
                fPrevIds[j] = nextIds[j]; fPrevX[j] = nextX[j]; fPrevY[j] = nextY[j];
            } else {
                fPrevIds[j] = -1;
            }
        }
        gHidTouchReports = gHidTouchReports + 1;
        native_touch_hid_reports = native_touch_hid_reports + 1;
    } else {
        gHidTouchErrors = gHidTouchErrors + 1;
        // An error may follow partial delivery. Retain every potentially down contact so the next frame lifts it.
        for (unsigned i = 0; i < downCount; ++i) {
            bool known = false;
            for (unsigned j = 0; j < kTouchFingers && !known; ++j) known = fPrevIds[j] == nextIds[i];
            if (known) continue;
            for (unsigned j = 0; j < kTouchFingers; ++j) {
                if (fPrevIds[j] < 0) {
                    fPrevIds[j] = nextIds[i]; fPrevX[j] = nextX[i]; fPrevY[j] = nextY[i];
                    break;
                }
            }
        }
    }
    const uint32_t n = ++fTouchDispatches;
    if (n == 1u || (n % 1000u) == 0u || result != kIOReturnSuccess) {
        printf("ELISH HID: touch#%u down=%u entries=%u xy=%d,%d rc=0x%x\n",
               static_cast<unsigned>(n), static_cast<unsigned>(downCount), static_cast<unsigned>(slot),
               downCount ? nextX[0] : -1, downCount ? nextY[0] : -1, static_cast<unsigned>(result));
    }
}

IOReturn ElishMacHidInput::touchAction(OSObject *owner, void *, void *, void *, void *) {
    auto *self = OSDynamicCast(ElishMacHidInput, owner);
    if (!self) return kIOReturnSuccess;
    self->touchSend();
    return kIOReturnSuccess;
}

void ElishMacHidInput::volHoldTick(OSObject *owner, IOTimerEventSource *) {
    auto *self = OSDynamicCast(ElishMacHidInput, owner);
    if (!self || !self->fVolHeld) return;
    self->fVolHeld = false;
    self->sendButtonsReport(self->fHeldMask);
}

void ElishMacHidInput::a11yTick(OSObject *owner, IOTimerEventSource *timer) {
    auto *self = OSDynamicCast(ElishMacHidInput, owner);
    if (!self || self->fA11yDone) return;
    if (!self->fA11yPressed && native_legacy_transfer_calls < self->fA11yTargetFrame) {
        timer->setTimeoutMS(1000);
        return;
    }
    const bool pressed = !self->fA11yPressed;
    const IOReturn rc = pressed ? self->sendKeyboardReport(0x0Cu, 0x3Eu) : self->sendKeyboardReport(0u, 0u);
    printf("ELISH HID: auto a11y shortcut %s rc=0x%x frame=%u\n",
           pressed ? "down" : "up", static_cast<unsigned>(rc), native_legacy_transfer_calls);
    self->fA11yPressed = pressed;
    if (pressed) {
        timer->setTimeoutMS(120);
    } else {
        self->fA11yDone = true;
    }
}

IOReturn ElishMacHidInput::buttonsAction(OSObject *owner, void *mask, void *, void *, void *) {
    auto *self = OSDynamicCast(ElishMacHidInput, owner);
    if (!self) return kIOReturnSuccess;
    const uint32_t bits = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(mask)) & 0x0Eu;

    // Volume Up + Volume Down chord -> Option-Command-F5 (Accessibility Shortcuts / On-Screen Keyboard).
    if ((bits & kBtnVolBoth) == kBtnVolBoth && !self->fVolChordDown) {
        self->fVolChordDown = true;
        if (self->fVolHeld) {
            self->fVolHeld = false;
            if (self->fVolHoldTimer) self->fVolHoldTimer->cancelTimeout();
        } else {
            self->sendButtonsReport(0u);
        }
    }
    if (self->fVolChordDown) {
        if (bits) return kIOReturnSuccess;
        self->fVolChordDown = false;
        self->fHeldMask = 0;
        self->sendA11yChord();
        return kIOReturnSuccess;
    }
    if (self->fVolHeld) {
        self->fVolHeld = false;
        if (self->fVolHoldTimer) self->fVolHoldTimer->cancelTimeout();
        self->sendButtonsReport(self->fHeldMask);
    } else if (self->fVolHoldTimer && (bits & kBtnVolBoth) && !(self->fHeldMask & kBtnVolBoth)) {
        self->fVolHeld = true;
        self->fHeldMask = bits;
        self->fVolHoldTimer->setTimeoutMS(kChordWindowMs);
        return kIOReturnSuccess;
    }
    self->fHeldMask = bits;
    self->sendButtonsReport(bits);
    return kIOReturnSuccess;
}

void ElishMacHidInput::touchNotify(void *context) {
    gHidTouchNotify = gHidTouchNotify + 1;
    auto *self = static_cast<ElishMacHidInput *>(context);
    if (self && self->fInputLoop) {
        self->fInputLoop->runAction(&ElishMacHidInput::touchAction, self);
    }
}

void ElishMacHidInput::buttonsNotify(void *context, uint32_t mask) {
    auto *self = static_cast<ElishMacHidInput *>(context);
    if (self && self->fInputLoop) {
        self->fInputLoop->runAction(&ElishMacHidInput::buttonsAction, self,
                                    reinterpret_cast<void *>(static_cast<uintptr_t>(mask)));
    }
}

bool ElishMacHidInput::start(IOService *provider) {
    fInputLoop = IOWorkLoop::workLoop();
    if (!fInputLoop) return false;
    for (unsigned i = 0; i < kTouchFingers; ++i) { fPrevIds[i] = -1; fPrevX[i] = 0; fPrevY[i] = 0; }
    unsigned rot = 0;
    if (PE_parse_boot_argn("elish-touch-rot", &rot, sizeof(rot))) {
        fRotation = rot & 3u;
    }
    if (!setProperty("HIDDefaultBehavior", kOSBooleanTrue)) return false;
    setProperty("Built-In", kOSBooleanTrue);
    setProperty("DisplayIntegrated", kOSBooleanTrue);
    setProperty("DigitizerCollectionDispatch", kOSBooleanTrue);
    setProperty("AbsoluteAxisBoundsRemovalPercentage", static_cast<unsigned long long>(0), 32);
    setProperty("kUSBContainerID", containerUUID());
    setProperty("displayUUID", containerUUID());

    fMatchTimer = IOTimerEventSource::timerEventSource(this, &ElishMacHidInput::matchTick);
    if (!fMatchTimer || fInputLoop->addEventSource(fMatchTimer) != kIOReturnSuccess) {
        OSSafeReleaseNULL(fMatchTimer);
        return false;
    }
    if (!IOHIDDevice::start(provider)) {
        fInputLoop->removeEventSource(fMatchTimer);
        OSSafeReleaseNULL(fMatchTimer);
        return false;
    }
    fMatchTimer->setTimeoutMS(1);

    fVolHoldTimer = IOTimerEventSource::timerEventSource(this, &ElishMacHidInput::volHoldTick);
    if (fVolHoldTimer && fInputLoop->addEventSource(fVolHoldTimer) != kIOReturnSuccess) {
        OSSafeReleaseNULL(fVolHoldTimer);
    }

    fVolChordTimer = IOTimerEventSource::timerEventSource(this, &ElishMacHidInput::volChordTick);
    if (fVolChordTimer && fInputLoop->addEventSource(fVolChordTimer) != kIOReturnSuccess) {
        OSSafeReleaseNULL(fVolChordTimer);
    }

    unsigned a11y = 0;
    if (PE_parse_boot_argn("elish-a11y", &a11y, sizeof(a11y))
        && (a11y == 1 || (a11y >= 120 && a11y <= 3000))) {
        if (a11y != 1) fA11yTargetFrame = a11y;
        fA11yTimer = IOTimerEventSource::timerEventSource(this, &ElishMacHidInput::a11yTick);
        if (fA11yTimer && fInputLoop->addEventSource(fA11yTimer) == kIOReturnSuccess) {
            fA11yTimer->setTimeoutMS(1000);
            printf("ELISH HID: auto a11y shortcut armed (target frame %u)\n", fA11yTargetFrame);
        } else {
            OSSafeReleaseNULL(fA11yTimer);
        }
    }

    native_touch_set_sink(&ElishMacHidInput::touchNotify, this);
    native_buttons_set_sink(&ElishMacHidInput::buttonsNotify, this);
    printf("ELISH HID: started (rot=%u, touch=10-finger, vol-chord=Opt+Cmd+F5)\n", fRotation);
    return true;
}

void ElishMacHidInput::stop(IOService *provider) {
    native_touch_set_sink(nullptr, nullptr);
    native_buttons_set_sink(nullptr, nullptr);
    gHidMatched = 0;
    gHidPublished = 0;
    OSSafeReleaseNULL(fTouchInterface);
    if (fMatchTimer) {
        fMatchTimer->cancelTimeout();
        if (fInputLoop) fInputLoop->removeEventSource(fMatchTimer);
        OSSafeReleaseNULL(fMatchTimer);
    }
    if (fVolHoldTimer) {
        fVolHoldTimer->cancelTimeout();
        if (fInputLoop) fInputLoop->removeEventSource(fVolHoldTimer);
        OSSafeReleaseNULL(fVolHoldTimer);
    }
    if (fVolChordTimer) {
        fVolChordTimer->cancelTimeout();
        if (fInputLoop) fInputLoop->removeEventSource(fVolChordTimer);
        OSSafeReleaseNULL(fVolChordTimer);
    }
    if (fA11yTimer) {
        fA11yTimer->cancelTimeout();
        if (fInputLoop) fInputLoop->removeEventSource(fA11yTimer);
        OSSafeReleaseNULL(fA11yTimer);
    }
    IOHIDDevice::stop(provider);
}

void ElishMacHidInput::free() {
    OSSafeReleaseNULL(fEventDriver);
    OSSafeReleaseNULL(fTouchInterface);
    OSSafeReleaseNULL(fInputLoop);
    IOHIDDevice::free();
}

static bool gHidStarted = false;
static ElishMacHidInput *gHidDevice = nullptr;

extern "C" void elish_touch_hid_probe(void) {
    if (gHidStarted) return;
    gHidStarted = true;
    gHidStage = 1;

    const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily");
    gHidFamilyStatus = static_cast<int>(loaded);
    printf("ELISH HID: IOHIDFamily=%d\n", static_cast<int>(loaded));
    if (loaded != kOSReturnSuccess && loaded != kOSKextReturnStartStopError) return;
    gHidStage = 2;

    const auto driverLoad = OSKext::loadKextWithIdentifier(
        "com.apple.iokit.IOHIDEventDriver", true, false,
        kOSKextExcludeNone, kOSKextExcludeNone, nullptr);
    gHidDriverLoadStatus = static_cast<int>(driverLoad);
    printf("ELISH HID: IOHIDEventDriver=%d\n", static_cast<int>(driverLoad));

    const OSSymbol *className = OSSymbol::withCString("IOHIDDevice");
    const OSMetaClass *deviceMeta = className ? OSMetaClass::getMetaClassWithName(className) : nullptr;
    gHidClassSize = deviceMeta ? deviceMeta->getClassSize() : 0;
    OSSafeReleaseNULL(className);
    if (gHidClassSize != sizeof(IOHIDDevice)) {
        printf("ELISH HID: IOHIDDevice class size %u != %u\n",
               static_cast<unsigned>(gHidClassSize), static_cast<unsigned>(sizeof(IOHIDDevice)));
        return;
    }

    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        printf("ELISH HID: preModLoad failed\n");
        return;
    }
    elish_mac_hid_static_init();
    const OSReturn meta = OSMetaClass::postModLoad(handle);
    gHidPostModStatus = static_cast<int>(meta);
    if (meta != kOSReturnSuccess) {
        printf("ELISH HID: postModLoad failed=%d\n", static_cast<int>(meta));
        return;
    }
    gHidStage = 3;

    OSDictionary *match = IOService::serviceMatching("IOHIDResource");
    IOService *res = match ? IOService::waitForMatchingService(match, 5000000000ULL) : nullptr;
    const bool fromHidRes = (res != nullptr);
    if (!res) {
        res = IOService::getResourceService();
        if (res) res->retain();
    }
    OSSafeReleaseNULL(match);
    gHidResource = res ? 1u : 0u;
    gHidFromHidRes = fromHidRes ? 1u : 0u;
    if (!res) {
        printf("ELISH HID: no IOHIDResource/IOResources\n");
        return;
    }
    printf("ELISH HID: provider=%s (IOHIDResource=%u)\n",
           res->getMetaClass()->getClassName(), fromHidRes ? 1u : 0u);
    gHidStage = 4;

    ElishMacHidInput *dev = new ElishMacHidInput;
    if (!dev || !dev->init() || !dev->attach(res)) {
        printf("ELISH HID: init/attach failed\n");
        if (dev) dev->release();
        res->release();
        return;
    }
    gHidAttachResult = 1;
    gHidStage = 5;
    if (!dev->start(res)) {
        printf("ELISH HID: start failed\n");
        dev->detach(res);
        dev->release();
        res->release();
        return;
    }
    gHidStartResult = 1;
    gHidStage = 6;
    gHidDevice = dev;
    res->release();
}

extern "C" void elish_hid_snapshot(char *out, unsigned size) {
    if (!out || !size) return;
    snprintf(out, size,
        "ELISH HID st=%u fam=%d drv=%d post=%d res=%u/%u att=%u s=%u sz=%u\n"
        "match=%u polls=%u pub=%u cls=%.15s\n"
        "touch n=%u s=%u rep=%u lift=%u err=%u rc=%d",
        static_cast<unsigned>(gHidStage), static_cast<int>(gHidFamilyStatus), static_cast<int>(gHidDriverLoadStatus),
        static_cast<int>(gHidPostModStatus), static_cast<unsigned>(gHidResource), static_cast<unsigned>(gHidFromHidRes),
        static_cast<unsigned>(gHidAttachResult), static_cast<unsigned>(gHidStartResult),
        static_cast<unsigned>(gHidClassSize),
        static_cast<unsigned>(gHidMatched), static_cast<unsigned>(gHidMatchPolls), static_cast<unsigned>(gHidPublished),
        gHidDriverClass[0] ? gHidDriverClass : "-",
        static_cast<unsigned>(gHidTouchNotify), static_cast<unsigned>(gHidTouchSend),
        static_cast<unsigned>(gHidTouchReports), static_cast<unsigned>(gHidTouchLifts),
        static_cast<unsigned>(gHidTouchErrors), static_cast<int>(gHidLastResult));
}

extern "C" void elish_hid_buttons_observed(unsigned mask, int result) {
    printf("ELISH KEYS: HID mask=%x status=0x%x\n", mask, static_cast<unsigned>(result));
}

extern "C" int native_hid_input_probe(void) {
    elish_touch_hid_probe();
    return gHidDevice ? 1 : 0;
}
