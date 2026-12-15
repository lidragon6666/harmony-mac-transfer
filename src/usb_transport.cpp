#include "mtp.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifdef HM_HAVE_LIBUSB
#if defined(__has_include)
#if __has_include(<libusb-1.0/libusb.h>)
#include <libusb-1.0/libusb.h>
#elif __has_include(<libusb.h>)
#include <libusb.h>
#else
#error "HM_HAVE_LIBUSB is set, but libusb.h was not found"
#endif
#else
#include <libusb.h>
#endif
#endif

namespace hm {

#ifdef HM_HAVE_LIBUSB
namespace {

constexpr unsigned int kTransferTimeoutMs = 30000;
constexpr uint16_t kHuaweiVendorId = 0x12D1;

class UsbContext {
public:
    UsbContext() {
        const int rc = libusb_init(&context_);
        if (rc != LIBUSB_SUCCESS) {
            context_ = nullptr;
            throw Error(std::string("Could not initialize libusb: ") +
                        libusb_error_name(rc));
        }
    }

    ~UsbContext() {
        if (context_) {
            libusb_exit(context_);
        }
    }

    UsbContext(const UsbContext&) = delete;
    UsbContext& operator=(const UsbContext&) = delete;

    libusb_context* get() const { return context_; }

private:
    libusb_context* context_ = nullptr;
};

libusb_context* usbContext() {
    static UsbContext context;
    return context.get();
}

std::string usbError(int rc) {
    const char* name = libusb_error_name(rc);
    return name ? name : "unknown libusb error";
}

std::string operationError(const std::string& action, int rc) {
    std::ostringstream message;
    message << action << ": " << usbError(rc);
    if (rc == LIBUSB_ERROR_BUSY || rc == LIBUSB_ERROR_ACCESS) {
        message << ". Unlock the phone, select Transfer files, and close "
                   "Photos or Image Capture if the interface is busy.";
    } else {
        message << ". Unlock the phone and select Transfer files.";
    }
    return message.str();
}

struct InterfaceMatch {
    int number = -1;
    int alternateSetting = 0;
    uint8_t endpointIn = 0;
    uint8_t endpointOut = 0;
};

bool findMatchingInterface(const libusb_config_descriptor* config,
                           uint16_t vendorId,
                           InterfaceMatch* match) {
    if (!config || !match) {
        return false;
    }

    // Two passes: a standard PTP/MTP interface always wins. Huawei phones
    // also expose vendor-specific (0xFF) interfaces such as HDC debugging,
    // which must not be mistaken for MTP; they are only a fallback for
    // devices whose MTP interface is vendor-class.
    for (int pass = 0; pass < 2; ++pass) {
    for (uint8_t i = 0; i < config->bNumInterfaces; ++i) {
        const libusb_interface& interface = config->interface[i];
        for (int a = 0; a < interface.num_altsetting; ++a) {
            const libusb_interface_descriptor& alt = interface.altsetting[a];
            const bool standardPtp =
                alt.bInterfaceClass == 0x06 &&
                alt.bInterfaceSubClass == 0x01 &&
                alt.bInterfaceProtocol == 0x01;
            const bool huaweiVendorInterface =
                vendorId == kHuaweiVendorId &&
                alt.bInterfaceClass == 0xFF;

            if (pass == 0 ? !standardPtp : !huaweiVendorInterface) {
                continue;
            }

            uint8_t endpointIn = 0;
            uint8_t endpointOut = 0;
            for (uint8_t e = 0; e < alt.bNumEndpoints; ++e) {
                const libusb_endpoint_descriptor& endpoint = alt.endpoint[e];
                if ((endpoint.bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) !=
                    LIBUSB_TRANSFER_TYPE_BULK) {
                    continue;
                }
                if ((endpoint.bEndpointAddress & LIBUSB_ENDPOINT_DIR_MASK) ==
                    LIBUSB_ENDPOINT_IN) {
                    endpointIn = endpoint.bEndpointAddress;
                } else {
                    endpointOut = endpoint.bEndpointAddress;
                }
            }

            if (endpointIn && endpointOut) {
                match->number = alt.bInterfaceNumber;
                match->alternateSetting = alt.bAlternateSetting;
                match->endpointIn = endpointIn;
                match->endpointOut = endpointOut;
                return true;
            }
        }
    }
    }
    return false;
}

std::string readStringDescriptor(libusb_device_handle* handle, uint8_t index) {
    if (!handle || index == 0) {
        return {};
    }

    unsigned char buffer[256] = {};
    const int rc = libusb_get_string_descriptor_ascii(
        handle, index, buffer, static_cast<int>(sizeof(buffer)));
    if (rc <= 0) {
        return {};
    }
    return std::string(reinterpret_cast<const char*>(buffer),
                       static_cast<std::size_t>(rc));
}

class UsbTransport final : public Transport {
public:
    UsbTransport(libusb_device_handle* handle, int interfaceNumber,
                 int alternateSetting, uint8_t endpointIn, uint8_t endpointOut,
                 bool detachedKernelDriver)
        : handle_(handle),
          interfaceNumber_(interfaceNumber),
          alternateSetting_(alternateSetting),
          endpointIn_(endpointIn),
          endpointOut_(endpointOut),
          detachedKernelDriver_(detachedKernelDriver) {}

