// HTID: VFS5011 (138a:0018) swipe sensor driver for NativeTouchID. BSD 3-Clause.
// One swipe is handed to the press matcher as one fixed-size frame.
#include "ntid_vfs5011.hpp"

#include <algorithm>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LIBUSB_ENDPOINT_IN 0x80
#define LIBUSB_ENDPOINT_OUT 0x00
#include "vfs5011_proto.h"
#include "vfs5011_tables.inc"   // generated from HTID's vfs5011_daemon.c
#include "vfs5011_assemble.inc" // generated from HTID's vfs5011_daemon.c

namespace {
constexpr uint16_t kVID = 0x138a, kPID = 0x0018;
constexpr uint32_t kFrameHeight = 256;
constexpr int kMinLines = 100;
constexpr uint32_t kSamples = 8;
constexpr uint32_t kIoTimeoutMs = 3000;

// The matcher needs every frame to be the same size: crop long swipes around
// the middle and pad short ones with their average gray.
void fitFrame(const unsigned char *img, int height, NTIDGrayFrame &out) {
    const size_t w = VFS5011_IMAGE_WIDTH;
    uint64_t sum = 0;
    for (size_t i = 0; i < w * static_cast<size_t>(height); i++)
        sum += img[i];
    out.width = VFS5011_IMAGE_WIDTH;
    out.height = kFrameHeight;
    out.pixels.assign(w * kFrameHeight, static_cast<uint8_t>(sum / (w * static_cast<size_t>(height))));
    const int rows = std::min<int>(height, kFrameHeight);
    const int src = (height - rows) / 2, dst = (static_cast<int>(kFrameHeight) - rows) / 2;
    memcpy(out.pixels.data() + w * dst, img + w * src, w * rows);
}
} // namespace

const NTIDSensorDescriptor &NTIDVFS5011Sensor::staticDescriptor() {
    static const NTIDSensorDescriptor desc = [] {
        NTIDSensorDescriptor d {};
        d.id = "vfs5011";
        d.displayName = "Validity VFS5011 (HTID)";
        d.vendor = "Validity";
        d.usbMatches = {{kVID, kPID}};
        d.capabilities = kNTIDSensorCapMatchOnHost;
        d.enrollSamples = kSamples;
        return d;
    }();
    return desc;
}

bool NTIDVFS5011Sensor::probe(std::string *detailOut) const {
    bool present = !NTIDUSBDevice::enumerateDevices(kVID, kPID).empty();
    if (present && detailOut)
        *detailOut = "138a:0018";
    return present;
}

void NTIDVFS5011Sensor::log(const std::string &m) const {
    if (callbacks_.onLog)
        callbacks_.onLog("vfs5011: " + m);
}

bool NTIDVFS5011Sensor::openUsb(std::string *errorOut) {
    std::lock_guard<std::mutex> lock(usbMutex_);
    return usb_.open(kVID, kPID, 0, 0x01, 0x81, errorOut, 0x82);
}

void NTIDVFS5011Sensor::closeUsb() {
    std::lock_guard<std::mutex> lock(usbMutex_);
    usb_.close();
}

void NTIDVFS5011Sensor::abortRead() {
    std::lock_guard<std::mutex> lock(usbMutex_);
    usb_.abortAltIn();
}

bool NTIDVFS5011Sensor::open(const NTIDSensorInitOptions &, const NTIDSensorCallbacks &callbacks,
                             std::string *errorOut) {
    close();
    callbacks_ = callbacks;
    press_.reset();
    stop_ = sleeping_ = reopen_ = false;
    if (!openUsb(errorOut))
        return false;
    closeUsb(); // each swipe opens the sensor again
    log("driver rev 3: reopen per swipe");
    opened_ = true;
    worker_ = std::thread(&NTIDVFS5011Sensor::workerLoop, this);
    return true;
}

void NTIDVFS5011Sensor::close() {
    stop_ = true;
    activeOpId_ = 0;
    abortRead();
    if (worker_.joinable())
        worker_.join();
    closeUsb();
    opened_ = false;
}

bool NTIDVFS5011Sensor::start(uint64_t opId, Mode mode, std::string *errorOut) {
    if (!opened_ || opId == 0) {
        if (errorOut)
            *errorOut = "VFS5011 is not open";
        return false;
    }
    mode_ = mode;
    activeOpId_ = opId;
    return true;
}

bool NTIDVFS5011Sensor::startEnroll(uint64_t opId, uint32_t, const uint8_t[16], std::string *errorOut) {
    return start(opId, Mode::Enroll, errorOut);
}

bool NTIDVFS5011Sensor::continueEnroll(uint64_t opId, std::string *) { return activeOpId_.load() == opId; }

bool NTIDVFS5011Sensor::startMatch(uint64_t opId, const std::vector<NTIDIdentityBlob> &gallery, bool,
                                   bool allowAdaptiveUpdate, std::string *errorOut) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        gallery_ = press_.decodeGallery(gallery);
        allowAdaptive_ = allowAdaptiveUpdate;
    }
    return start(opId, Mode::Match, errorOut);
}

bool NTIDVFS5011Sensor::startPresenceDetect(uint64_t opId, std::string *errorOut) {
    return start(opId, Mode::Presence, errorOut);
}

void NTIDVFS5011Sensor::cancelOperation(uint64_t opId) {
    if (opId == 0 || activeOpId_.load() == opId) {
        activeOpId_ = 0;
        abortRead();
    }
}

void NTIDVFS5011Sensor::prepareForSleep() {
    sleeping_ = true;
    abortRead();
}

void NTIDVFS5011Sensor::handleWake() {
    reopen_ = true;
    sleeping_ = false;
}

