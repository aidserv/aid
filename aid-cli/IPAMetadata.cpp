#include "IPAMetadata.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

constexpr std::size_t kMaxMetadataSize = 32 * 1024 * 1024;
constexpr std::size_t kEocdSearchSize = 22 + 0xFFFF;

std::uint16_t ReadU16LE(const std::vector<std::uint8_t>& data, std::size_t offset) {
    return static_cast<std::uint16_t>(data[offset]) |
           (static_cast<std::uint16_t>(data[offset + 1]) << 8);
}

std::uint32_t ReadU32LE(const std::vector<std::uint8_t>& data, std::size_t offset) {
    return static_cast<std::uint32_t>(data[offset]) |
           (static_cast<std::uint32_t>(data[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(data[offset + 2]) << 16) |
           (static_cast<std::uint32_t>(data[offset + 3]) << 24);
}

bool EqualsAsciiIgnoreCase(std::string_view value, std::string_view expected) {
    if (value.size() != expected.size()) return false;
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(value[i])) !=
            std::tolower(static_cast<unsigned char>(expected[i]))) {
            return false;
        }
    }
    return true;
}

IPAMetadataDsidResult Error(const std::string& code, const std::string& message) {
    IPAMetadataDsidResult result;
    result.errorCode = code;
    result.message = message;
    return result;
}

bool ReadFileRange(
    std::ifstream& file,
    std::uint64_t offset,
    std::size_t size,
    std::vector<std::uint8_t>& data) {
    data.resize(size);
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!file || size > static_cast<std::size_t>((std::numeric_limits<std::streamsize>::max)())) {
        return false;
    }
    if (size != 0) {
        file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
        if (!file) return false;
    }
    return true;
}

bool InflateRawDeflate(
    const std::vector<std::uint8_t>& compressed,
    std::size_t expectedSize,
    std::vector<std::uint8_t>& output) {
    if (expectedSize > kMaxMetadataSize) return false;
    output.resize(expectedSize);

    z_stream stream = {};
    if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) return false;
    stream.next_in = const_cast<Bytef*>(compressed.data());
    stream.avail_in = static_cast<uInt>(compressed.size());
    stream.next_out = output.data();
    stream.avail_out = static_cast<uInt>(output.size());
    const int status = inflate(&stream, Z_FINISH);
    const std::size_t produced = stream.total_out;
    inflateEnd(&stream);
    return status == Z_STREAM_END && produced == expectedSize;
}