    ~UsbTransport() override {
        if (handle_) {
            if (claimed_) {
                libusb_release_interface(handle_, interfaceNumber_);
            }
            if (detachedKernelDriver_) {
                libusb_attach_kernel_driver(handle_, interfaceNumber_);
            }
            libusb_close(handle_);
        }
    }

    UsbTransport(const UsbTransport&) = delete;
    UsbTransport& operator=(const UsbTransport&) = delete;

    void markClaimed() { claimed_ = true; }

    void write(const uint8_t* data, std::size_t len) override {
        if (len == 0) {
            return;
        }
        if (!data) {
            throw Error("USB write received a null data pointer.");
        }

        std::size_t offset = 0;
        while (offset < len) {
            const std::size_t remaining = len - offset;
            const int chunk = static_cast<int>(
                std::min<std::size_t>(remaining, static_cast<std::size_t>(INT_MAX)));
            int transferred = 0;
            int rc = LIBUSB_ERROR_TIMEOUT;
            // A halted bulk OUT endpoint (left by ptpcamerad or a previous
            // wedged session) NAKs until timeout; clear the halt and retry.
            for (int attempt = 0; attempt < 3 && rc == LIBUSB_ERROR_TIMEOUT;
                 ++attempt) {
                if (attempt > 0) {
                    libusb_clear_halt(handle_, endpointOut_);
                }
                transferred = 0;
                rc = libusb_bulk_transfer(
                    handle_, endpointOut_,
                    const_cast<unsigned char*>(data + offset), chunk,
                    &transferred, attempt == 0 ? kTransferTimeoutMs : 5000);
            }

            if (rc != LIBUSB_SUCCESS) {
                throw Error(operationError("USB write failed", rc));
            }
            if (transferred <= 0) {
                throw Error("USB write failed: libusb transferred no data. "
                            "Unlock the phone and select Transfer files.");
            }
            offset += static_cast<std::size_t>(transferred);
        }
    }

    std::size_t read(uint8_t* data, std::size_t len) override {
        if (len == 0) {
            return 0;
        }
        if (!data) {
            throw Error("USB read received a null data pointer.");
        }

        // USB bulk transfers are packet based: the device may send a whole
        // MTP container in one packet, and asking libusb for fewer bytes
        // than the packet holds loses the rest. Always read into a large
        // buffer and serve exact-size reads from it, keeping the leftover.
        if (bufferOffset_ >= buffer_.size()) {
            buffer_.assign(64 * 1024, 0);
            int transferred = 0;
            const int rc = libusb_bulk_transfer(
                handle_, endpointIn_, buffer_.data(),
                static_cast<int>(buffer_.size()), &transferred,
                kTransferTimeoutMs);
            if (rc == LIBUSB_ERROR_TIMEOUT) {
                throw Error("USB read timed out after 30 seconds. Unlock the "
                            "phone and select Transfer files.");
            }
            if (rc != LIBUSB_SUCCESS) {
                throw Error(operationError("USB read failed", rc));
            }
            buffer_.resize(static_cast<std::size_t>(transferred));
            bufferOffset_ = 0;
            if (buffer_.empty()) {
                return 0;
            }
        }

        const std::size_t available = buffer_.size() - bufferOffset_;
        const std::size_t count = std::min(len, available);
        std::memcpy(data, buffer_.data() + bufferOffset_, count);
        bufferOffset_ += count;
        return count;
    }

