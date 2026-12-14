#include "mtp.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kStorageId = 0x00010001;
constexpr uint32_t kRoot = 0xFFFFFFFFu;

constexpr uint16_t kGetDeviceInfo = 0x1001;
constexpr uint16_t kOpenSession = 0x1002;
constexpr uint16_t kCloseSession = 0x1003;
constexpr uint16_t kGetStorageIDs = 0x1004;
constexpr uint16_t kGetStorageInfo = 0x1005;
constexpr uint16_t kGetObjectHandles = 0x1007;
constexpr uint16_t kGetObjectInfo = 0x1008;
constexpr uint16_t kGetObject = 0x1009;
constexpr uint16_t kDeleteObject = 0x100B;
constexpr uint16_t kSendObjectInfo = 0x100C;
constexpr uint16_t kSendObject = 0x100D;

constexpr uint16_t kCommand = 1;
constexpr uint16_t kData = 2;
constexpr uint16_t kResponse = 3;
constexpr uint16_t kResponseOk = 0x2001;
constexpr uint16_t kAssociation = 0x3001;
constexpr uint16_t kText = 0x3004;
constexpr uint16_t kJpeg = 0x3801;

void put16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8));
}

void put32(std::vector<uint8_t>& out, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}

void put64(std::vector<uint8_t>& out, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i)
        out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}

uint16_t get16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) |
           static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}

uint32_t get32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint32_t get32(const std::vector<uint8_t>& bytes, size_t offset) {
    return get32(bytes.data() + offset);
}

std::vector<uint32_t> decodeUtf8(const std::string& text) {
    std::vector<uint32_t> result;
    size_t i = 0;
    while (i < text.size()) {
        const uint8_t first = static_cast<uint8_t>(text[i++]);
        auto cont = [&]() -> uint32_t {
            return static_cast<uint8_t>(text[i++]) & 0x3F;
        };
        if (first < 0x80) {
            result.push_back(first);
        } else if ((first & 0xE0) == 0xC0 && i < text.size()) {
            uint32_t cp = (first & 0x1F) << 6;
            cp |= cont();
            result.push_back(cp);
        } else if ((first & 0xF0) == 0xE0 && i + 1 < text.size()) {
            uint32_t cp = (first & 0x0F) << 12;
            cp |= cont() << 6;
            cp |= cont();
            result.push_back(cp);
        } else if ((first & 0xF8) == 0xF0 && i + 2 < text.size()) {
            uint32_t cp = (first & 0x07) << 18;
            cp |= cont() << 12;
            cp |= cont() << 6;
            cp |= cont();
            result.push_back(cp);
        } else {
            result.push_back(0xFFFD);
        }
    }
    return result;
}

std::string encodeUtf8(uint32_t cp) {
    std::string out;
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return out;
}

void putString(std::vector<uint8_t>& out, const std::string& text) {
    const auto codepoints = decodeUtf8(text);
    if (codepoints.empty()) {
        out.push_back(0);
        return;
    }

    const size_t units = codepoints.size() +
        static_cast<size_t>(std::count_if(codepoints.begin(), codepoints.end(),
                                          [](uint32_t cp) { return cp > 0xFFFF; }));
    out.push_back(static_cast<uint8_t>(std::min<size_t>(units + 1, 255)));
    for (uint32_t cp : codepoints) {
        if (cp <= 0xFFFF) {
            put16(out, static_cast<uint16_t>(cp));
        } else {
            cp -= 0x10000;
            put16(out, static_cast<uint16_t>(0xD800 | (cp >> 10)));
            put16(out, static_cast<uint16_t>(0xDC00 | (cp & 0x3FF)));
        }
    }
    put16(out, 0);
}

class DatasetReader {
public:
    explicit DatasetReader(const std::vector<uint8_t>& bytes) : bytes_(bytes) {}

    uint16_t u16() {
        require(2);
        const uint16_t value = get16(bytes_.data() + offset_);
        offset_ += 2;
        return value;
    }

    uint32_t u32() {
        require(4);
        const uint32_t value = get32(bytes_.data() + offset_);
        offset_ += 4;
        return value;
    }

    std::string string() {
        require(1);
        const uint8_t count = bytes_[offset_++];
        if (count == 0)
            return {};

        std::vector<uint16_t> units;
        units.reserve(count);
        for (uint8_t i = 0; i < count; ++i)
            units.push_back(u16());

        std::string result;
        for (size_t i = 0; i < units.size(); ++i) {
            uint32_t cp = units[i];
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < units.size() &&
                units[i + 1] >= 0xDC00 && units[i + 1] <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) +
                     (units[++i] - 0xDC00);
            }
            if (cp != 0)
                result += encodeUtf8(cp);
        }
        return result;
    }