bool ExtractITunesMetadata(
    const std::filesystem::path& ipaPath,
    std::vector<std::uint8_t>& metadata,
    std::string& errorMessage) {
    std::ifstream file(ipaPath, std::ios::binary);
    if (!file) {
        errorMessage = "unable to open IPA";
        return false;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff fileSizeSigned = file.tellg();
    if (fileSizeSigned <= 0) {
        errorMessage = "IPA is empty";
        return false;
    }
    const std::uint64_t fileSize = static_cast<std::uint64_t>(fileSizeSigned);
    const std::size_t searchSize = static_cast<std::size_t>(
        (std::min)(fileSize, static_cast<std::uint64_t>(kEocdSearchSize)));

    std::vector<std::uint8_t> tail;
    if (!ReadFileRange(file, fileSize - searchSize, searchSize, tail)) {
        errorMessage = "unable to read ZIP end record";
        return false;
    }

    std::size_t eocd = std::string::npos;
    for (std::size_t i = tail.size(); i >= 22; --i) {
        const std::size_t offset = i - 22;
        if (ReadU32LE(tail, offset) == 0x06054b50U) {
            eocd = offset;
            break;
        }
    }
    if (eocd == std::string::npos) {
        errorMessage = "ZIP end record not found";
        return false;
    }

    if (ReadU16LE(tail, eocd + 4) != 0 || ReadU16LE(tail, eocd + 6) != 0) {
        errorMessage = "multi-disk ZIP is not supported";
        return false;
    }
    const std::uint16_t entryCount = ReadU16LE(tail, eocd + 10);
    const std::uint32_t centralSize = ReadU32LE(tail, eocd + 12);
    const std::uint32_t centralOffset = ReadU32LE(tail, eocd + 16);
    if (entryCount == 0xFFFF || centralSize == 0xFFFFFFFFU || centralOffset == 0xFFFFFFFFU) {
        errorMessage = "ZIP64 IPA is not supported";
        return false;
    }
    if (static_cast<std::uint64_t>(centralOffset) + centralSize > fileSize) {
        errorMessage = "invalid ZIP central directory";
        return false;
    }

    std::vector<std::uint8_t> central;
    if (!ReadFileRange(file, centralOffset, centralSize, central)) {
        errorMessage = "unable to read ZIP central directory";
        return false;
    }

    std::size_t position = 0;
    for (std::uint16_t index = 0; index < entryCount; ++index) {
        if (position + 46 > central.size() || ReadU32LE(central, position) != 0x02014b50U) {
            errorMessage = "invalid ZIP central entry";
            return false;
        }
        const std::uint16_t flags = ReadU16LE(central, position + 8);
        const std::uint16_t method = ReadU16LE(central, position + 10);
        const std::uint32_t crc = ReadU32LE(central, position + 16);
        const std::uint32_t compressedSize = ReadU32LE(central, position + 20);
        const std::uint32_t uncompressedSize = ReadU32LE(central, position + 24);
        const std::uint16_t nameSize = ReadU16LE(central, position + 28);
        const std::uint16_t extraSize = ReadU16LE(central, position + 30);
        const std::uint16_t commentSize = ReadU16LE(central, position + 32);
        const std::uint32_t localOffset = ReadU32LE(central, position + 42);
        const std::size_t entrySize = 46ULL + nameSize + extraSize + commentSize;
        if (position + entrySize > central.size()) {
            errorMessage = "truncated ZIP central entry";
            return false;
        }

        const std::string_view name(
            reinterpret_cast<const char*>(central.data() + position + 46),
            nameSize);
        if (EqualsAsciiIgnoreCase(name, "iTunesMetadata.plist")) {
            if (flags & 1) {
                errorMessage = "encrypted iTunesMetadata.plist is not supported";
                return false;
            }
            if (compressedSize == 0xFFFFFFFFU || uncompressedSize == 0xFFFFFFFFU ||
                localOffset == 0xFFFFFFFFU) {
                errorMessage = "ZIP64 metadata entry is not supported";
                return false;
            }
            if (compressedSize > kMaxMetadataSize || uncompressedSize > kMaxMetadataSize) {
                errorMessage = "iTunesMetadata.plist is too large";
                return false;
            }

            std::vector<std::uint8_t> localHeader;
            if (!ReadFileRange(file, localOffset, 30, localHeader) ||
                ReadU32LE(localHeader, 0) != 0x04034b50U) {
                errorMessage = "invalid ZIP local header";
                return false;
            }
            const std::uint16_t localNameSize = ReadU16LE(localHeader, 26);
            const std::uint16_t localExtraSize = ReadU16LE(localHeader, 28);
            const std::uint64_t dataOffset =
                static_cast<std::uint64_t>(localOffset) + 30ULL + localNameSize + localExtraSize;
            if (dataOffset + compressedSize > fileSize) {
                errorMessage = "truncated ZIP metadata entry";
                return false;
            }

            std::vector<std::uint8_t> compressed;
            if (!ReadFileRange(file, dataOffset, compressedSize, compressed)) {
                errorMessage = "unable to read iTunesMetadata.plist";
                return false;
            }

            if (method == 0) {
                if (compressedSize != uncompressedSize) {
                    errorMessage = "invalid stored metadata size";
                    return false;
                }
                metadata = std::move(compressed);
            } else if (method == 8) {
                if (!InflateRawDeflate(compressed, uncompressedSize, metadata)) {
                    errorMessage = "unable to decompress iTunesMetadata.plist";
                    return false;
                }
            } else {
                errorMessage = "unsupported ZIP compression method";
                return false;
            }

            const uLong actualCrc = crc32(
                crc32(0L, Z_NULL, 0),
                metadata.data(),
                static_cast<uInt>(metadata.size()));
            if (static_cast<std::uint32_t>(actualCrc) != crc) {
                errorMessage = "iTunesMetadata.plist CRC mismatch";
                return false;
            }
            return true;
        }

        position += entrySize;
    }

    errorMessage = "iTunesMetadata.plist not found";
    return false;
}

std::string Trim(std::string_view value) {
    std::size_t begin = 0;
    std::size_t end = value.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
    return std::string(value.substr(begin, end - begin));
}

bool ParseDsidText(std::string_view text, std::uint64_t& dsid) {
    const std::string value = Trim(text);
    if (value.empty()) return false;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), dsid, 10);
    return parsed.ec == std::errc() && parsed.ptr == value.data() + value.size();
}

