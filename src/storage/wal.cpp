#include "storage/wal.h"

#include <algorithm>
#include <cerrno>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "storage/crc32.h"

// Log header and record encoding, the torn-tail scan and append/sync; the byte
// layout is in wal.h.

namespace graphstore::storage {

namespace {

constexpr std::size_t kHeaderVersionOffset = 8;
constexpr std::size_t kHeaderPageSizeOffset = 12;
constexpr std::size_t kHeaderStartLsnOffset = 16;
constexpr std::size_t kHeaderChecksumOffset = 28;

constexpr std::size_t kRecordChecksumBytes = 4;
constexpr std::size_t kRecordLengthOffset = 4;
constexpr std::size_t kRecordLsnOffset = 8;
constexpr std::size_t kRecordCountOffset = 16;
constexpr std::size_t kRecordFlagsOffset = 20;

using HeaderBytes = std::array<std::byte, kWalHeaderSize>;

std::size_t recordLength(std::size_t imageCount) {
    return kWalRecordHeaderSize + imageCount * kWalImageBytes;
}

std::size_t imageOffset(std::size_t index) {
    return kWalRecordHeaderSize + index * kWalImageBytes;
}

HeaderBytes encodeHeader(Lsn startLsn) {
    HeaderBytes header{};
    std::ranges::copy(std::as_bytes(std::span(kWalMagic)), header.begin());
    putU32(header, kHeaderVersionOffset, kWalFormatVersion);
    putU32(header, kHeaderPageSizeOffset, static_cast<std::uint32_t>(kPageSize));
    putU64(header, kHeaderStartLsnOffset, startLsn);
    putU32(header, kHeaderChecksumOffset,
           crc32(std::span<const std::byte>(header).first(kHeaderChecksumOffset)));
    return header;
}

struct HeaderFields {
    Lsn startLsn = 1;
    std::uint32_t version = kWalFormatVersion;
};

// post: the start LSN and version of a valid header, or the error open
//       reports for it
Result<HeaderFields> decodeHeader(const std::string& path, std::span<const std::byte> header) {
    const bool magicMatches =
        header.size() == kWalHeaderSize &&
        std::ranges::equal(std::as_bytes(std::span(kWalMagic)), header.first(kWalMagic.size()));
    if (!magicMatches) {
        return Status(StatusCode::NotAGraphStoreFile,
                      path + ": not a GraphStore write-ahead log");
    }
    if (getU32(header, kHeaderChecksumOffset) != crc32(header.first(kHeaderChecksumOffset))) {
        return Status(StatusCode::Corruption, path + ": header checksum mismatch");
    }
    const std::uint32_t version = getU32(header, kHeaderVersionOffset);
    if (version < kWalOldestReadableVersion || version > kWalFormatVersion) {
        return Status(StatusCode::UnsupportedFormat,
                      path + ": unsupported log format version " + std::to_string(version));
    }
    const std::uint32_t pageSize = getU32(header, kHeaderPageSizeOffset);
    if (pageSize != kPageSize) {
        return Status(StatusCode::UnsupportedFormat,
                      path + ": unsupported page size " + std::to_string(pageSize));
    }
    return HeaderFields{getU64(header, kHeaderStartLsnOffset), version};
}

// The bytes of one valid record, or nothing when the record at that offset
// ends the log (short, bad length or count, bad CRC32 or an unexpected LSN).
using RecordBytes = std::optional<std::vector<std::byte>>;

// post: the record's flags, zero in a version 1 log
std::uint32_t recordFlags(std::span<const std::byte> record, std::uint32_t version) {
    return version >= 2 ? getU32(record, kRecordFlagsOffset) : 0;
}

// Whether readRecordAt checks each image's page id and checksum after the
// record CRC32. Skip is safe only for a record the WriteAheadLog::open scan
// already read with Verify: the record CRC32 covers every image byte, so a
// record that still matches it holds the images the scan proved consistent.
// That holds for replay because it runs only during recovery at open
// (recoverStore, src/storage/recovery.cpp), over the records that open
// scanned; a caller replaying records appended after open must use Verify.
enum class ImageCheck { Verify, Skip };

// post: the record at offset when it is valid and has LSN expected; nothing
//       when it ends the log; IoError on a failed read; with Verify,
//       Corruption naming the LSN and page when the CRC32 matches but an
//       image is inconsistent, which only a writer bug or tampering can
//       produce
// post: Corruption naming the LSN and offset when a record whose CRC32
//       matches carries a flag no writer sets
Status checkFlags(std::span<const std::byte> record, std::uint32_t version,
                  const std::string& path, Lsn lsn, std::uint64_t offset) {
    if ((recordFlags(record, version) & ~kWalRecordMore) == 0) {
        return Status::okStatus();
    }
    return Status(StatusCode::Corruption, path + ": log record " + std::to_string(lsn) +
                                              " at offset " + std::to_string(offset) +
                                              " has unknown flags " +
                                              std::to_string(recordFlags(record, version)));
}

// post: Corruption naming the LSN and page when an image of record, whose
//       CRC32 matches, is inconsistent with its checksum or page id
Status checkImages(std::span<const std::byte> record, const std::string& path, Lsn lsn) {
    const std::size_t count = getU32(record, kRecordCountOffset);
    for (std::size_t i = 0; i < count; ++i) {
        const PageId id = getU64(record, imageOffset(i));
        const ConstPageSpan image(record.subspan(imageOffset(i) + 8, kPageSize).data(), kPageSize);
        if (pageId(image) != id || !checksumMatches(image)) {
            return Status(StatusCode::Corruption,
                          path + ": log record " + std::to_string(lsn) +
                              ": the image of page " + std::to_string(id) +
                              " is inconsistent with its checksum or page id");
        }
    }
    return Status::okStatus();
}

Result<RecordBytes> readRecordAt(int fd, const std::string& path, std::uint64_t offset,
                                 Lsn expected, ImageCheck check, std::uint32_t version) {
    std::array<std::byte, kWalRecordHeaderSize> header{};
    const std::int64_t gotHeader =
        readFully(fd, header.data(), header.size(), static_cast<off_t>(offset));
    if (gotHeader < 0) {
        const int err = errno;
        return Status(StatusCode::IoError, path + ": cannot read log record: " + errnoText(err));
    }
    if (static_cast<std::size_t>(gotHeader) != header.size()) {
        return RecordBytes{};
    }
    const std::uint32_t length = getU32(header, kRecordLengthOffset);
    const std::uint32_t count = getU32(header, kRecordCountOffset);
    if (count < 1 || count > kWalMaxImages || length != recordLength(count)) {
        return RecordBytes{};
    }
    std::vector<std::byte> record(length);
    const std::int64_t got = readFully(fd, record.data(), record.size(), static_cast<off_t>(offset));
    if (got < 0) {
        const int err = errno;
        return Status(StatusCode::IoError, path + ": cannot read log record: " + errnoText(err));
    }
    if (static_cast<std::size_t>(got) != record.size()) {
        return RecordBytes{};
    }
    const std::span<const std::byte> bytes(record);
    if (getU32(bytes, 0) != crc32(bytes.subspan(kRecordChecksumBytes)) ||
        getU64(bytes, kRecordLsnOffset) != expected) {
        return RecordBytes{};
    }
    // A flag no writer sets in a record whose CRC32 matches is not a torn
    // write; cutting it as one could drop confirmed records after it.
    const Status flags = checkFlags(bytes, version, path, expected, offset);
    if (!flags.ok()) {
        return flags;
    }
    if (check == ImageCheck::Verify) {
        const Status images = checkImages(bytes, path, expected);
        if (!images.ok()) {
            return images;
        }
    }
    return RecordBytes(std::move(record));
}

// The longest record: a header and kWalMaxImages images. A torn tail is at
// most the one unconfirmed record, so more bytes than this after the last
// valid record mean damage before later records.
constexpr std::size_t kWalMaxRecordBytes = kWalRecordHeaderSize + kWalMaxImages * kWalImageBytes;

struct LaterRecord {
    std::size_t offset = 0;
    Lsn lsn = 0;
};

// post: the first whole record in tail at an offset above 0 whose length
//       matches its image count, whose CRC32 matches and whose LSN is above
//       after; nothing when there is none
std::optional<LaterRecord> findLaterRecord(std::span<const std::byte> tail, Lsn after) {
    for (std::size_t at = 1; at + recordLength(1) <= tail.size(); ++at) {
        const std::span<const std::byte> rest = tail.subspan(at);
        const std::uint32_t length = getU32(rest, kRecordLengthOffset);
        const std::uint32_t count = getU32(rest, kRecordCountOffset);
        if (count < 1 || count > kWalMaxImages || length != recordLength(count) ||
            length > rest.size()) {
            continue;
        }
        const std::span<const std::byte> record = rest.first(length);
        const Lsn lsn = getU64(record, kRecordLsnOffset);
        if (lsn > after && getU32(record, 0) == crc32(record.subspan(kRecordChecksumBytes))) {
            return LaterRecord{at, lsn};
        }
    }
    return std::nullopt;
}

std::vector<PageImage> decodeImages(std::span<const std::byte> record) {
    const std::size_t count = getU32(record, kRecordCountOffset);
    std::vector<PageImage> images(count);
    for (std::size_t i = 0; i < count; ++i) {
        images[i].id = getU64(record, imageOffset(i));
        const auto page = record.subspan(imageOffset(i) + 8, kPageSize);
        std::ranges::copy(page, images[i].bytes.begin());
    }
    return images;
}

}  // namespace

Result<std::vector<ShippedRecord>> splitShipped(std::string_view bytes) {
    std::vector<ShippedRecord> records;
    std::size_t at = 0;
    while (at < bytes.size()) {
        const auto rest = std::as_bytes(std::span(bytes.data() + at, bytes.size() - at));
        if (rest.size() < kWalRecordHeaderSize ||
            getU32(rest, kRecordLengthOffset) < kWalRecordHeaderSize ||
            getU32(rest, kRecordLengthOffset) > rest.size()) {
            return Status(StatusCode::InvalidArgument,
                          "a shipped batch holds no whole record at byte " + std::to_string(at));
        }
        const std::size_t length = getU32(rest, kRecordLengthOffset);
        records.push_back({at, length, (getU32(rest, kRecordFlagsOffset) & kWalRecordMore) != 0});
        at += length;
    }
    return records;
}

std::vector<PageId> shippedImageIds(std::string_view bytes,
                                    const std::vector<ShippedRecord>& records) {
    std::vector<PageId> ids;
    for (const ShippedRecord& shipped : records) {
        const auto record =
            std::as_bytes(std::span(bytes.data() + shipped.offset, shipped.length));
        const std::size_t count = getU32(record, kRecordCountOffset);
        for (std::size_t i = 0; i < count; ++i) {
            ids.push_back(getU64(record, imageOffset(i)));
        }
    }
    return ids;
}

std::string walPathFor(const std::string& storePath) {
    return storePath + ".wal";
}

Result<bool> logFileHasRecords(const std::string& walPath) {
    struct stat info {};
    if (::lstat(walPath.c_str(), &info) != 0) {
        const int err = errno;
        if (err == ENOENT) {
            return false;
        }
        return Status(StatusCode::IoError,
                      walPath + ": cannot read file status: " + errnoText(err));
    }
    return S_ISREG(info.st_mode) && static_cast<std::uint64_t>(info.st_size) > kWalHeaderSize;
}

WriteAheadLog::WriteAheadLog(UniqueFd fd, std::string path, Lsn startLsn)
    : fd_(std::move(fd)),
      path_(std::move(path)),
      startLsn_(startLsn),
      nextLsn_(startLsn),
      durableLsn_(startLsn - 1),
      lastClosedLsn_(startLsn - 1) {}

WriteAheadLog::WriteAheadLog(WriteAheadLog&& other) noexcept
    : fd_(std::move(other.fd_)),
      path_(std::move(other.path_)),
      startLsn_(other.startLsn_),
      nextLsn_(other.nextLsn_),
      durableLsn_(other.durableLsn_),
      endOffset_(other.endOffset_),
      cutOffset_(other.cutOffset_),
      tornBytesCut_(other.tornBytesCut_),
      recordsCut_(other.recordsCut_),
      lastClosedLsn_(other.lastClosedLsn_),
      closedEndOffset_(other.closedEndOffset_),
      groupRecordsCut_(other.groupRecordsCut_),
      formatVersion_(other.formatVersion_),
      offsets_(std::move(other.offsets_)),
      beforeSyncHook_(std::move(other.beforeSyncHook_)) {}

WriteAheadLog& WriteAheadLog::operator=(WriteAheadLog&& other) noexcept {
    if (this != &other) {
        fd_ = std::move(other.fd_);
        path_ = std::move(other.path_);
        startLsn_ = other.startLsn_;
        nextLsn_ = other.nextLsn_;
        durableLsn_ = other.durableLsn_;
        endOffset_ = other.endOffset_;
        cutOffset_ = other.cutOffset_;
        tornBytesCut_ = other.tornBytesCut_;
        recordsCut_ = other.recordsCut_;
        lastClosedLsn_ = other.lastClosedLsn_;
        closedEndOffset_ = other.closedEndOffset_;
        groupRecordsCut_ = other.groupRecordsCut_;
        formatVersion_ = other.formatVersion_;
        offsets_ = std::move(other.offsets_);
        beforeSyncHook_ = std::move(other.beforeSyncHook_);
    }
    return *this;
}

Status WriteAheadLog::writeFresh(const std::string& path, Lsn startLsn) {
    if (startLsn == 0) {
        return Status(StatusCode::InvalidArgument,
                      path + ": a log starts at LSN 1 or later; LSN 0 means never logged");
    }
    const Status removed = removeFileIfExists(path);
    if (!removed.ok()) {
        return removed;
    }
    Result<UniqueFd> created = openRegularFile(path, O_CREAT | O_EXCL | O_WRONLY);
    if (!created.ok()) {
        return created.status();
    }
    const HeaderBytes header = encodeHeader(startLsn);
    if (!writeFully(created.value().get(), header.data(), header.size(), 0)) {
        const int err = errno;
        return Status(StatusCode::IoError, path + ": cannot write log header: " + errnoText(err));
    }
    return syncFile(created.value().get(), path);
}

Status WriteAheadLog::createAtomically(const std::string& path, Lsn startLsn) {
    const std::string tempPath = path + ".tmp";
    const Status written = writeFresh(tempPath, startLsn);
    if (!written.ok()) {
        return written;
    }
    return replaceFileAtomically(tempPath, path);
}

Result<WriteAheadLog> WriteAheadLog::open(const std::string& path) {
    Result<UniqueFd> opened = openRegularFile(path, O_RDWR);
    if (!opened.ok()) {
        return opened.status();
    }
    HeaderBytes header{};
    const std::int64_t got = readFully(opened.value().get(), header.data(), header.size(), 0);
    if (got < 0) {
        const int err = errno;
        return Status(StatusCode::IoError, path + ": cannot read log header: " + errnoText(err));
    }
    Result<HeaderFields> fields = decodeHeader(
        path, std::span<const std::byte>(header).first(static_cast<std::size_t>(got)));
    if (!fields.ok()) {
        return fields.status();
    }
    WriteAheadLog log(std::move(opened).value(), path, fields.value().startLsn);
    log.formatVersion_ = fields.value().version;
    Status scanned = log.scanRecords();
    if (scanned.ok()) {
        scanned = log.cutOpenGroup();
    }
    if (!scanned.ok()) {
        return scanned;
    }
    return log;
}

Status WriteAheadLog::scanRecords() {
    while (true) {
        Result<RecordBytes> record = readRecordAt(fd_.get(), path_, endOffset_, nextLsn_,
                                                  ImageCheck::Verify, formatVersion_);
        if (!record.ok()) {
            return record.status();
        }
        if (!record.value().has_value()) {
            break;
        }
        offsets_.push_back(endOffset_);
        endOffset_ += record.value()->size();
        if ((recordFlags(*record.value(), formatVersion_) & kWalRecordMore) == 0) {
            lastClosedLsn_ = nextLsn_;
            closedEndOffset_ = endOffset_;
        }
        ++nextLsn_;
    }
    durableLsn_ = nextLsn_ - 1;
    return checkTail();
}

Status WriteAheadLog::checkTail() {
    struct stat info {};
    if (::fstat(fd_.get(), &info) != 0) {
        const int err = errno;
        return Status(StatusCode::IoError, path_ + ": cannot read file size: " + errnoText(err));
    }
    const auto size = static_cast<std::uint64_t>(info.st_size);
    cutOffset_ = endOffset_;
    if (size <= endOffset_) {
        return Status::okStatus();
    }
    const std::uint64_t remaining = size - endOffset_;
    const std::string damaged = path_ + ": log record " + std::to_string(nextLsn_) +
                                " at offset " + std::to_string(endOffset_) + " is damaged and " +
                                std::to_string(remaining) +
                                " bytes remain from that offset to the end of the file";
    const std::string unchanged = "; the log is left unchanged so no confirmed record is cut";
    if (remaining > kWalMaxRecordBytes) {
        return Status(StatusCode::Corruption, damaged + ", more than the " +
                                                  std::to_string(kWalMaxRecordBytes) +
                                                  " bytes of one record" + unchanged);
    }
    std::vector<std::byte> tail(remaining);
    const std::int64_t got =
        readFully(fd_.get(), tail.data(), tail.size(), static_cast<off_t>(endOffset_));
    if (got < 0) {
        const int err = errno;
        return Status(StatusCode::IoError, path_ + ": cannot read log tail: " + errnoText(err));
    }
    const std::optional<LaterRecord> later = findLaterRecord(
        std::span<const std::byte>(tail).first(static_cast<std::size_t>(got)), nextLsn_);
    if (later.has_value()) {
        return Status(StatusCode::Corruption,
                      damaged + ", including a valid record with LSN " +
                          std::to_string(later->lsn) + " at offset " +
                          std::to_string(endOffset_ + later->offset) + unchanged);
    }
    // Cut the torn tail so a later append never follows garbage.
    if (::ftruncate(fd_.get(), static_cast<off_t>(endOffset_)) != 0) {
        const int err = errno;
        return Status(StatusCode::IoError,
                      path_ + ": cannot cut the torn log tail: " + errnoText(err));
    }
    tornBytesCut_ = remaining;
    recordsCut_ = 1;
    return syncFile(fd_.get(), path_);
}

// Runs after the torn-tail rule, which is unchanged: the records of an open
// group are whole and synced, so they are cut here, after the scan has proved
// nothing damaged follows them. Cutting them makes replay, recordCount and
// nextLsn see closed groups only, so recovery needs no group logic and the
// cut LSNs are reused.
Status WriteAheadLog::cutOpenGroup() {
    if (closedEndOffset_ == endOffset_) {
        return Status::okStatus();
    }
    if (::ftruncate(fd_.get(), static_cast<off_t>(closedEndOffset_)) != 0) {
        const int err = errno;
        return Status(StatusCode::IoError,
                      path_ + ": cannot cut the open transaction group: " + errnoText(err));
    }
    groupRecordsCut_ = nextLsn_ - (lastClosedLsn_ + 1);
    nextLsn_ = lastClosedLsn_ + 1;
    offsets_.resize(nextLsn_ - startLsn_);
    durableLsn_ = lastClosedLsn_;
    endOffset_ = closedEndOffset_;
    return syncFile(fd_.get(), path_);
}

Status WriteAheadLog::replay(
    const std::function<Status(Lsn, std::span<const PageImage>)>& apply) const {
    std::uint64_t offset = kWalHeaderSize;
    for (Lsn lsn = startLsn_; lsn < nextLsn_; ++lsn) {
        Result<RecordBytes> record =
            readRecordAt(fd_.get(), path_, offset, lsn, ImageCheck::Skip, formatVersion_);
        if (!record.ok()) {
            return record.status();
        }
        if (!record.value().has_value()) {
            return Status(StatusCode::Corruption,
                          path_ + ": log record " + std::to_string(lsn) + " changed after open");
        }
        const std::vector<std::byte>& bytes = *record.value();
        offset += bytes.size();
        const std::vector<PageImage> images = decodeImages(bytes);
        const Status applied = apply(lsn, images);
        if (!applied.ok()) {
            return applied;
        }
    }
    return Status::okStatus();
}

Result<Lsn> WriteAheadLog::append(std::span<const PageImage> images, bool more) {
    if (more && formatVersion_ < 2) {
        return Status(StatusCode::InvalidArgument,
                      path_ + ": a version " + std::to_string(formatVersion_) +
                          " log cannot hold a record group");
    }
    if (images.empty() || images.size() > kWalMaxImages) {
        return Status(StatusCode::InvalidArgument,
                      path_ + ": a log record holds 1 to " + std::to_string(kWalMaxImages) +
                          " page images, not " + std::to_string(images.size()));
    }
    // Held from the LSN read through the offset update, so two appends never
    // get the same LSN or write at the same offset.
    const std::lock_guard<std::mutex> lock(mutex_);
    const Lsn lsn = nextLsn_;
    for (const PageImage& image : images) {
        const ConstPageSpan page(image.bytes);
        if (pageLsn(page) != lsn || pageId(page) != image.id || !checksumMatches(page)) {
            return Status(StatusCode::InvalidArgument,
                          path_ + ": the image of page " + std::to_string(image.id) +
                              " is not sealed with LSN " + std::to_string(lsn));
        }
    }
    std::vector<std::byte> record(recordLength(images.size()));
    const std::span<std::byte> bytes(record);
    putU32(bytes, kRecordLengthOffset, static_cast<std::uint32_t>(record.size()));
    putU64(bytes, kRecordLsnOffset, lsn);
    putU32(bytes, kRecordCountOffset, static_cast<std::uint32_t>(images.size()));
    putU32(bytes, kRecordFlagsOffset, more ? kWalRecordMore : 0);
    for (std::size_t i = 0; i < images.size(); ++i) {
        putU64(bytes, imageOffset(i), images[i].id);
        std::ranges::copy(images[i].bytes, record.begin() +
                                               static_cast<std::ptrdiff_t>(imageOffset(i) + 8));
    }
    putU32(bytes, 0, crc32(bytes.subspan(kRecordChecksumBytes)));
    const Status written = writeRecordLocked(bytes, more);
    if (!written.ok()) {
        return written;
    }
    return lsn;
}

Status WriteAheadLog::writeRecordLocked(std::span<const std::byte> bytes, bool more) {
    const Lsn lsn = nextLsn_;
    if (!writeFully(fd_.get(), bytes.data(), bytes.size(), static_cast<off_t>(endOffset_))) {
        const int err = errno;
        return Status(StatusCode::IoError, path_ + ": cannot append log record " +
                                               std::to_string(lsn) + ": " + errnoText(err));
    }
    offsets_.push_back(endOffset_);
    endOffset_ += bytes.size();
    if (!more) {
        lastClosedLsn_ = lsn;
        closedEndOffset_ = endOffset_;
    }
    ++nextLsn_;
    return Status::okStatus();
}

Status WriteAheadLog::checkRawLocked(std::span<const std::byte> record, Lsn lsn,
                                     std::uint64_t offset) const {
    const std::string where = path_ + ": shipped record for LSN " + std::to_string(lsn);
    if (record.size() < kWalRecordHeaderSize) {
        return Status(StatusCode::Corruption, where + " is shorter than a record header");
    }
    const std::uint32_t length = getU32(record, kRecordLengthOffset);
    const std::uint32_t count = getU32(record, kRecordCountOffset);
    if (count < 1 || count > kWalMaxImages || length != recordLength(count) ||
        length != record.size()) {
        return Status(StatusCode::Corruption, where + " has a bad length or image count");
    }
    if (getU32(record, 0) != crc32(record.subspan(kRecordChecksumBytes))) {
        return Status(StatusCode::Corruption, where + " fails its CRC32");
    }
    if (getU64(record, kRecordLsnOffset) != lsn) {
        return Status(StatusCode::InvalidArgument,
                      where + " carries LSN " + std::to_string(getU64(record, kRecordLsnOffset)));
    }
    if (formatVersion_ < 2) {
        return Status(StatusCode::InvalidArgument,
                      path_ + ": a version " + std::to_string(formatVersion_) +
                          " log takes no shipped records");
    }
    const Status status = checkFlags(record, formatVersion_, path_, lsn, offset);
    if (!status.ok()) {
        return status;
    }
    return checkImages(record, path_, lsn);
}

Status WriteAheadLog::checkShipped(std::string_view bytes,
                                   const std::vector<ShippedRecord>& records) const {
    const std::lock_guard<std::mutex> lock(mutex_);
    Lsn lsn = nextLsn_;
    std::uint64_t offset = endOffset_;
    for (const ShippedRecord& shipped : records) {
        if (shipped.offset > bytes.size() || shipped.length > bytes.size() - shipped.offset) {
            return Status(StatusCode::InvalidArgument,
                          path_ + ": shipped record for LSN " + std::to_string(lsn) +
                              " lies outside its batch");
        }
        const std::string_view raw = bytes.substr(shipped.offset, shipped.length);
        const Status status =
            checkRawLocked(std::as_bytes(std::span(raw.data(), raw.size())), lsn, offset);
        if (!status.ok()) {
            return status;
        }
        ++lsn;
        offset += raw.size();
    }
    return Status::okStatus();
}

Result<Lsn> WriteAheadLog::appendRaw(std::string_view raw) {
    const std::span<const std::byte> record = std::as_bytes(std::span(raw.data(), raw.size()));
    const std::lock_guard<std::mutex> lock(mutex_);
    const Lsn lsn = nextLsn_;
    Status status = checkRawLocked(record, lsn, endOffset_);
    if (status.ok()) {
        status = writeRecordLocked(record,
                                   (getU32(record, kRecordFlagsOffset) & kWalRecordMore) != 0);
    }
    if (!status.ok()) {
        return status;
    }
    return lsn;
}

Status WriteAheadLog::appendRecordLocked(Lsn lsn, std::string& bytes) const {
    const std::uint64_t offset = offsets_[lsn - startLsn_];
    const std::uint64_t end = lsn + 1 < nextLsn_ ? offsets_[lsn + 1 - startLsn_] : endOffset_;
    const std::size_t at = bytes.size();
    bytes.resize(at + (end - offset));
    const std::int64_t got =
        readFully(fd_.get(), reinterpret_cast<std::byte*>(bytes.data() + at), end - offset,
                  static_cast<off_t>(offset));
    if (got < 0 || static_cast<std::uint64_t>(got) != end - offset) {
        const int err = got < 0 ? errno : EIO;
        return Status(StatusCode::IoError, path_ + ": cannot read log record " +
                                               std::to_string(lsn) + ": " + errnoText(err));
    }
    return Status::okStatus();
}

Result<Shippable> WriteAheadLog::readShippable(Lsn from, std::size_t maxBytes) const {
    const std::lock_guard<std::mutex> lock(mutex_);
    Shippable shipped;
    shipped.next = from;
    shipped.last = from - 1;
    if (from < startLsn_) {
        shipped.needSnapshot = true;
        return shipped;
    }
    if (from > nextLsn_) {
        return Status(StatusCode::InvalidArgument,
                      path_ + ": LSN " + std::to_string(from) + " is above the next LSN " +
                          std::to_string(nextLsn_));
    }
    // Only records that are durable and inside a closed group may leave the
    // leader: a follower must never hold what a leader crash could still cut.
    const Lsn limit = std::min(durableLsn_, lastClosedLsn_);
    Lsn lsn = from;
    while (lsn <= limit) {
        const std::size_t at = shipped.bytes.size();
        const Status read = appendRecordLocked(lsn, shipped.bytes);
        if (!read.ok()) {
            return read;
        }
        const std::span<const std::byte> record =
            std::as_bytes(std::span(shipped.bytes)).subspan(at);
        const bool closes = (recordFlags(record, formatVersion_) & kWalRecordMore) == 0;
        ++lsn;
        if (closes) {
            shipped.next = lsn;
            if (shipped.bytes.size() >= maxBytes) {
                break;
            }
        }
    }
    // A group cut short by the limit is dropped; it ships once it is closed.
    std::size_t keep = 0;
    if (shipped.next > from) {
        const std::uint64_t lastEnd = shipped.next < nextLsn_
                                          ? offsets_[shipped.next - startLsn_]
                                          : endOffset_;
        keep = static_cast<std::size_t>(lastEnd - offsets_[from - startLsn_]);
    }
    shipped.bytes.resize(keep);
    shipped.last = shipped.next - 1;
    return shipped;
}

// The target is read before the sync starts: a record appended while the
// sync runs may not be covered by it, so durableLsn_ never moves past the
// last record that existed when the sync began.
Status WriteAheadLog::flushTo(Lsn lsn) {
    Lsn target = 0;
    std::function<void()> hook;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (lsn >= nextLsn_) {
            return Status(StatusCode::InvalidArgument,
                          path_ + ": LSN " + std::to_string(lsn) +
                              " was never issued (next LSN " + std::to_string(nextLsn_) + ")");
        }
        if (lsn <= durableLsn_) {
            return Status::okStatus();
        }
        target = nextLsn_ - 1;
        hook = beforeSyncHook_;
    }
    if (hook) {
        hook();
    }
    const Status synced = syncFile(fd_.get(), path_);
    if (!synced.ok()) {
        return synced;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    durableLsn_ = std::max(durableLsn_, target);
    return Status::okStatus();
}

void WriteAheadLog::setBeforeSyncHook(std::function<void()> hook) {
    const std::lock_guard<std::mutex> lock(mutex_);
    beforeSyncHook_ = std::move(hook);
}

Lsn WriteAheadLog::startLsn() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return startLsn_;
}

Lsn WriteAheadLog::nextLsn() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return nextLsn_;
}

Lsn WriteAheadLog::durableLsn() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return durableLsn_;
}

std::uint64_t WriteAheadLog::recordCount() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return nextLsn_ - startLsn_;
}

std::uint64_t WriteAheadLog::cutOffset() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return cutOffset_;
}

std::uint64_t WriteAheadLog::tornBytesCut() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return tornBytesCut_;
}

std::uint64_t WriteAheadLog::recordsCut() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return recordsCut_;
}

Lsn WriteAheadLog::lastClosedLsn() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return lastClosedLsn_;
}

std::uint64_t WriteAheadLog::groupRecordsCut() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return groupRecordsCut_;
}

std::uint32_t WriteAheadLog::formatVersion() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return formatVersion_;
}

const std::string& WriteAheadLog::path() const {
    return path_;
}

}  // namespace graphstore::storage