    std::string describe() const override {
        std::ostringstream description;
        description << "USB interface " << interfaceNumber_ << " (bulk IN 0x"
                    << std::hex << static_cast<unsigned int>(endpointIn_)
                    << ", OUT 0x"
                    << static_cast<unsigned int>(endpointOut_) << ')';
        return description.str();
    }

private:
    libusb_device_handle* handle_ = nullptr;
    int interfaceNumber_ = -1;
    int alternateSetting_ = 0;
    uint8_t endpointIn_ = 0;
    uint8_t endpointOut_ = 0;
    bool detachedKernelDriver_ = false;
    bool claimed_ = false;
    std::vector<uint8_t> buffer_;
    std::size_t bufferOffset_ = 0;
};

struct DeviceList {
    libusb_device** devices = nullptr;

    ~DeviceList() {
        if (devices) {
            libusb_free_device_list(devices, 1);
        }
    }

    DeviceList(const DeviceList&) = delete;
    DeviceList& operator=(const DeviceList&) = delete;
    DeviceList() = default;
};

bool readDeviceDescriptor(libusb_device* device,
                          libusb_device_descriptor* descriptor) {
    return libusb_get_device_descriptor(device, descriptor) == LIBUSB_SUCCESS;
}

bool matchingConfig(libusb_device* device, uint16_t vendorId,
                    libusb_config_descriptor** config,
                    InterfaceMatch* interfaceMatch) {
    *config = nullptr;
    libusb_config_descriptor* activeConfig = nullptr;
    int rc = libusb_get_active_config_descriptor(device, &activeConfig);

    if (rc == LIBUSB_SUCCESS) {
        if (findMatchingInterface(activeConfig, vendorId, interfaceMatch)) {
            *config = activeConfig;
            return true;
        }
        libusb_free_config_descriptor(activeConfig);
    }

    libusb_device_descriptor descriptor{};
    if (!readDeviceDescriptor(device, &descriptor)) {
        return false;
    }

    for (uint8_t i = 0; i < descriptor.bNumConfigurations; ++i) {
        libusb_config_descriptor* candidate = nullptr;
        if (libusb_get_config_descriptor(device, i, &candidate) !=
            LIBUSB_SUCCESS) {
            continue;
        }
        if (findMatchingInterface(candidate, vendorId, interfaceMatch)) {
            *config = candidate;
            return true;
        }
        libusb_free_config_descriptor(candidate);
    }
    return false;
}

}  // namespace

std::vector<UsbDeviceDesc> listMtpDevices() {
    libusb_context* context = usbContext();
    DeviceList list;
    const ssize_t count = libusb_get_device_list(context, &list.devices);
    if (count < 0) {
        throw Error(operationError("Could not enumerate USB devices",
                                   static_cast<int>(count)));
    }

    std::vector<UsbDeviceDesc> result;
    for (ssize_t i = 0; i < count; ++i) {
        libusb_device* device = list.devices[i];
        libusb_device_descriptor descriptor{};
        if (!readDeviceDescriptor(device, &descriptor)) {
            continue;
        }

        libusb_config_descriptor* config = nullptr;
        InterfaceMatch interfaceMatch;
        if (!matchingConfig(device, descriptor.idVendor, &config,
                           &interfaceMatch)) {
            continue;
        }
        libusb_free_config_descriptor(config);

        UsbDeviceDesc item;
        item.vid = descriptor.idVendor;
        item.pid = descriptor.idProduct;
        item.bus = static_cast<int>(libusb_get_bus_number(device));
        item.address = static_cast<int>(libusb_get_device_address(device));

        libusb_device_handle* handle = nullptr;
        if (libusb_open(device, &handle) == LIBUSB_SUCCESS && handle) {
            item.manufacturer =
                readStringDescriptor(handle, descriptor.iManufacturer);
            item.product = readStringDescriptor(handle, descriptor.iProduct);
            item.serial = readStringDescriptor(handle, descriptor.iSerialNumber);
            libusb_close(handle);
        }

        result.push_back(std::move(item));
    }
    return result;
}

std::unique_ptr<Transport> openUsbTransport(uint16_t vid, uint16_t pid) {
    libusb_context* context = usbContext();
    DeviceList list;
    const ssize_t count = libusb_get_device_list(context, &list.devices);
    if (count < 0) {
        throw Error(operationError("Could not enumerate USB devices",
                                   static_cast<int>(count)));
    }

    int lastError = LIBUSB_ERROR_NOT_FOUND;
    for (ssize_t i = 0; i < count; ++i) {
        libusb_device* device = list.devices[i];
        libusb_device_descriptor descriptor{};
        if (!readDeviceDescriptor(device, &descriptor)) {
            continue;
        }
        if ((vid != 0 && descriptor.idVendor != vid) ||
            (pid != 0 && descriptor.idProduct != pid)) {
            continue;
        }

        libusb_config_descriptor* config = nullptr;
        InterfaceMatch interfaceMatch;
        if (!matchingConfig(device, descriptor.idVendor, &config,
                           &interfaceMatch)) {
            continue;
        }

        libusb_device_handle* handle = nullptr;
        int rc = libusb_open(device, &handle);
        if (rc != LIBUSB_SUCCESS || !handle) {
            lastError = rc;
            libusb_free_config_descriptor(config);
            continue;
        }

        int currentConfiguration = 0;
        rc = libusb_get_configuration(handle, &currentConfiguration);
        if (rc != LIBUSB_SUCCESS) {
            lastError = rc;
            libusb_close(handle);
            libusb_free_config_descriptor(config);
            continue;
        }

        if (currentConfiguration != config->bConfigurationValue) {
            rc = libusb_set_configuration(handle, config->bConfigurationValue);
            if (rc != LIBUSB_SUCCESS) {
                lastError = rc;
                libusb_close(handle);
                libusb_free_config_descriptor(config);
                continue;
            }
        }

        bool detached = false;
        const int driverActive =
            libusb_kernel_driver_active(handle, interfaceMatch.number);
        if (driverActive == 1) {
            rc = libusb_detach_kernel_driver(handle, interfaceMatch.number);
            if (rc != LIBUSB_SUCCESS) {
                lastError = rc;
                libusb_close(handle);
                libusb_free_config_descriptor(config);
                continue;
            }
            detached = true;
        }

        rc = libusb_claim_interface(handle, interfaceMatch.number);
        if (rc != LIBUSB_SUCCESS) {
            lastError = rc;
            if (detached) {
                libusb_attach_kernel_driver(handle, interfaceMatch.number);
            }
            libusb_close(handle);
            libusb_free_config_descriptor(config);
            continue;
        }

        if (interfaceMatch.alternateSetting != 0) {
            rc = libusb_set_interface_alt_setting(
                handle, interfaceMatch.number, interfaceMatch.alternateSetting);
            if (rc != LIBUSB_SUCCESS) {
                lastError = rc;
                libusb_release_interface(handle, interfaceMatch.number);
                if (detached) {
                    libusb_attach_kernel_driver(handle, interfaceMatch.number);
                }
                libusb_close(handle);
                libusb_free_config_descriptor(config);
                continue;
            }
        }

        // Clear any halted endpoints left by a previous session or by
        // macOS ptpcamerad; a halted bulk OUT endpoint NAKs writes until
        // the transfer times out.
        libusb_clear_halt(handle, interfaceMatch.endpointOut);
        libusb_clear_halt(handle, interfaceMatch.endpointIn);

        libusb_free_config_descriptor(config);
        auto transport = std::unique_ptr<UsbTransport>(new UsbTransport(
            handle, interfaceMatch.number, interfaceMatch.alternateSetting,
            interfaceMatch.endpointIn, interfaceMatch.endpointOut, detached));
        transport->markClaimed();
        return transport;
    }

    if (lastError != LIBUSB_ERROR_NOT_FOUND) {
        throw Error(operationError("Could not open the MTP USB interface",
                                   lastError));
    }
    throw Error("No matching MTP USB device was found. Unlock the phone and "
                "select Transfer files, then reconnect it if needed.");
}

std::string dumpUsbDevices() {
    libusb_context* context = usbContext();
    DeviceList list;
    const ssize_t count = libusb_get_device_list(context, &list.devices);
    if (count < 0) {
        throw Error(operationError("Could not enumerate USB devices",
                                   static_cast<int>(count)));
    }
    std::ostringstream out;
    char buf[256];
    for (ssize_t i = 0; i < count; ++i) {
        libusb_device* device = list.devices[i];
        libusb_device_descriptor descriptor{};
        if (!readDeviceDescriptor(device, &descriptor)) continue;
        libusb_device_handle* handle = nullptr;
        const bool opened =
            libusb_open(device, &handle) == LIBUSB_SUCCESS && handle;
        std::snprintf(buf, sizeof(buf), "%04x:%04x bus %d addr %d %s %s\n",
                      descriptor.idVendor, descriptor.idProduct,
                      libusb_get_bus_number(device),
                      libusb_get_device_address(device),
                      opened ? readStringDescriptor(handle, descriptor.iManufacturer).c_str() : "",
                      opened ? readStringDescriptor(handle, descriptor.iProduct).c_str() : "");
        out << buf;
        for (uint8_t c = 0; c < descriptor.bNumConfigurations; ++c) {
            libusb_config_descriptor* config = nullptr;
            if (libusb_get_config_descriptor(device, c, &config) != LIBUSB_SUCCESS)
                continue;
            for (uint8_t n = 0; n < config->bNumInterfaces; ++n) {
                const libusb_interface& interface = config->interface[n];
                for (int a = 0; a < interface.num_altsetting; ++a) {
                    const libusb_interface_descriptor& alt = interface.altsetting[a];
                    std::snprintf(buf, sizeof(buf),
                        "  cfg %u iface %u alt %u class %02x sub %02x proto %02x endpoints %u name \"%s\"\n",
                        config->bConfigurationValue, alt.bInterfaceNumber,
                        alt.bAlternateSetting, alt.bInterfaceClass,
                        alt.bInterfaceSubClass, alt.bInterfaceProtocol,
                        alt.bNumEndpoints,
                        opened ? readStringDescriptor(handle, alt.iInterface).c_str() : "");
                    out << buf;
                    for (uint8_t e = 0; e < alt.bNumEndpoints; ++e) {
                        const libusb_endpoint_descriptor& ep = alt.endpoint[e];
                        std::snprintf(buf, sizeof(buf),
                            "    ep %02x attr %02x maxpacket %u\n",
                            ep.bEndpointAddress, ep.bmAttributes, ep.wMaxPacketSize);
                        out << buf;
                    }
                }
            }
            libusb_free_config_descriptor(config);
        }
        if (opened) libusb_close(handle);
    }
    return out.str();
}

#else

std::vector<UsbDeviceDesc> listMtpDevices() {
    throw Error("built without libusb support; USB device listing is unavailable");
}

std::unique_ptr<Transport> openUsbTransport(uint16_t, uint16_t) {
    throw Error("built without libusb support; USB transport is unavailable");
}

std::string dumpUsbDevices() {
    throw Error("built without libusb support; USB dump is unavailable");
}

#endif

}  // namespace hm