enum class FieldState {
    NotFound,
    Valid,
    Invalid
};

FieldState ExtractXmlField(
    const std::string& xml,
    const std::string& key,
    std::uint64_t& dsid) {
    const std::string keyTag = "<key>" + key + "</key>";
    const std::size_t keyPosition = xml.find(keyTag);
    if (keyPosition == std::string::npos) return FieldState::NotFound;

    const std::size_t valueTagStart = xml.find('<', keyPosition + keyTag.size());
    if (valueTagStart == std::string::npos) return FieldState::Invalid;
    const std::size_t valueTagEnd = xml.find('>', valueTagStart);
    if (valueTagEnd == std::string::npos) return FieldState::Invalid;

    const std::string tag = Trim(std::string_view(
        xml.data() + valueTagStart + 1,
        valueTagEnd - valueTagStart - 1));
    if (tag != "integer" && tag != "string") return FieldState::Invalid;

    const std::string closingTag = "</" + tag + ">";
    const std::size_t valueEnd = xml.find(closingTag, valueTagEnd + 1);
    if (valueEnd == std::string::npos) return FieldState::Invalid;
    const std::string_view text(
        xml.data() + valueTagEnd + 1,
        valueEnd - valueTagEnd - 1);
    return ParseDsidText(text, dsid) ? FieldState::Valid : FieldState::Invalid;
}

class BinaryPlistReader {
public:
    BinaryPlistReader(const std::vector<std::uint8_t>& data) : data_(data) {}

    bool Initialize() {
        static constexpr std::array<std::uint8_t, 8> signature = {
            'b', 'p', 'l', 'i', 's', 't', '0', '0'
        };
        if (data_.size() < 40 ||
            !std::equal(signature.begin(), signature.end(), data_.begin())) {
            return false;
        }
        const std::size_t trailer = data_.size() - 32;
        offsetSize_ = data_[trailer + 6];
        refSize_ = data_[trailer + 7];
        objectCount_ = ReadBE64(trailer + 8);
        topObject_ = ReadBE64(trailer + 16);
        offsetTable_ = ReadBE64(trailer + 24);
        if (offsetSize_ == 0 || offsetSize_ > 8 || refSize_ == 0 || refSize_ > 8 ||
            objectCount_ == 0 || objectCount_ > 10'000'000 ||
            objectCount_ > data_.size() ||
            topObject_ >= objectCount_ || offsetTable_ >= trailer ||
            offsetTable_ + objectCount_ * offsetSize_ > trailer) {
            return false;
        }

        offsets_.reserve(static_cast<std::size_t>(objectCount_));
        for (std::uint64_t i = 0; i < objectCount_; ++i) {
            const std::uint64_t offset = ReadBE(
                static_cast<std::size_t>(offsetTable_ + i * offsetSize_),
                static_cast<std::size_t>(offsetSize_));
            if (offset >= offsetTable_) return false;
            offsets_.push_back(static_cast<std::size_t>(offset));
        }
        return true;
    }