bool NTIDVFS5011Sensor::capture(uint64_t opId, NTIDGrayFrame &frame, bool &tooShort, std::string &error) {
    auto run = [&](const usb_action *seq, size_t count) {
        std::vector<uint8_t> reply;
        for (size_t i = 0; i < count; i++) {
            const usb_action &a = seq[i];
            bool ok = false;
            size_t got = 0;
            // A stalled pipe is normal when re-arming after a swipe: clear it and retry, as HTID does.
            for (int attempt = 0; attempt < 3 && !ok && active(opId); attempt++) {
                error.clear();
                if (a.type == ACTION_SEND) {
                    ok = usb_.bulkWrite(a.data, a.size, kIoTimeoutMs, &error);
                } else {
                    reply.assign(a.size, 0);
                    ok = a.endpoint == VFS5011_IN_ENDPOINT_CTRL
                             ? usb_.bulkRead(reply.data(), reply.size(), got, kIoTimeoutMs, nullptr, &error)
                             : usb_.bulkReadAlt(reply.data(), reply.size(), got, kIoTimeoutMs, nullptr, &error);
                }
                if (!ok) {
                    usb_.clearStalls();
                    usleep(100000U);
                }
            }
            if (ok && a.type != ACTION_SEND && a.data)
                ok = got == static_cast<size_t>(a.correct_reply_size) && memcmp(reply.data(), a.data, got) == 0;
            if (!ok) {
                error = "init step " + std::to_string(i + 1) + " failed " + error;
                return false;
            }
        }
        return true;
    };
    if (!run(vfs5011_initialization, sizeof(vfs5011_initialization) / sizeof(usb_action)) ||
        !run(vfs5011_initiate_capture, sizeof(vfs5011_initiate_capture) / sizeof(usb_action)))
        return false;

    std::vector<uint8_t> chunk(CAPTURE_LINES * VFS5011_LINE_SIZE), lines, pending;
    int recorded = 0, captured = 0, empty = 0;
    bool done = false;
    while (!done && active(opId)) {
        size_t got = 0;
        // No timeout: a timed-out read would drop bytes. Cancel and sleep abort the pipe.
        if (!usb_.bulkReadAlt(chunk.data(), chunk.size(), got, 0, nullptr, &error))
            return false;
        pending.insert(pending.end(), chunk.begin(), chunk.begin() + got);
        size_t used = 0;
        for (; used + VFS5011_LINE_SIZE <= pending.size() && !done; used += VFS5011_LINE_SIZE) {
            unsigned char *line = pending.data() + used;
            if (get_deviation(line + 8, VFS5011_IMAGE_WIDTH) < DEVIATION_THRESHOLD) {
                if (captured == 0)
                    continue;
                empty++;
            } else {
                empty = 0;
            }
            if (++captured == 1 && callbacks_.onFingerDown)
                callbacks_.onFingerDown();
            if (recorded == 0 || get_diff_norm(lines.data() + lines.size() - VFS5011_LINE_SIZE + 8, line + 8,
                                               VFS5011_IMAGE_WIDTH) >= DIFFERENCE_THRESHOLD) {
                lines.insert(lines.end(), line, line + VFS5011_LINE_SIZE);
                recorded++;
            }
            done = empty >= STOP_CHECK_LINES || recorded >= MAX_LINES_TOTAL || captured >= MAX_LINES_READ;
        }
        pending.erase(pending.begin(), pending.begin() + used);
    }
    if (!done)
        return false; // cancelled

    int height = 0;
    unsigned char *image = recorded >= 2 ? assemble_lines(lines.data(), recorded, MAX_LINES_TOTAL, &height) : nullptr;
    tooShort = !image || height < kMinLines;
    if (!tooShort)
        fitFrame(image, height, frame);
    log("swipe rows=" + std::to_string(height));
    free(image);
    return true;
}

void NTIDVFS5011Sensor::workerLoop() {
    auto logFn = [this](const std::string &m) { log(m); };
    while (!stop_) {
        const uint64_t opId = activeOpId_.load();
        if (opId == 0 || sleeping_) {
            usleep(100000U);
            continue;
        }
        std::string error;
        if (reopen_.exchange(false) || !usb_.isOpen()) {
            if (!openUsb(&error)) {
                log("reopen failed: " + error);
                reopen_ = true;
                usleep(1000000U);
                continue;
            }
        }

        NTIDGrayFrame frame {};
        bool tooShort = false;
        const bool captured_ok = capture(opId, frame, tooShort, error);
        // HTID's own daemon opens the sensor fresh for every swipe; do the same.
        closeUsb();
        if (!captured_ok) {
            if (active(opId)) {
                log("capture failed: " + error);
                usleep(500000U);
            }
            continue;
        }
        if (!active(opId))
            continue;

        const Mode mode = mode_.load();
        if (mode != Mode::Presence && tooShort) {
            if (callbacks_.onCaptureFeedback)
                callbacks_.onCaptureFeedback(opId, NTIDCaptureFeedback::TooShort);
        } else if (mode == Mode::Enroll) {
            press_.handleEnrollFrame(opId, activeOpId_, kSamples, frame, callbacks_,
                                     [this]() { activeOpId_ = 0; }, logFn);
        } else if (mode == Mode::Match) {
            press_.handleMatchFrame(
                opId, activeOpId_,
                [this](std::vector<NTIDPressGallerySlot> &out, bool &adaptive) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    out = gallery_;
                    adaptive = allowAdaptive_;
                    return true;
                },
                frame, callbacks_, logFn);
        }
        if (callbacks_.onFingerUp)
            callbacks_.onFingerUp();
    }
}
