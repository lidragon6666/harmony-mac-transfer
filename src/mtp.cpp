#include "mtp.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace hm {
namespace {

constexpr uint16_t kContainerCommand = 1;
constexpr uint16_t kContainerData = 2;
constexpr uint16_t kContainerResponse = 3;
constexpr uint32_t kUnknownLength = 0xffffffffu;
constexpr uint32_t kRootParent = 0xffffffffu;
constexpr uint16_t kFormatAssociation = 0x3001;
constexpr uint16_t kFormatUndefined = 0x3000;

std::string responseCodeName(uint16_t code) {
    switch (code) {
    case 0x2001: return "OK";
    case 0x2002: return "GeneralError";
    case 0x2003: return "SessionNotOpen";
    case 0x2004: return "InvalidTransactionID";
    case 0x2005: return "OperationNotSupported";
    case 0x2006: return "ParameterNotSupported";
    case 0x2007: return "IncompleteTransfer";
    case 0x2008: return "InvalidStorageID";
    case 0x2009: return "InvalidObjectHandle";
    case 0x200a: return "DevicePropNotSupported";
    case 0x200b: return "InvalidObjectFormatCode";
    case 0x200c: return "StoreFull";
    case 0x200d: return "ObjectWriteProtected";
    case 0x200e: return "StoreReadOnly";
    case 0x200f: return "AccessDenied";
    case 0x2010: return "NoThumbnailPresent";
    case 0x2011: return "SelfTestFailed";
    case 0x2012: return "PartialDeletion";
    case 0x2013: return "StoreNotAvailable";
    case 0x2014: return "SpecificationByFormatUnsupported";
    case 0x2015: return "NoValidObjectInfo";
    case 0x2016: return "InvalidCodeFormat";
    case 0x2017: return "UnknownVendorCode";
    case 0x2018: return "CaptureAlreadyTerminated";
    case 0x2019: return "DeviceBusy";
    case 0x201a: return "InvalidParentObject";
    case 0x201b: return "InvalidDevicePropFormat";
    case 0x201c: return "InvalidDevicePropValue";
    case 0x201d: return "InvalidParameter";
    case 0x201e: return "SessionAlreadyOpened";
    case 0x201f: return "TransactionCanceled";
    case 0x2020: return "SpecificationOfDestinationUnsupported";
    default: return "UnknownResponse";
    }
}

std::string hexCode(uint16_t code) {
    std::ostringstream out;
    out << "0x" << std::hex << std::setw(4) << std::setfill('0') << code;
    return out.str();
}

void readExact(Transport& transport, uint8_t* dst, size_t length) {
    size_t done = 0;
    while (done < length) {
        const size_t n = transport.read(dst + done, length - done);
        if (n == 0) {
            throw Error("Transport returned EOF while reading an MTP container");
        }
        done += n;
    }
}

uint16_t get16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) |
           (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t get32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t get64(const uint8_t* p) {
    return static_cast<uint64_t>(get32(p)) |
           (static_cast<uint64_t>(get32(p + 4)) << 32);
}

void put16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8));
}

void put32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value >> 16));
    out.push_back(static_cast<uint8_t>(value >> 24));
}


void appendMtpString(std::vector<uint8_t>& out, const std::string& value) {
    std::vector<uint16_t> units;
    size_t i = 0;
    while (i < value.size()) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        uint32_t cp = 0;
        size_t count = 1;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xe0) == 0xc0 && i + 1 < value.size()) {
            cp = ((c & 0x1f) << 6) |
                 (static_cast<unsigned char>(value[i + 1]) & 0x3f);
            count = 2;
        } else if ((c & 0xf0) == 0xe0 && i + 2 < value.size()) {
            cp = ((c & 0x0f) << 12) |
                 ((static_cast<unsigned char>(value[i + 1]) & 0x3f) << 6) |
                 (static_cast<unsigned char>(value[i + 2]) & 0x3f);
            count = 3;
        } else if ((c & 0xf8) == 0xf0 && i + 3 < value.size()) {
            cp = ((c & 0x07) << 18) |
                 ((static_cast<unsigned char>(value[i + 1]) & 0x3f) << 12) |
                 ((static_cast<unsigned char>(value[i + 2]) & 0x3f) << 6) |
                 (static_cast<unsigned char>(value[i + 3]) & 0x3f);
            count = 4;
        } else {
            cp = 0xfffd;
        }
        i += count;
        if (cp <= 0xffff) {
            units.push_back(static_cast<uint16_t>(cp));
        } else if (cp <= 0x10ffff) {
            cp -= 0x10000;
            units.push_back(static_cast<uint16_t>(0xd800 | (cp >> 10)));
            units.push_back(static_cast<uint16_t>(0xdc00 | (cp & 0x3ff)));
        } else {
            units.push_back(0xfffd);
        }
    }

    const size_t count = units.size() + 1;
    out.push_back(static_cast<uint8_t>(std::min<size_t>(count, 255)));
    for (size_t n = 0; n + 1 < count && n < 254; ++n) {
        put16(out, units[n]);
    }
    put16(out, 0);
}