private:
    void require(size_t count) const {
        if (offset_ + count > bytes_.size())
            throw hm::Error("Malformed dataset received by mock device");
    }

    const std::vector<uint8_t>& bytes_;
    size_t offset_ = 0;
};

struct FakeObject {
    uint32_t handle = 0;
    uint32_t parent = kRoot;
    uint16_t format = kText;
    std::string name;
    std::vector<uint8_t> content;
};

class FakeDevice {
public:
    FakeDevice() {
        addFolder(1, kRoot, "Download");
        addFolder(2, kRoot, "DCIM");
        addFile(3, 1, "hello.txt", "Hello HarmonyOS\n");
        addFile(4, 1, "中文文件.txt",
                std::string("\x00\x01\x02\x7F\x80\xFE\xFF", 7));
        addFile(5, 2, "IMG_0001.jpg",
                std::string("\xFF\xD8\xFF\xE0\x00\x10JFIF\x00\x01\x02"
                            "\x03\x04\x05\x06\xFF\xD9", 20));
        nextHandle_ = 6;
    }

    void acceptWrite(const uint8_t* data, size_t len) {
        incoming_.insert(incoming_.end(), data, data + len);
        while (incoming_.size() >= 12) {
            const uint32_t length = get32(incoming_, 0);
            if (length < 12)
                throw hm::Error("Invalid container from MTP client");
            if (incoming_.size() < length)
                return;

            std::vector<uint8_t> packet(incoming_.begin(),
                                        incoming_.begin() + length);
            incoming_.erase(incoming_.begin(), incoming_.begin() + length);
            process(packet);
        }
    }

    size_t read(uint8_t* out, size_t len) {
        const size_t count = std::min({len, static_cast<size_t>(7), outgoing_.size()});
        for (size_t i = 0; i < count; ++i) {
            out[i] = outgoing_.front();
            outgoing_.pop_front();
        }
        return count;
    }

private:
    void addFolder(uint32_t handle, uint32_t parent, const std::string& name) {
        objects_.emplace(handle, FakeObject{handle, parent, kAssociation, name, {}});
    }

    void addFile(uint32_t handle, uint32_t parent, const std::string& name,
                 const std::string& content, uint16_t format = kText) {
        objects_.emplace(handle, FakeObject{
            handle, parent, format,
            name, std::vector<uint8_t>(content.begin(), content.end())});
    }

    void queueContainer(uint16_t type, uint16_t code, uint32_t tid,
                        const std::vector<uint8_t>& payload) {
        std::vector<uint8_t> packet;
        put32(packet, static_cast<uint32_t>(12 + payload.size()));
        put16(packet, type);
        put16(packet, code);
        put32(packet, tid);
        packet.insert(packet.end(), payload.begin(), payload.end());
        outgoing_.insert(outgoing_.end(), packet.begin(), packet.end());
    }

    void respond(uint16_t code, uint32_t tid,
                 const std::vector<uint32_t>& params = {}) {
        std::vector<uint8_t> payload;
        for (uint32_t param : params)
            put32(payload, param);
        queueContainer(kResponse, code, tid, payload);
    }

    std::vector<uint8_t> deviceInfoDataset() const {
        std::vector<uint8_t> out;
        put16(out, 100);
        put32(out, 6);
        put16(out, 100);
        putString(out, "Mock MTP Device");
        put16(out, 0);

        const std::vector<uint16_t> operations = {
            kGetDeviceInfo, kOpenSession, kCloseSession, kGetStorageIDs,
            kGetStorageInfo, kGetObjectHandles, kGetObjectInfo, kGetObject,
            kDeleteObject, kSendObjectInfo, kSendObject
        };
        put32(out, static_cast<uint32_t>(operations.size()));
        for (uint16_t op : operations)
            put16(out, op);

        put32(out, 0); // events
        put32(out, 0); // device properties
        put32(out, 0); // capture formats
        put32(out, 0); // image formats
        putString(out, "Harmony Test Manufacturer");
        putString(out, "In-Memory MTP");
        putString(out, "1.0");
        putString(out, "MOCK-0001");
        return out;
    }

