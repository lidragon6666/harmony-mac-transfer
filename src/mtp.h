#pragma once
// HarmonyOS <-> Mac file transfer: MTP client core (C++17).
// Transport-agnostic: USB (libusb) on macOS, mock transport in tests.
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace hm {

// ---- transport -------------------------------------------------------------
// Bulk endpoints only. read() returns bytes read (may be short); throws on error.
struct Transport {
    virtual ~Transport() = default;
    virtual void write(const uint8_t* data, size_t len) = 0;
    virtual size_t read(uint8_t* data, size_t len) = 0;  // blocking
    virtual std::string describe() const = 0;
};

struct Error : std::runtime_error { using std::runtime_error::runtime_error; };

// ---- datasets --------------------------------------------------------------
struct DeviceInfo {
    uint16_t standardVersion = 0;
    uint32_t vendorExtensionId = 0;
    uint16_t vendorExtensionVersion = 0;
    std::string vendorExtensionDesc;
    uint16_t functionalMode = 0;
    std::vector<uint16_t> operationsSupported;
    std::vector<uint16_t> eventsSupported;
    std::vector<uint16_t> devicePropertiesSupported;
    std::vector<uint16_t> captureFormats;
    std::vector<uint16_t> imageFormats;
    std::string manufacturer, model, deviceVersion, serialNumber;
    bool supports(uint16_t op) const;
};

struct StorageInfo {
    uint32_t id = 0;
    uint16_t storageType = 0, filesystemType = 0, accessCapability = 0;
    uint64_t maxCapacity = 0, freeSpaceBytes = 0;
    uint32_t freeSpaceObjects = 0;
    std::string description, volumeLabel;
};

struct ObjectInfo {
    uint32_t handle = 0;
    uint32_t storageId = 0;
    uint16_t format = 0;              // 0x3001 = folder (association)
    uint16_t protectionStatus = 0;
    uint64_t compressedSize = 0;      // 0xFFFFFFFF means >=4GiB, see prop list
    uint32_t parent = 0;
    std::string filename;
    std::string captureDate, modificationDate;
    bool isFolder() const { return format == 0x3001; }
};

// progress: (bytesDone, bytesTotal) ; return false to cancel
using ProgressFn = std::function<bool(uint64_t, uint64_t)>;

// ---- session ---------------------------------------------------------------
class Session {
public:
    explicit Session(std::unique_ptr<Transport> t) : t_(std::move(t)) {}
    ~Session();

    DeviceInfo deviceInfo();                 // also caches operations list
    void open();
    void close();
    std::vector<uint32_t> storageIds();
    StorageInfo storageInfo(uint32_t id);
    // parent 0xFFFFFFFF = root of storage
    std::vector<uint32_t> objectHandles(uint32_t storageId, uint32_t parent = 0xFFFFFFFFu);
    ObjectInfo objectInfo(uint32_t handle);
    std::vector<ObjectInfo> list(uint32_t storageId, uint32_t parent = 0xFFFFFFFFu);

    // download object to a local file path (streaming)
    void getObject(uint32_t handle, const std::string& localPath, ProgressFn progress = {});
    // upload local file into parent folder (0xFFFFFFFF = storage root); returns new handle
    uint32_t sendObject(uint32_t storageId, uint32_t parent, const std::string& localPath,
                        const std::string& remoteName, ProgressFn progress = {});
    uint32_t makeFolder(uint32_t storageId, uint32_t parent, const std::string& name);
    void deleteObject(uint32_t handle);      // folders: device deletes recursively or errors

    // resolve "/Download/a.txt" style path within a storage; throws if not found
    ObjectInfo resolvePath(uint32_t storageId, const std::string& path);

private:
    struct Response { uint16_t code; std::vector<uint32_t> params; };
    void sendCommand(uint16_t op, const std::vector<uint32_t>& params);
    // reads one container; if data phase, streams payload to sink (or buffers if sink null)
    Response readResponse(std::vector<uint8_t>* dataOut,
                          const std::function<void(const uint8_t*, size_t)>* sink,
                          uint64_t* dataTotal);
    Response transact(uint16_t op, const std::vector<uint32_t>& params,
                      std::vector<uint8_t>* dataOut = nullptr);
    std::unique_ptr<Transport> t_;
    uint32_t tid_ = 0;
    bool open_ = false;
    DeviceInfo info_;
    bool haveInfo_ = false;
};

// ---- USB transport (libusb) -------------------------------------------------
struct UsbDeviceDesc {
    uint16_t vid = 0, pid = 0;
    std::string manufacturer, product, serial;
    int bus = 0, address = 0;
};
// List USB devices exposing a PTP/MTP interface (class 6/1/1 or vendor MTP).
std::vector<UsbDeviceDesc> listMtpDevices();
// Human-readable dump of every USB device and its interfaces (diagnostics).
std::string dumpUsbDevices();
// Open first matching device (vid=0 => any). Throws hm::Error with guidance.
std::unique_ptr<Transport> openUsbTransport(uint16_t vid = 0, uint16_t pid = 0);

}  // namespace hm