std::string readMtpString(const std::vector<uint8_t>& data, size_t& pos) {
    if (pos >= data.size()) {
        throw Error("Malformed MTP string");
    }
    const uint8_t count = data[pos++];
    if (count == 0) {
        return {};
    }
    if (data.size() - pos < static_cast<size_t>(count) * 2) {
        throw Error("Truncated MTP string");
    }

    std::vector<uint16_t> units;
    units.reserve(count > 0 ? count - 1 : 0);
    for (size_t i = 0; i + 1 < count; ++i) {
        units.push_back(get16(data.data() + pos));
        pos += 2;
    }
    pos += 2;

    std::string result;
    for (size_t i = 0; i < units.size(); ++i) {
        uint32_t cp = units[i];
        if (cp >= 0xd800 && cp <= 0xdbff &&
            i + 1 < units.size() &&
            units[i + 1] >= 0xdc00 && units[i + 1] <= 0xdfff) {
            cp = 0x10000 +
                 ((static_cast<uint32_t>(cp) - 0xd800) << 10) +
                 (static_cast<uint32_t>(units[++i]) - 0xdc00);
        }
        if (cp <= 0x7f) {
            result.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7ff) {
            result.push_back(static_cast<char>(0xc0 | (cp >> 6)));
            result.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        } else if (cp <= 0xffff) {
            result.push_back(static_cast<char>(0xe0 | (cp >> 12)));
            result.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        } else {
            result.push_back(static_cast<char>(0xf0 | (cp >> 18)));
            result.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        }
    }
    return result;
}

class Reader {
public:
    explicit Reader(const std::vector<uint8_t>& bytes) : bytes_(bytes) {}

    uint16_t u16() {
        require(2);
        const uint16_t value = get16(bytes_.data() + pos_);
        pos_ += 2;
        return value;
    }

    uint32_t u32() {
        require(4);
        const uint32_t value = get32(bytes_.data() + pos_);
        pos_ += 4;
        return value;
    }

    uint64_t u64() {
        require(8);
        const uint64_t value = get64(bytes_.data() + pos_);
        pos_ += 8;
        return value;
    }

    std::string str() {
        return readMtpString(bytes_, pos_);
    }

private:
    void require(size_t n) const {
        if (n > bytes_.size() - pos_) {
            throw Error("Malformed MTP dataset");
        }
    }

    const std::vector<uint8_t>& bytes_;
    size_t pos_ = 0;
};

void appendContainerHeader(std::vector<uint8_t>& out,
                           uint32_t length,
                           uint16_t type,
                           uint16_t code,
                           uint32_t transaction) {
    put32(out, length);
    put16(out, type);
    put16(out, code);
    put32(out, transaction);
}

std::vector<uint8_t> makeCommand(uint16_t op,
                                  uint32_t transaction,
                                  const std::vector<uint32_t>& params) {
    std::vector<uint8_t> out;
    out.reserve(12 + params.size() * 4);
    appendContainerHeader(
        out,
        static_cast<uint32_t>(12 + params.size() * 4),
        kContainerCommand,
        op,
        transaction);
    for (uint32_t param : params) {
        put32(out, param);
    }
    return out;
}

void throwResponseError(uint16_t code, const char* operation) {
    if (code != 0x2001) {
        std::ostringstream out;
        out << operation << " failed: " << responseCodeName(code)
            << " (" << hexCode(code) << ")";
        throw Error(out.str());
    }
}


