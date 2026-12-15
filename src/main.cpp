#include "mtp.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int kUsageError = 2;
constexpr int kRuntimeError = 1;

void printUsage(std::ostream& out) {
    out << "Usage:\n"
        << "  hmmtp detect\n"
        << "  hmmtp usb-dump\n"
        << "  hmmtp info\n"
        << "  hmmtp storages\n"
        << "  hmmtp ls [path]\n"
        << "  hmmtp get <remote-path> <local-path>\n"
        << "  hmmtp put <local-path> <remote-dir-path>\n"
        << "  hmmtp mkdir <remote-path>\n"
        << "  hmmtp rm <remote-path>\n";
}

std::string formatSize(uint64_t bytes) {
    static const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double value = static_cast<double>(bytes);
    std::size_t unit = 0;

    while (value >= 1024.0 && unit + 1 < sizeof(units) / sizeof(units[0])) {
        value /= 1024.0;
        ++unit;
    }

    std::ostringstream out;
    if (unit == 0) {
        out << bytes << ' ' << units[unit];
    } else {
        out << std::fixed << std::setprecision(value < 10.0 ? 1 : 0)
            << value << ' ' << units[unit];
    }
    return out.str();
}

std::string progressLabel(const std::string& action) {
    return action.empty() ? "Progress" : action;
}

hm::ProgressFn makeProgress(const std::string& action) {
    using Clock = std::chrono::steady_clock;
    auto lastUpdate = Clock::time_point::min();
    uint64_t lastPercent = UINT64_MAX;

    return [action, lastUpdate, lastPercent](uint64_t done, uint64_t total) mutable {
        const auto now = Clock::now();
        const uint64_t percent =
            total == 0 ? 100 : std::min<uint64_t>(100, (done >= total ? 100 : done * 100 / total));
        const bool finished = total == 0 || done >= total;

        if (!finished && percent == lastPercent &&
            now - lastUpdate < std::chrono::milliseconds(150)) {
            return true;
        }
        if (!finished && lastUpdate != Clock::time_point::min() &&
            now - lastUpdate < std::chrono::milliseconds(150)) {
            return true;
        }

        std::cerr << '\r' << progressLabel(action) << ": " << percent << '%';
        if (total != 0) {
            std::cerr << " (" << formatSize(done) << " / " << formatSize(total) << ')';
        }
        if (finished) {
            std::cerr << '\n';
        }
        std::cerr.flush();

        lastUpdate = now;
        lastPercent = percent;
        return true;
    };
}

std::string basenameOf(const std::string& path) {
    return fs::path(path).filename().string();
}

std::string parentPathOf(const std::string& path) {
    std::string parent = fs::path(path).parent_path().generic_string();
    return parent.empty() ? "/" : parent;
}

struct OpenSession {
    std::unique_ptr<hm::Session> session;

    OpenSession() : session(std::make_unique<hm::Session>(hm::openUsbTransport())) {
        session->open();
    }

    ~OpenSession() {
        if (session) {
            try {
                session->close();
            } catch (...) {
            }
        }
    }
};

uint32_t defaultStorageId(hm::Session& session) {
    const auto ids = session.storageIds();
    if (ids.empty()) {
        throw hm::Error("No storage is available on the device");
    }
    return ids.front();
}

hm::ObjectInfo resolve(hm::Session& session, uint32_t storageId, const std::string& path) {
    return session.resolvePath(storageId, path);
}

uint32_t resolveDirectory(hm::Session& session, uint32_t storageId,
                          const std::string& path) {
    if (path.empty() || path == "/") {
        return 0xFFFFFFFFu;
    }

    const hm::ObjectInfo object = resolve(session, storageId, path);
    if (!object.isFolder()) {
        throw hm::Error("Remote path is not a directory: " + path);
    }
    return object.handle;
}

void printDeviceInfo(const hm::DeviceInfo& info) {
    std::cout << "Manufacturer: " << info.manufacturer << '\n'
              << "Model: " << info.model << '\n'
              << "Device version: " << info.deviceVersion << '\n'
              << "Serial number: " << info.serialNumber << '\n'
              << "Standard version: " << info.standardVersion << '\n'
              << "Vendor extension: " << info.vendorExtensionDesc
              << " (ID " << info.vendorExtensionId << ")\n"
              << "Functional mode: " << info.functionalMode << '\n';
}