    std::vector<uint8_t> storageInfoDataset() const {
        std::vector<uint8_t> out;
        put16(out, 3); // fixed RAM
        put16(out, 3); // generic hierarchical
        put16(out, 0); // read/write
        put64(out, 1024ULL * 1024ULL * 1024ULL);
        put64(out, 1024ULL * 1024ULL * 1024ULL);
        put32(out, 10000);
        putString(out, "Mock Storage");
        putString(out, "Harmony");
        return out;
    }

    std::vector<uint8_t> objectInfoDataset(const FakeObject& object) const {
        std::vector<uint8_t> out;
        put32(out, kStorageId);
        put16(out, object.format);
        put16(out, 0); // protection status
        put32(out, static_cast<uint32_t>(object.content.size()));
        put16(out, 0); // thumbnail format
        put32(out, 0); // thumbnail size
        put32(out, 0); // thumbnail width
        put32(out, 0); // thumbnail height
        put32(out, 0); // image width
        put32(out, 0); // image height
        put32(out, 0); // image depth
        put32(out, object.parent);
        put16(out, object.format == kAssociation ? 1 : 0);
        put32(out, 0); // association description
        put32(out, 0); // sequence number
        putString(out, object.name);
        putString(out, "");
        putString(out, "");
        putString(out, "");
        return out;
    }

    void process(const std::vector<uint8_t>& packet) {
        const uint16_t type = get16(packet.data() + 4);
        const uint16_t code = get16(packet.data() + 6);
        const uint32_t tid = get32(packet.data() + 8);

        if (type == kCommand) {
            commandCode_ = code;
            commandTid_ = tid;
            commandParams_.clear();
            for (size_t offset = 12; offset + 4 <= packet.size(); offset += 4)
                commandParams_.push_back(get32(packet.data() + offset));
            processCommand();
            return;
        }

        if (type != kData || code != commandCode_ || tid != commandTid_)
            throw hm::Error("Unexpected data container from MTP client");

        std::vector<uint8_t> payload(packet.begin() + 12, packet.end());
        if (commandCode_ == kSendObjectInfo) {
            receiveObjectInfo(payload);
        } else if (commandCode_ == kSendObject) {
            if (pendingHandle_ == 0 || objects_.find(pendingHandle_) == objects_.end())
                throw hm::Error("SendObject without SendObjectInfo");
            objects_[pendingHandle_].content = std::move(payload);
            respond(kResponseOk, commandTid_);
            pendingHandle_ = 0;
        } else {
            throw hm::Error("Unexpected data phase from MTP client");
        }
    }

    void processCommand() {
        switch (commandCode_) {
        case kGetDeviceInfo:
            queueContainer(kData, commandCode_, commandTid_, deviceInfoDataset());
            respond(kResponseOk, commandTid_);
            break;
        case kOpenSession:
        case kCloseSession:
            respond(kResponseOk, commandTid_);
            break;
        case kGetStorageIDs: {
            std::vector<uint8_t> payload;
            put32(payload, 1);
            put32(payload, kStorageId);
            queueContainer(kData, commandCode_, commandTid_, payload);
            respond(kResponseOk, commandTid_);
            break;
        }
        case kGetStorageInfo:
            queueContainer(kData, commandCode_, commandTid_, storageInfoDataset());
            respond(kResponseOk, commandTid_);
            break;
        case kGetObjectHandles: {
            const uint32_t parent = commandParams_.size() > 2
                ? commandParams_[2] : kRoot;
            std::vector<uint32_t> handles;
            for (const auto& entry : objects_)
                if (entry.second.parent == parent)
                    handles.push_back(entry.first);
            std::sort(handles.begin(), handles.end());

            std::vector<uint8_t> payload;
            put32(payload, static_cast<uint32_t>(handles.size()));
            for (uint32_t handle : handles)
                put32(payload, handle);
            queueContainer(kData, commandCode_, commandTid_, payload);
            respond(kResponseOk, commandTid_);
            break;
        }
        case kGetObjectInfo: {
            const uint32_t handle = commandParams_.empty() ? 0 : commandParams_[0];
            auto it = objects_.find(handle);
            if (it == objects_.end()) {
                respond(0x2009, commandTid_);
                break;
            }
            queueContainer(kData, commandCode_, commandTid_,
                           objectInfoDataset(it->second));
            respond(kResponseOk, commandTid_);
            break;
        }
        case kGetObject: {
            const uint32_t handle = commandParams_.empty() ? 0 : commandParams_[0];
            auto it = objects_.find(handle);
            if (it == objects_.end()) {
                respond(0x2009, commandTid_);
                break;
            }
            queueContainer(kData, commandCode_, commandTid_, it->second.content);
            respond(kResponseOk, commandTid_);
            break;
        }
        case kDeleteObject: {
            const uint32_t handle = commandParams_.empty() ? 0 : commandParams_[0];
            if (objects_.find(handle) == objects_.end()) {
                respond(0x2009, commandTid_);
                break;
            }
            eraseRecursively(handle);
            respond(kResponseOk, commandTid_);
            break;
        }
        case kSendObjectInfo:
            pendingParent_ = commandParams_.size() > 1 ? commandParams_[1] : kRoot;
            pendingHandle_ = 0;
            break;
        case kSendObject:
            if (pendingHandle_ == 0)
                throw hm::Error("SendObject command without object info");
            break;
        default:
            respond(0x2005, commandTid_);
            break;
        }
    }