uint64_t actualFileSize(const std::string& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        std::ostringstream out;
        out << "Cannot open local file '" << path << "': " << std::strerror(errno);
        throw Error(out.str());
    }
    const std::streamoff end = input.tellg();
    if (end < 0) {
        throw Error("Cannot determine local file size");
    }
    return static_cast<uint64_t>(end);
}

std::vector<uint8_t> makeObjectInfoDataset(uint32_t storageId,
                                           uint32_t parent,
                                           uint16_t format,
                                           uint64_t size,
                                           const std::string& name) {
    std::vector<uint8_t> data;
    put32(data, storageId);
    put16(data, format);
    put16(data, 0);
    put32(data, size > std::numeric_limits<uint32_t>::max()
                    ? std::numeric_limits<uint32_t>::max()
                    : static_cast<uint32_t>(size));
    put16(data, 0);  // thumbnail format
    put32(data, 0);  // thumbnail compressed size
    put32(data, 0);  // thumbnail width
    put32(data, 0);  // thumbnail height
    put32(data, 0);  // image width
    put32(data, 0);  // image height
    put32(data, 0);  // image bit depth
    put32(data, parent);
    put16(data, format == kFormatAssociation ? 1 : 0);
    put32(data, 0);
    put32(data, 0);
    appendMtpString(data, name);
    appendMtpString(data, {});
    appendMtpString(data, {});
    appendMtpString(data, {});
    return data;
}

} // namespace

bool DeviceInfo::supports(uint16_t op) const {
    return std::find(operationsSupported.begin(),
                     operationsSupported.end(),
                     op) != operationsSupported.end();
}

Session::~Session() {
    if (open_) {
        try {
            close();
        } catch (...) {
        }
    }
}

void Session::sendCommand(uint16_t op, const std::vector<uint32_t>& params) {
    if (tid_ == std::numeric_limits<uint32_t>::max()) {
        tid_ = 1;
    } else {
        ++tid_;
        if (tid_ == 0) {
            tid_ = 1;
        }
    }
    const std::vector<uint8_t> command = makeCommand(op, tid_, params);
    if (std::getenv("HMTP_DEBUG")) {
        std::fprintf(stderr, "[debug] -> op 0x%04x tid %u (%zu bytes)\n",
                     op, tid_, command.size());
    }
    t_->write(command.data(), command.size());
    if (std::getenv("HMTP_DEBUG")) {
        std::fprintf(stderr, "[debug] command written, waiting for response\n");
    }
}

Session::Response Session::readResponse(
    std::vector<uint8_t>* dataOut,
    const std::function<void(const uint8_t*, size_t)>* sink,
    uint64_t* dataTotal) {
    auto readHeader = [this](uint32_t& length,
                             uint16_t& type,
                             uint16_t& code,
                             uint32_t& transaction) {
        uint8_t header[12];
        readExact(*t_, header, sizeof(header));
        length = get32(header);
        type = get16(header + 4);
        code = get16(header + 6);
        transaction = get32(header + 8);
    };

    uint32_t length = 0;
    uint16_t type = 0;
    uint16_t code = 0;
    uint32_t transaction = 0;
    readHeader(length, type, code, transaction);
    if (std::getenv("HMTP_DEBUG")) {
        std::fprintf(stderr,
                     "[debug] <- container len %u type %u code 0x%04x tid %u\n",
                     length, type, code, transaction);
    }

    if (transaction != tid_) {
        std::ostringstream out;
        out << "MTP transaction mismatch: expected " << tid_
            << ", received " << transaction;
        throw Error(out.str());
    }

    auto consumePayload = [&](uint64_t payloadLength) {
        if (dataOut != nullptr) {
            if (payloadLength <= std::numeric_limits<size_t>::max()) {
                dataOut->reserve(dataOut->size() +
                                 static_cast<size_t>(payloadLength));
            }
        }

        std::vector<uint8_t> buffer(64 * 1024);
        uint64_t remaining = payloadLength;
        while (remaining != 0) {
            const size_t want = static_cast<size_t>(
                std::min<uint64_t>(remaining, buffer.size()));
            readExact(*t_, buffer.data(), want);
            if (dataOut != nullptr) {
                dataOut->insert(dataOut->end(), buffer.begin(), buffer.begin() + want);
            }
            if (sink != nullptr) {
                (*sink)(buffer.data(), want);
            }
            remaining -= want;
        }
    };

    if (type == kContainerData) {
        uint64_t payloadLength = 0;
        if (length == kUnknownLength) {
            // An unknown-length data container is not self-delimiting. The caller
            // must supply an expected byte count in dataTotal, normally obtained
            // from ObjectInfo. Without that count, response bytes cannot be
            // distinguished safely from file payload bytes.
            if (dataTotal == nullptr || *dataTotal == 0) {
                throw Error(
                    "MTP data container has unknown length and no expected payload size");
            }
            payloadLength = *dataTotal;
        } else {
            if (length < 12) {
                throw Error("Invalid MTP data container length");
            }
            payloadLength = length - 12;
        }

        if (dataTotal != nullptr) {
            *dataTotal = payloadLength;
        }
        consumePayload(payloadLength);

        readHeader(length, type, code, transaction);
        if (transaction != tid_) {
            throw Error("MTP response transaction mismatch");
        }
    }

    if (type != kContainerResponse) {
        throw Error("Expected an MTP response container");
    }
    if (length < 12 || length == kUnknownLength) {
        throw Error("Invalid MTP response container length");
    }

    const size_t payloadLength = length - 12;
    if ((payloadLength % 4) != 0) {
        throw Error("Malformed MTP response parameters");
    }

    std::vector<uint8_t> payload(payloadLength);
    if (!payload.empty()) {
        readExact(*t_, payload.data(), payload.size());
    }

    Response response;
    response.code = code;
    for (size_t i = 0; i < payload.size(); i += 4) {
        response.params.push_back(get32(payload.data() + i));
    }
    return response;
}