    FieldState LookupField(const std::string& wanted, std::uint64_t& dsid) {
        const std::size_t top = offsets_[static_cast<std::size_t>(topObject_)];
        if (top >= data_.size()) return FieldState::Invalid;
        const std::uint8_t marker = data_[top];
        if ((marker >> 4) != 0x0D) return FieldState::Invalid;

        std::uint64_t count = 0;
        std::size_t refs = 0;
        if (!ReadLength(top, count, refs)) return FieldState::Invalid;
        if (count > (data_.size() - refs) / (2ULL * refSize_)) return FieldState::Invalid;

        for (std::uint64_t i = 0; i < count; ++i) {
            const std::uint64_t keyRef = ReadBE(
                refs + static_cast<std::size_t>(i * refSize_),
                refSize_);
            const std::uint64_t valueRef = ReadBE(
                refs + static_cast<std::size_t>((count + i) * refSize_),
                refSize_);
            std::string key;
            if (!ReadString(keyRef, key)) return FieldState::Invalid;
            if (key != wanted) continue;
            return ReadDsidValue(valueRef, dsid);
        }
        return FieldState::NotFound;
    }

private:
    std::uint64_t ReadBE(std::size_t offset, std::size_t size) const {
        if (offset > data_.size() || size > data_.size() - offset) {
            throw std::out_of_range("bplist read");
        }
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < size; ++i) value = (value << 8) | data_[offset + i];
        return value;
    }

    std::uint64_t ReadBE64(std::size_t offset) const {
        return ReadBE(offset, 8);
    }

    bool ReadLength(std::size_t offset, std::uint64_t& length, std::size_t& payload) {
        if (offset >= data_.size()) return false;
        const std::uint8_t marker = data_[offset];
        length = marker & 0x0F;
        payload = offset + 1;
        if (length != 0x0F) return true;

        if (payload >= data_.size() || (data_[payload] >> 4) != 0x01) return false;
        const std::size_t intSize = static_cast<std::size_t>(1) << (data_[payload] & 0x0F);
        if (intSize > 8 || payload + 1 + intSize > data_.size()) return false;
        length = ReadBE(payload + 1, intSize);
        payload += 1 + intSize;
        return true;
    }

    bool ReadString(std::uint64_t reference, std::string& value) {
        if (reference >= offsets_.size()) return false;
        const std::size_t offset = offsets_[static_cast<std::size_t>(reference)];
        const std::uint8_t marker = data_[offset];
        const std::uint8_t type = marker >> 4;
        std::uint64_t length = 0;
        std::size_t payload = 0;
        if (!ReadLength(offset, length, payload)) return false;

        if (type == 0x05 || type == 0x07) {
            if (length > data_.size() - payload) return false;
            value.assign(
                reinterpret_cast<const char*>(data_.data() + payload),
                static_cast<std::size_t>(length));
            return true;
        }
        if (type == 0x06) {
            if (length > (data_.size() - payload) / 2) return false;
            value.clear();
            value.reserve(static_cast<std::size_t>(length));
            for (std::uint64_t i = 0; i < length; ++i) {
                const std::uint16_t code =
                    (static_cast<std::uint16_t>(data_[payload + i * 2]) << 8) |
                    data_[payload + i * 2 + 1];
                if (code > 0x7F) return false;
                value.push_back(static_cast<char>(code));
            }
            return true;
        }
        return false;
    }

    bool ReadUnsigned(std::uint64_t reference, std::uint64_t& value) {
        if (reference >= offsets_.size()) return false;
        const std::size_t offset = offsets_[static_cast<std::size_t>(reference)];
        const std::uint8_t marker = data_[offset];
        const std::uint8_t type = marker >> 4;
        if (type == 0x01) {
            const std::size_t size = static_cast<std::size_t>(1) << (marker & 0x0F);
            if (size > 8 || offset + 1 + size > data_.size()) return false;
            value = ReadBE(offset + 1, size);
            return true;
        }
        if (type == 0x08) {
            const std::size_t size = static_cast<std::size_t>(marker & 0x0F) + 1;
            if (size > 8 || offset + 1 + size > data_.size()) return false;
            value = ReadBE(offset + 1, size);
            return true;
        }
        return false;
    }

    FieldState ReadDsidValue(std::uint64_t reference, std::uint64_t& dsid) {
        std::uint64_t number = 0;
        if (ReadUnsigned(reference, number)) {
            dsid = number;
            return FieldState::Valid;
        }
        std::string text;
        if (!ReadString(reference, text)) return FieldState::Invalid;
        return ParseDsidText(text, dsid) ? FieldState::Valid : FieldState::Invalid;
    }

    const std::vector<std::uint8_t>& data_;
    std::size_t offsetSize_ = 0;
    std::size_t refSize_ = 0;
    std::uint64_t objectCount_ = 0;
    std::uint64_t topObject_ = 0;
    std::uint64_t offsetTable_ = 0;
    std::vector<std::size_t> offsets_;
};