    void receiveObjectInfo(const std::vector<uint8_t>& payload) {
        DatasetReader reader(payload);
        const uint32_t storage = reader.u32();
        const uint16_t format = reader.u16();
        (void)reader.u16(); // protection status
        (void)reader.u32(); // object size
        (void)reader.u16(); // thumbnail format
        (void)reader.u32(); // thumbnail size
        (void)reader.u32(); // thumbnail width
        (void)reader.u32(); // thumbnail height
        (void)reader.u32(); // image width
        (void)reader.u32(); // image height
        (void)reader.u32(); // image depth
        const uint32_t datasetParent = reader.u32();
        (void)reader.u16(); // association type
        (void)reader.u32(); // association description
        (void)reader.u32(); // sequence number
        const std::string name = reader.string();
        (void)reader.string();
        (void)reader.string();
        (void)reader.string();

        if (storage != kStorageId)
            throw hm::Error("Unexpected storage id in SendObjectInfo");

        const uint32_t parent = pendingParent_ == kRoot ? datasetParent : pendingParent_;
        pendingHandle_ = nextHandle_++;
        objects_.emplace(pendingHandle_,
                         FakeObject{pendingHandle_, parent, format, name, {}});
        respond(kResponseOk, commandTid_,
                {kStorageId, parent, pendingHandle_});

        // SendObjectInfo completes with its response; a folder needs no data phase.
        if (format == kAssociation)
            pendingHandle_ = 0;
    }

    void eraseRecursively(uint32_t handle) {
        std::vector<uint32_t> children;
        for (const auto& entry : objects_)
            if (entry.second.parent == handle)
                children.push_back(entry.first);
        for (uint32_t child : children)
            eraseRecursively(child);
        objects_.erase(handle);
    }

    std::vector<uint8_t> incoming_;
    std::deque<uint8_t> outgoing_;
    std::unordered_map<uint32_t, FakeObject> objects_;
    uint32_t nextHandle_ = 1;
    uint32_t pendingParent_ = kRoot;
    uint32_t pendingHandle_ = 0;
    uint16_t commandCode_ = 0;
    uint32_t commandTid_ = 0;
    std::vector<uint32_t> commandParams_;
};

class FakeTransport final : public hm::Transport {
public:
    explicit FakeTransport(std::shared_ptr<FakeDevice> device)
        : device_(std::move(device)) {}

    void write(const uint8_t* data, size_t len) override {
        device_->acceptWrite(data, len);
    }

    size_t read(uint8_t* data, size_t len) override {
        return device_->read(data, len);
    }

    std::string describe() const override {
        return "in-memory fake MTP device";
    }

private:
    std::shared_ptr<FakeDevice> device_;
};

class TempDirectory {
public:
    TempDirectory() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::temp_directory_path() /
                ("harmony-mtp-mock-test-" + std::to_string(stamp));
        std::filesystem::create_directories(path_);
    }

    ~TempDirectory() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

void writeFile(const std::filesystem::path& path, const std::string& bytes) {
    std::ofstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("Could not create temporary file: " + path.string());
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!file)
        throw std::runtime_error("Could not write temporary file: " + path.string());
}

std::string readFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("Could not read temporary file: " + path.string());
    return std::string(std::istreambuf_iterator<char>(file),
                       std::istreambuf_iterator<char>());
}

bool containsName(const std::vector<hm::ObjectInfo>& objects,
                  const std::string& name) {
    return std::any_of(objects.begin(), objects.end(),
                       [&](const hm::ObjectInfo& object) {
                           return object.filename == name;
                       });
}

