#include "mtp.h"
#include "include/bridge.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kRootHandle = 0xFFFFFFFFu;

void set_error(char** errorOut, const std::string& message) {
    if (!errorOut) {
        return;
    }

    *errorOut = nullptr;
    const std::size_t size = message.size() + 1;
    auto* result = static_cast<char*>(std::malloc(size));
    if (!result) {
        return;
    }

    std::memcpy(result, message.c_str(), size);
    *errorOut = result;
}

void clear_error(char** errorOut) {
    if (errorOut) {
        *errorOut = nullptr;
    }
}

std::string escaped_json(const std::string& value) {
    std::ostringstream output;

    for (unsigned char character : value) {
        switch (character) {
            case '"':
                output << "\\\"";
                break;
            case '\\':
                output << "\\\\";
                break;
            case '\b':
                output << "\\b";
                break;
            case '\f':
                output << "\\f";
                break;
            case '\n':
                output << "\\n";
                break;
            case '\r':
                output << "\\r";
                break;
            case '\t':
                output << "\\t";
                break;
            default:
                if (character < 0x20) {
                    static constexpr char hex[] = "0123456789abcdef";
                    output << "\\u00"
                           << hex[(character >> 4) & 0x0f]
                           << hex[character & 0x0f];
                } else {
                    output << static_cast<char>(character);
                }
                break;
        }
    }

    return output.str();
}

char* allocate_string(const std::string& value) {
    const std::size_t size = value.size() + 1;
    auto* result = static_cast<char*>(std::malloc(size));
    if (!result) {
        return nullptr;
    }

    std::memcpy(result, value.c_str(), size);
    return result;
}

uint32_t resolve_handle(HmSession* session, const char* path);

std::string parent_path_for(const std::string& path) {
    std::string normalized = path;
    while (normalized.size() > 1 && normalized.back() == '/') {
        normalized.pop_back();
    }

    const auto slash = normalized.find_last_of('/');
    if (slash == std::string::npos || slash == 0) {
        return "/";
    }

    return normalized.substr(0, slash);
}

std::string basename_for(const std::string& path) {
    std::string normalized = path;
    while (normalized.size() > 1 && normalized.back() == '/') {
        normalized.pop_back();
    }

    const auto slash = normalized.find_last_of('/');
    if (slash == std::string::npos) {
        return normalized;
    }

    return normalized.substr(slash + 1);
}

template <typename Fn>
int invoke_with_error(char** errorOut, Fn&& function) {
    clear_error(errorOut);

    try {
        function();
        return 0;
    } catch (const std::exception& error) {
        set_error(errorOut, error.what());
        return -1;
    } catch (...) {
        set_error(errorOut, "Unknown error");
        return -1;
    }
}

}  // namespace

struct HmSession {
    explicit HmSession(std::unique_ptr<hm::Transport> transport)
        : session(std::make_unique<hm::Session>(std::move(transport))) {}

    std::unique_ptr<hm::Session> session;
    uint32_t storageId = 0;
};

namespace {

uint32_t resolve_handle(HmSession* session, const char* path) {
    if (!session || !session->session) {
        throw std::runtime_error("Invalid session");
    }

    if (!path || path[0] == '\0' || std::strcmp(path, "/") == 0) {
        return kRootHandle;
    }

    return session->session
        ->resolvePath(session->storageId, std::string(path))
        .handle;
}

hm::ProgressFn make_progress(
    void (*progress)(void*, unsigned long long, unsigned long long),
    void* context
) {
    if (!progress) {
        return {};
    }

    return [progress, context](uint64_t done, uint64_t total) {
        progress(
            context,
            static_cast<unsigned long long>(done),
            static_cast<unsigned long long>(total)
        );
        return true;
    };
}

}  // namespace

extern "C" int hm_detect(void) {
    try {
        return hm::listMtpDevices().empty() ? 0 : 1;
    } catch (...) {
        return 0;
    }
}

extern "C" HmSession* hm_connect(char** errorOut) {
    clear_error(errorOut);

    try {
        auto transport = hm::openUsbTransport();
        if (!transport) {
            throw std::runtime_error("Unable to open USB transport");
        }

        auto result = std::make_unique<HmSession>(std::move(transport));
        result->session->open();

        const auto storageIds = result->session->storageIds();
        if (storageIds.empty()) {
            throw std::runtime_error("The device has no available storage");
        }

        result->storageId = storageIds.front();
        return result.release();
    } catch (const std::exception& error) {
        set_error(errorOut, error.what());
        return nullptr;
    } catch (...) {
        set_error(errorOut, "Unknown error");
        return nullptr;
    }
}

extern "C" void hm_disconnect(HmSession* session) {
    if (!session) {
        return;
    }

    try {
        if (session->session) {
            session->session->close();
        }
    } catch (...) {
    }

    delete session;
}