Session::Response Session::transact(uint16_t op,
                                    const std::vector<uint32_t>& params,
                                    std::vector<uint8_t>* dataOut) {
    sendCommand(op, params);
    uint64_t total = 0;
    const Response response = readResponse(dataOut, nullptr, &total);
    throwResponseError(response.code, "MTP operation");
    return response;
}

DeviceInfo Session::deviceInfo() {
    if (haveInfo_) {
        return info_;
    }

    std::vector<uint8_t> data;
    transact(0x1001, {}, &data);
    Reader reader(data);

    DeviceInfo result;
    result.standardVersion = reader.u16();
    result.vendorExtensionId = reader.u32();
    result.vendorExtensionVersion = reader.u16();
    result.vendorExtensionDesc = reader.str();
    result.functionalMode = reader.u16();

    const auto readArray = [&reader]() {
        std::vector<uint16_t> values;
        const uint32_t count = reader.u32();
        values.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            values.push_back(reader.u16());
        }
        return values;
    };

    result.operationsSupported = readArray();
    result.eventsSupported = readArray();
    result.devicePropertiesSupported = readArray();
    result.captureFormats = readArray();
    result.imageFormats = readArray();
    result.manufacturer = reader.str();
    result.model = reader.str();
    result.deviceVersion = reader.str();
    result.serialNumber = reader.str();

    info_ = result;
    haveInfo_ = true;
    return info_;
}

void Session::open() {
    if (open_) {
        return;
    }

    sendCommand(0x1002, {1});
    const Response response = readResponse(nullptr, nullptr, nullptr);
    // HarmonyOS keeps the session open across USB re-claims if the previous
    // CloseSession never landed; SessionAlreadyOpened means we can proceed.
    if (response.code == 0x201e) {
        open_ = true;
        return;
    }
    throwResponseError(response.code, "OpenSession");
    open_ = true;
}

void Session::close() {
    if (!open_) {
        return;
    }

    // HarmonyOS does not reliably answer CloseSession; waiting for the
    // response hangs the CLI on exit. Send it best-effort and move on --
    // a leftover session is handled by open() via SessionAlreadyOpened.
    try {
        sendCommand(0x1003, {});
    } catch (...) {
    }
    open_ = false;
}

std::vector<uint32_t> Session::storageIds() {
    std::vector<uint8_t> data;
    transact(0x1004, {}, &data);
    Reader reader(data);

    const uint32_t count = reader.u32();
    std::vector<uint32_t> ids;
    ids.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        ids.push_back(reader.u32());
    }
    return ids;
}

