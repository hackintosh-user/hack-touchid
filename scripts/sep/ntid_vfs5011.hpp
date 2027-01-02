// HTID: VFS5011 (138a:0018) swipe sensor driver for NativeTouchID. BSD 3-Clause.
#ifndef NTID_VFS5011_HPP
#define NTID_VFS5011_HPP

#include <atomic>
#include <mutex>
#include <thread>

#include "../../matcher/press/ntid_press_session.hpp"
#include "../../transport/ntid_usb_iokit.hpp"
#include "../ntid_sensor.hpp"

class NTIDVFS5011Sensor final : public INTIDSensorDriver {
public:
    ~NTIDVFS5011Sensor() override { close(); }
    static const NTIDSensorDescriptor &staticDescriptor();
    const NTIDSensorDescriptor &descriptor() const override { return staticDescriptor(); }

    bool probe(std::string *detailOut = nullptr) const override;
    bool open(const NTIDSensorInitOptions &options, const NTIDSensorCallbacks &callbacks,
              std::string *errorOut = nullptr) override;
    void close() override;
    bool isOpen() const override { return opened_.load(); }
    std::string serialNumber() const override { return "VFS5011"; }
    std::string statusSummary() const override { return opened_.load() ? "vfs5011:ready" : "vfs5011:closed"; }

    bool startEnroll(uint64_t opId, uint32_t uid, const uint8_t uuid[16], std::string *errorOut = nullptr) override;
    bool continueEnroll(uint64_t opId, std::string *errorOut = nullptr) override;
    bool startMatch(uint64_t opId, const std::vector<NTIDIdentityBlob> &gallery, bool extendEnroll,
                    bool allowAdaptiveUpdate, std::string *errorOut = nullptr) override;
    bool startPresenceDetect(uint64_t opId, std::string *errorOut = nullptr) override;
    void cancelOperation(uint64_t opId) override;
    void prepareForSleep() override;
    void handleWake() override;

private:
    enum class Mode : uint32_t { Idle, Enroll, Match, Presence };

    bool start(uint64_t opId, Mode mode, std::string *errorOut);
    bool openUsb(std::string *errorOut);
    void closeUsb();
    void abortRead();
    bool capture(uint64_t opId, NTIDGrayFrame &frame, bool &tooShort, std::string &error);
    bool active(uint64_t opId) const { return !stop_ && !sleeping_ && activeOpId_.load() == opId; }
    void log(const std::string &m) const;
    void workerLoop();

    NTIDUSBDevice usb_;
    NTIDSensorCallbacks callbacks_ {};
    NTIDPressSession press_;
    std::mutex mutex_;
    std::mutex usbMutex_; // keeps aborts from racing a close
    std::vector<NTIDPressGallerySlot> gallery_;
    bool allowAdaptive_ {true};
    std::atomic<bool> opened_ {false}, stop_ {false}, sleeping_ {false}, reopen_ {false};
    std::atomic<uint64_t> activeOpId_ {0};
    std::atomic<Mode> mode_ {Mode::Idle};
    std::thread worker_;
};

#endif