IPAMetadataDsidResult ParseMetadataDsid(const std::vector<std::uint8_t>& metadata) {
    if (metadata.empty()) return Error("IPA_PLIST_INVALID", "iTunesMetadata.plist is empty");

    std::optional<std::uint64_t> dspersonId;
    std::optional<std::uint64_t> purchaserId;

    if (metadata.size() >= 8 && metadata[0] == 'b' && metadata[1] == 'p') {
        BinaryPlistReader reader(metadata);
        try {
            if (!reader.Initialize()) {
                return Error("IPA_PLIST_INVALID", "invalid binary plist");
            }
            const FieldState dspState = reader.LookupField("DSPersonID", dspersonId.emplace(0));
            if (dspState == FieldState::Invalid) {
                return Error("IPA_DSID_INVALID", "DSPersonID is invalid");
            }
            if (dspState == FieldState::Valid) {
                IPAMetadataDsidResult result;
                result.ok = true;
                result.dsid = static_cast<std::int64_t>(*dspersonId);
                result.sourceKey = "DSPersonID";
                return result;
            }

            const FieldState purchaserState =
                reader.LookupField("PurchaserID", purchaserId.emplace(0));
            if (purchaserState == FieldState::Invalid) {
                return Error("IPA_DSID_INVALID", "PurchaserID is invalid");
            }
            if (purchaserState == FieldState::Valid) {
                IPAMetadataDsidResult result;
                result.ok = true;
                result.dsid = static_cast<std::int64_t>(*purchaserId);
                result.sourceKey = "PurchaserID";
                return result;
            }
        }
        catch (const std::exception&) {
            return Error("IPA_PLIST_INVALID", "invalid binary plist");
        }
    } else {
        const std::string xml(
            reinterpret_cast<const char*>(metadata.data()),
            metadata.size());
        std::uint64_t value = 0;
        const FieldState dspState = ExtractXmlField(xml, "DSPersonID", value);
        if (dspState == FieldState::Invalid) {
            return Error("IPA_DSID_INVALID", "DSPersonID is invalid");
        }
        if (dspState == FieldState::Valid) {
            IPAMetadataDsidResult result;
            result.ok = true;
            result.dsid = static_cast<std::int64_t>(value);
            result.sourceKey = "DSPersonID";
            return result;
        }

        value = 0;
        const FieldState purchaserState = ExtractXmlField(xml, "PurchaserID", value);
        if (purchaserState == FieldState::Invalid) {
            return Error("IPA_DSID_INVALID", "PurchaserID is invalid");
        }
        if (purchaserState == FieldState::Valid) {
            IPAMetadataDsidResult result;
            result.ok = true;
            result.dsid = static_cast<std::int64_t>(value);
            result.sourceKey = "PurchaserID";
            return result;
        }
    }

    return Error(
        "IPA_DSID_NOT_FOUND",
        "DSPersonID and PurchaserID were not found");
}

} // namespace

IPAMetadataDsidResult ReadIPAMetadataDsid(const std::filesystem::path& ipaPath) {
    std::vector<std::uint8_t> metadata;
    std::string error;
    if (!ExtractITunesMetadata(ipaPath, metadata, error)) {
        const std::string code =
            error == "iTunesMetadata.plist not found"
                ? "IPA_METADATA_NOT_FOUND"
                : "IPA_ZIP_INVALID";
        return Error(code, error);
    }

    auto result = ParseMetadataDsid(metadata);
    if (result.ok && result.dsid < 0) {
        return Error("IPA_DSID_INVALID", "DSID exceeds the supported signed 64-bit range");
    }
    return result;
}