StorageInfo Session::storageInfo(uint32_t id) {
    std::vector<uint8_t> data;
    transact(0x1005, {id}, &data);
    Reader reader(data);

    StorageInfo result;
    result.id = id;
    result.storageType = reader.u16();
    result.filesystemType = reader.u16();
    result.accessCapability = reader.u16();
    result.maxCapacity = reader.u64();
    result.freeSpaceBytes = reader.u64();
    result.freeSpaceObjects = reader.u32();
    result.description = reader.str();
    result.volumeLabel = reader.str();
    return result;
}

std::vector<uint32_t> Session::objectHandles(uint32_t storageId,
                                              uint32_t parent) {
    std::vector<uint8_t> data;
    transact(0x1007, {storageId, 0, parent}, &data);
    Reader reader(data);

    const uint32_t count = reader.u32();
    std::vector<uint32_t> handles;
    handles.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        handles.push_back(reader.u32());
    }
    return handles;
}

ObjectInfo Session::objectInfo(uint32_t handle) {
    std::vector<uint8_t> data;
    transact(0x1008, {handle}, &data);
    Reader reader(data);

    ObjectInfo result;
    result.handle = handle;
    result.storageId = reader.u32();
    result.format = reader.u16();
    result.protectionStatus = reader.u16();
    result.compressedSize = reader.u32();
    reader.u16();  // thumbnail format
    reader.u32();  // thumbnail compressed size
    reader.u32();  // thumbnail width
    reader.u32();  // thumbnail height
    reader.u32();  // image width
    reader.u32();  // image height
    reader.u32();  // image bit depth
    result.parent = reader.u32();
    reader.u16();
    reader.u32();
    reader.u32();
    result.filename = reader.str();
    result.captureDate = reader.str();
    result.modificationDate = reader.str();
    reader.str();
    return result;
}

std::vector<ObjectInfo> Session::list(uint32_t storageId, uint32_t parent) {
    const std::vector<uint32_t> handles = objectHandles(storageId, parent);
    std::vector<ObjectInfo> result;
    result.reserve(handles.size());
    for (uint32_t handle : handles) {
        result.push_back(objectInfo(handle));
    }
    return result;
}

void Session::getObject(uint32_t handle,
                        const std::string& localPath,
                        ProgressFn progress) {
    const ObjectInfo info = objectInfo(handle);
    const uint64_t expected = info.compressedSize;

    std::ofstream output(localPath, std::ios::binary | std::ios::trunc);
    if (!output) {
        std::ostringstream out;
        out << "Cannot open local output file '" << localPath << "': "
            << std::strerror(errno);
        throw Error(out.str());
    }

    if (progress && !progress(0, expected)) {
        throw Error("Download cancelled");
    }

    sendCommand(0x1009, {handle});

    uint64_t total = expected;
    uint64_t done = 0;
    std::function<void(const uint8_t*, size_t)> sink =
        [&](const uint8_t* bytes, size_t length) {
            output.write(reinterpret_cast<const char*>(bytes),
                         static_cast<std::streamsize>(length));
            if (!output) {
                throw Error("Failed writing downloaded object");
            }
            done += length;
            if (progress && !progress(done, expected)) {
                throw Error("Download cancelled");
            }
        };

    const Response response = readResponse(nullptr, &sink, &total);
    throwResponseError(response.code, "GetObject");
    output.close();
    if (!output) {
        throw Error("Failed closing downloaded object");
    }
}