int run(int argc, char** argv) {
    if (argc < 2) {
        printUsage(std::cerr);
        return kUsageError;
    }

    const std::string command = argv[1];

    if (command == "usb-dump") {
        std::cout << hm::dumpUsbDevices();
        return 0;
    }

    if (command == "detect") {
        if (argc != 2) {
            printUsage(std::cerr);
            return kUsageError;
        }

        const auto devices = hm::listMtpDevices();
        if (devices.empty()) {
            std::cout << "No MTP device found.\n";
            return 0;
        }

        for (std::size_t i = 0; i < devices.size(); ++i) {
            const auto& device = devices[i];
            std::cout << device.manufacturer << ' ' << device.product
                      << " (VID:PID " << std::hex << std::setfill('0')
                      << std::setw(4) << device.vid << ':'
                      << std::setw(4) << device.pid << std::dec
                      << ", bus " << device.bus << ", address " << device.address
                      << ')';
            if (!device.serial.empty()) {
                std::cout << " serial " << device.serial;
            }
            std::cout << '\n';
        }
        return 0;
    }

    if (command == "info" || command == "storages") {
        if (argc != 2) {
            printUsage(std::cerr);
            return kUsageError;
        }

        OpenSession opened;
        if (command == "info") {
            printDeviceInfo(opened.session->deviceInfo());
        } else {
            const auto ids = opened.session->storageIds();
            if (ids.empty()) {
                std::cout << "No storage available.\n";
                return 0;
            }

            for (const uint32_t id : ids) {
                const hm::StorageInfo storage = opened.session->storageInfo(id);
                std::cout << "ID: " << storage.id << '\n'
                          << "Description: " << storage.description << '\n'
                          << "Volume: " << storage.volumeLabel << '\n'
                          << "Capacity: " << formatSize(storage.maxCapacity) << '\n'
                          << "Free: " << formatSize(storage.freeSpaceBytes) << "\n\n";
            }
        }
        return 0;
    }

    if (command == "ls") {
        if (argc > 3) {
            printUsage(std::cerr);
            return kUsageError;
        }

        const std::string path = argc == 3 ? argv[2] : "/";
        OpenSession opened;
        const uint32_t storageId = defaultStorageId(*opened.session);
        const uint32_t parent = resolveDirectory(*opened.session, storageId, path);
        const auto entries = opened.session->list(storageId, parent);

        for (const auto& entry : entries) {
            std::cout << (entry.isFolder() ? "<DIR> " : formatSize(entry.compressedSize))
                      << '\t' << entry.filename << '\n';
        }
        return 0;
    }

    if (command == "get") {
        if (argc != 4) {
            printUsage(std::cerr);
            return kUsageError;
        }

        const std::string remotePath = argv[2];
        fs::path localPath(argv[3]);
        OpenSession opened;
        const uint32_t storageId = defaultStorageId(*opened.session);
        const hm::ObjectInfo object = resolve(*opened.session, storageId, remotePath);

        if (object.isFolder()) {
            throw hm::Error("Cannot download a directory: " + remotePath);
        }

        std::error_code ec;
        if (fs::exists(localPath, ec) && fs::is_directory(localPath, ec)) {
            localPath /= object.filename;
        } else if (ec) {
            throw hm::Error("Cannot inspect local path: " + localPath.string());
        }

        opened.session->getObject(object.handle, localPath.string(), makeProgress("Download"));
        return 0;
    }

    if (command == "put") {
        if (argc != 4) {
            printUsage(std::cerr);
            return kUsageError;
        }

        const fs::path localPath(argv[2]);
        const std::string remoteDirPath = argv[3];
        const std::string remoteName = basenameOf(localPath.string());
        if (remoteName.empty() || remoteName == "." || remoteName == "..") {
            throw hm::Error("Local path must name a file");
        }

        OpenSession opened;
        const uint32_t storageId = defaultStorageId(*opened.session);
        const uint32_t parent =
            resolveDirectory(*opened.session, storageId, remoteDirPath);
        opened.session->sendObject(storageId, parent, localPath.string(), remoteName,
                                   makeProgress("Upload"));
        return 0;
    }

    if (command == "mkdir") {
        if (argc != 3) {
            printUsage(std::cerr);
            return kUsageError;
        }

        const std::string remotePath = argv[2];
        const std::string name = basenameOf(remotePath);
        if (name.empty() || name == "." || name == "..") {
            throw hm::Error("Remote path must name a directory");
        }

        OpenSession opened;
        const uint32_t storageId = defaultStorageId(*opened.session);
        const uint32_t parent =
            resolveDirectory(*opened.session, storageId, parentPathOf(remotePath));
        opened.session->makeFolder(storageId, parent, name);
        return 0;
    }

    if (command == "rm") {
        if (argc != 3) {
            printUsage(std::cerr);
            return kUsageError;
        }

        OpenSession opened;
        const uint32_t storageId = defaultStorageId(*opened.session);
        const hm::ObjectInfo object = resolve(*opened.session, storageId, argv[2]);
        opened.session->deleteObject(object.handle);
        return 0;
    }

    printUsage(std::cerr);
    return kUsageError;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const hm::Error& error) {
        std::cerr << "hmmtp: " << error.what() << '\n';
        return kRuntimeError;
    } catch (const std::exception& error) {
        std::cerr << "hmmtp: " << error.what() << '\n';
        return kRuntimeError;
    }
}