extern "C" char* hm_device_info_json(HmSession* session, char** errorOut) {
    clear_error(errorOut);

    try {
        if (!session || !session->session) {
            throw std::runtime_error("Invalid session");
        }

        const auto device = session->session->deviceInfo();
        const auto storage = session->session->storageInfo(session->storageId);

        std::ostringstream json;
        json << "{"
             << "\"manufacturer\":\"" << escaped_json(device.manufacturer) << "\","
             << "\"model\":\"" << escaped_json(device.model) << "\","
             << "\"deviceVersion\":\"" << escaped_json(device.deviceVersion) << "\","
             << "\"storageId\":" << session->storageId << ","
             << "\"storageDescription\":\"" << escaped_json(storage.description) << "\","
             << "\"capacity\":" << storage.maxCapacity << ","
             << "\"free\":" << storage.freeSpaceBytes
             << "}";

        char* result = allocate_string(json.str());
        if (!result) {
            throw std::bad_alloc();
        }
        return result;
    } catch (const std::exception& error) {
        set_error(errorOut, error.what());
        return nullptr;
    } catch (...) {
        set_error(errorOut, "Unknown error");
        return nullptr;
    }
}

extern "C" char* hm_list_json(
    HmSession* session,
    const char* path,
    char** errorOut
) {
    clear_error(errorOut);

    try {
        if (!session || !session->session) {
            throw std::runtime_error("Invalid session");
        }

        const uint32_t parent = resolve_handle(session, path);
        auto objects = session->session->list(session->storageId, parent);

        std::sort(
            objects.begin(),
            objects.end(),
            [](const hm::ObjectInfo& left, const hm::ObjectInfo& right) {
                if (left.isFolder() != right.isFolder()) {
                    return left.isFolder() > right.isFolder();
                }
                return left.filename < right.filename;
            }
        );

        std::ostringstream json;
        json << "[";

        for (std::size_t index = 0; index < objects.size(); ++index) {
            if (index != 0) {
                json << ",";
            }

            const auto& object = objects[index];
            json << "{"
                 << "\"name\":\"" << escaped_json(object.filename) << "\","
                 << "\"isFolder\":" << (object.isFolder() ? "true" : "false") << ","
                 << "\"size\":" << object.compressedSize << ","
                 << "\"handle\":" << object.handle
                 << "}";
        }

        json << "]";

        char* result = allocate_string(json.str());
        if (!result) {
            throw std::bad_alloc();
        }
        return result;
    } catch (const std::exception& error) {
        set_error(errorOut, error.what());
        return nullptr;
    } catch (...) {
        set_error(errorOut, "Unknown error");
        return nullptr;
    }
}

extern "C" int hm_download(
    HmSession* session,
    const char* remotePath,
    const char* localPath,
    void (*progress)(void*, unsigned long long, unsigned long long),
    void* context,
    char** errorOut
) {
    return invoke_with_error(errorOut, [&] {
        if (!session || !session->session) {
            throw std::runtime_error("Invalid session");
        }
        if (!remotePath || !localPath) {
            throw std::runtime_error("Remote and local paths are required");
        }

        const auto object = session->session->resolvePath(
            session->storageId,
            std::string(remotePath)
        );

        session->session->getObject(
            object.handle,
            std::string(localPath),
            make_progress(progress, context)
        );
    });
}

extern "C" int hm_upload(
    HmSession* session,
    const char* localPath,
    const char* remoteDirPath,
    void (*progress)(void*, unsigned long long, unsigned long long),
    void* context,
    char** errorOut
) {
    return invoke_with_error(errorOut, [&] {
        if (!session || !session->session) {
            throw std::runtime_error("Invalid session");
        }
        if (!localPath) {
            throw std::runtime_error("Local path is required");
        }

        const std::string directory = remoteDirPath && remoteDirPath[0]
            ? std::string(remoteDirPath)
            : "/";

        const uint32_t parent = resolve_handle(session, directory.c_str());
        const std::string filename =
            std::filesystem::path(localPath).filename().string();

        if (filename.empty()) {
            throw std::runtime_error("Unable to determine local file name");
        }

        session->session->sendObject(
            session->storageId,
            parent,
            std::string(localPath),
            filename,
            make_progress(progress, context)
        );
    });
}

extern "C" int hm_mkdir(
    HmSession* session,
    const char* remotePath,
    char** errorOut
) {
    return invoke_with_error(errorOut, [&] {
        if (!session || !session->session) {
            throw std::runtime_error("Invalid session");
        }
        if (!remotePath || remotePath[0] == '\0' ||
            std::strcmp(remotePath, "/") == 0) {
            throw std::runtime_error("A folder path is required");
        }

        const std::string path(remotePath);
        const std::string name = basename_for(path);
        if (name.empty()) {
            throw std::runtime_error("Folder name is required");
        }

        const std::string parentPath = parent_path_for(path);
        const uint32_t parent = resolve_handle(session, parentPath.c_str());

        session->session->makeFolder(session->storageId, parent, name);
    });
}

extern "C" int hm_delete(
    HmSession* session,
    const char* remotePath,
    char** errorOut
) {
    return invoke_with_error(errorOut, [&] {
        if (!session || !session->session) {
            throw std::runtime_error("Invalid session");
        }
        if (!remotePath || remotePath[0] == '\0' ||
            std::strcmp(remotePath, "/") == 0) {
            throw std::runtime_error("A file or folder path is required");
        }

        const uint32_t handle = resolve_handle(session, remotePath);
        session->session->deleteObject(handle);
    });
}

extern "C" void hm_free_string(char* value) {
    std::free(value);
}