uint32_t Session::sendObject(uint32_t storageId,
                             uint32_t parent,
                             const std::string& localPath,
                             const std::string& remoteName,
                             ProgressFn progress) {
    const uint64_t size = actualFileSize(localPath);
    const std::vector<uint8_t> infoData =
        makeObjectInfoDataset(storageId, parent, kFormatUndefined, size, remoteName);

    sendCommand(0x100c, {storageId, parent});
    std::vector<uint8_t> dataContainer;
    const uint64_t infoLength = 12 + infoData.size();
    if (infoLength > std::numeric_limits<uint32_t>::max()) {
        throw Error("SendObjectInfo dataset is too large");
    }
    appendContainerHeader(dataContainer,
                          static_cast<uint32_t>(infoLength),
                          kContainerData,
                          0x100c,
                          tid_);
    dataContainer.insert(dataContainer.end(), infoData.begin(), infoData.end());
    t_->write(dataContainer.data(), dataContainer.size());

    const Response infoResponse = readResponse(nullptr, nullptr, nullptr);
    throwResponseError(infoResponse.code, "SendObjectInfo");
    if (infoResponse.params.empty()) {
        throw Error("SendObjectInfo returned no object handle");
    }
    const uint32_t handle = infoResponse.params.back();

    if (progress && !progress(0, size)) {
        throw Error("Upload cancelled");
    }

    sendCommand(0x100d, {});

    const uint64_t containerLength = 12 + size;
    const uint32_t headerLength =
        containerLength > std::numeric_limits<uint32_t>::max()
            ? kUnknownLength
            : static_cast<uint32_t>(containerLength);

    std::vector<uint8_t> header;
    header.reserve(12);
    appendContainerHeader(header, headerLength, kContainerData, 0x100d, tid_);
    t_->write(header.data(), header.size());

    std::ifstream input(localPath, std::ios::binary);
    if (!input) {
        throw Error("Cannot reopen local file for upload");
    }

    std::vector<uint8_t> buffer(64 * 1024);
    uint64_t done = 0;
    while (input) {
        input.read(reinterpret_cast<char*>(buffer.data()),
                   static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = input.gcount();
        if (count <= 0) {
            break;
        }
        t_->write(buffer.data(), static_cast<size_t>(count));
        done += static_cast<uint64_t>(count);
        if (progress && !progress(done, size)) {
            throw Error("Upload cancelled");
        }
    }
    if (!input.eof() && input.fail()) {
        throw Error("Failed reading local upload file");
    }

    const Response response = readResponse(nullptr, nullptr, nullptr);
    throwResponseError(response.code, "SendObject");
    return handle;
}

uint32_t Session::makeFolder(uint32_t storageId,
                             uint32_t parent,
                             const std::string& name) {
    const std::vector<uint8_t> infoData =
        makeObjectInfoDataset(storageId, parent, kFormatAssociation, 0, name);

    sendCommand(0x100c, {storageId, parent});
    const uint64_t length = 12 + infoData.size();
    if (length > std::numeric_limits<uint32_t>::max()) {
        throw Error("SendObjectInfo dataset is too large");
    }

    std::vector<uint8_t> container;
    appendContainerHeader(container,
                          static_cast<uint32_t>(length),
                          kContainerData,
                          0x100c,
                          tid_);
    container.insert(container.end(), infoData.begin(), infoData.end());
    t_->write(container.data(), container.size());

    const Response response = readResponse(nullptr, nullptr, nullptr);
    throwResponseError(response.code, "SendObjectInfo");
    if (response.params.empty()) {
        throw Error("SendObjectInfo returned no folder handle");
    }
    return response.params.back();
}

void Session::deleteObject(uint32_t handle) {
    sendCommand(0x100b, {handle});
    const Response response = readResponse(nullptr, nullptr, nullptr);
    throwResponseError(response.code, "DeleteObject");
}

ObjectInfo Session::resolvePath(uint32_t storageId, const std::string& path) {
    if (path.empty() || path == "/") {
        throw Error("Path refers to the storage root, which has no object handle");
    }

    uint32_t parent = kRootParent;
    size_t pos = 0;
    while (pos < path.size() && path[pos] == '/') {
        ++pos;
    }

    ObjectInfo found;
    bool haveFound = false;
    while (pos < path.size()) {
        const size_t slash = path.find('/', pos);
        const std::string component =
            slash == std::string::npos ? path.substr(pos)
                                       : path.substr(pos, slash - pos);
        if (component.empty()) {
            pos = slash == std::string::npos ? path.size() : slash + 1;
            continue;
        }

        haveFound = false;
        const std::vector<ObjectInfo> entries = list(storageId, parent);
        for (const ObjectInfo& entry : entries) {
            if (entry.filename == component) {
                found = entry;
                haveFound = true;
                break;
            }
        }

        if (!haveFound) {
            std::ostringstream out;
            out << "MTP path component not found: " << component;
            throw Error(out.str());
        }

        pos = slash == std::string::npos ? path.size() : slash + 1;
        if (pos < path.size()) {
            if (!found.isFolder()) {
                throw Error("MTP path component is not a folder: " + found.filename);
            }
            parent = found.handle;
        }
    }

    if (!haveFound) {
        throw Error("Invalid MTP path");
    }
    return found;
}

} // namespace hm