int failures = 0;

void check(bool condition, const std::string& name) {
    if (condition) {
        std::cout << "PASS: " << name << '\n';
    } else {
        std::cout << "FAIL: " << name << '\n';
        ++failures;
    }
}

} // namespace

int main() {
    try {
        TempDirectory temp;
        auto device = std::make_shared<FakeDevice>();
        hm::Session session(std::make_unique<FakeTransport>(device));

        const hm::DeviceInfo info = session.deviceInfo();
        check(info.manufacturer == "Harmony Test Manufacturer",
              "deviceInfo manufacturer");
        check(info.model == "In-Memory MTP", "deviceInfo model");

        session.open();

        const auto ids = session.storageIds();
        check(ids.size() == 1 && ids.front() == kStorageId,
              "storage list");

        const hm::StorageInfo storage = session.storageInfo(kStorageId);
        check(storage.id == kStorageId && !storage.description.empty(),
              "storage info");

        const auto root = session.list(kStorageId);
        check(containsName(root, "Download") && containsName(root, "DCIM"),
              "ls root");

        const hm::ObjectInfo download =
            session.resolvePath(kStorageId, "/Download");
        const auto downloadObjects = session.list(kStorageId, download.handle);
        check(containsName(downloadObjects, "hello.txt") &&
              containsName(downloadObjects, "中文文件.txt"),
              "ls Download");

        const hm::ObjectInfo chinese =
            session.resolvePath(kStorageId, "/Download/中文文件.txt");
        check(chinese.filename == "中文文件.txt", "resolvePath Chinese file");

        const std::filesystem::path downloadedPath = temp.path() / "download.bin";
        bool getProgressCalled = false;
        session.getObject(chinese.handle, downloadedPath.string(),
                          [&](uint64_t, uint64_t) {
                              getProgressCalled = true;
                              return true;
                          });
        const std::string chineseBytes("\x00\x01\x02\x7F\x80\xFE\xFF", 7);
        check(readFile(downloadedPath) == chineseBytes,
              "getObject content equality");
        check(getProgressCalled, "getObject progress callback invoked");

        const std::string uploadBytes("uploaded bytes\0with binary", 26);
        const std::filesystem::path uploadPath = temp.path() / "upload.bin";
        writeFile(uploadPath, uploadBytes);
        bool sendProgressCalled = false;
        const uint32_t uploadedHandle = session.sendObject(
            kStorageId, download.handle, uploadPath.string(), "uploaded.bin",
            [&](uint64_t, uint64_t) {
                sendProgressCalled = true;
                return true;
            });

        const auto afterUpload = session.list(kStorageId, download.handle);
        check(containsName(afterUpload, "uploaded.bin"), "sendObject then ls");
        const std::filesystem::path uploadedCopy = temp.path() / "uploaded-copy.bin";
        session.getObject(uploadedHandle, uploadedCopy.string());
        check(readFile(uploadedCopy) == uploadBytes,
              "sendObject and getObject content equality");
        check(sendProgressCalled, "sendObject progress callback invoked");

        const uint32_t folder = session.makeFolder(kStorageId, kRoot, "Created");
        const std::filesystem::path nestedPath = temp.path() / "nested.bin";
        const std::string nestedBytes("inside folder");
        writeFile(nestedPath, nestedBytes);
        const uint32_t nestedHandle = session.sendObject(
            kStorageId, folder, nestedPath.string(), "nested.txt");
        const auto folderObjects = session.list(kStorageId, folder);
        check(containsName(folderObjects, "nested.txt"),
              "makeFolder then upload into it");
        const std::filesystem::path nestedCopy = temp.path() / "nested-copy.bin";
        session.getObject(nestedHandle, nestedCopy.string());
        check(readFile(nestedCopy) == nestedBytes,
              "nested upload content equality");

        session.deleteObject(uploadedHandle);
        bool resolveFailed = false;
        try {
            (void)session.resolvePath(kStorageId, "/Download/uploaded.bin");
        } catch (const std::exception&) {
            resolveFailed = true;
        }
        check(resolveFailed, "deleteObject then resolvePath fails");

        session.close();
    } catch (const std::exception& e) {
        std::cout << "FAIL: unexpected exception: " << e.what() << '\n';
        ++failures;
    }

    if (failures == 0)
        std::cout << "All mock MTP tests passed.\n";
    return failures == 0 ? 0 : 1;
}
